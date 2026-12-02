// BLE 外设：把主机发来的字节交给 face_link 解析，把应答 notify 回去。
//
// 协议与 UART 完全一致，所以主机侧的解析、去重、keepalive 都不用改。
// GATT 写回调运行在 NimBLE host task，只往队列里塞字节；真正解析在
// 主循环里做，避免两个任务同时改 face_link 的状态。

#include "ble_link.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "host/ble_att.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "os/os_mbuf.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#define RX_QUEUE_LEN 256
#define NOTIFY_CHUNK_MAX 180

static const char *TAG = "ble";

// c0be0001-2f6a-4d3b-9a8e-1d2c3b4a5f60（BLE_UUID128_INIT 要求小端字节序）
static const ble_uuid128_t s_svc_uuid = BLE_UUID128_INIT(
    0x60, 0x5f, 0x4a, 0x3b, 0x2c, 0x1d, 0x8e, 0x9a,
    0x3b, 0x4d, 0x6a, 0x2f, 0x01, 0x00, 0xbe, 0xc0);
static const ble_uuid128_t s_rx_uuid = BLE_UUID128_INIT(
    0x60, 0x5f, 0x4a, 0x3b, 0x2c, 0x1d, 0x8e, 0x9a,
    0x3b, 0x4d, 0x6a, 0x2f, 0x02, 0x00, 0xbe, 0xc0);
static const ble_uuid128_t s_tx_uuid = BLE_UUID128_INIT(
    0x60, 0x5f, 0x4a, 0x3b, 0x2c, 0x1d, 0x8e, 0x9a,
    0x3b, 0x4d, 0x6a, 0x2f, 0x03, 0x00, 0xbe, 0xc0);

static QueueHandle_t s_rxq;
static uint16_t s_tx_handle;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint8_t s_own_addr_type;
static volatile bool s_inited;
static char s_name[16];

static int gap_event_cb(struct ble_gap_event *event, void *arg);

static int rx_access(uint16_t conn_handle, uint16_t attr_handle,
                     struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }

    // 单条命令不长，超过 32 字节的分片后面继续排队
    uint8_t buf[32];
    uint16_t len = 0;
    int rc = ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &len);
    if (rc != 0) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    for (uint16_t i = 0; i < len; i++) {
        // 队列满就丢字节：主循环很快，正常不会发生
        xQueueSend(s_rxq, &buf[i], 0);
    }
    return 0;
}

static int tx_access(uint16_t conn_handle, uint16_t attr_handle,
                     struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)ctxt;
    (void)arg;
    return BLE_ATT_ERR_UNLIKELY;  // 只做 notify，不允许读
}

static struct ble_gatt_chr_def s_chrs[] = {
    {
        .uuid = &s_rx_uuid.u,
        .access_cb = rx_access,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
    },
    {
        .uuid = &s_tx_uuid.u,
        .access_cb = tx_access,
        .flags = BLE_GATT_CHR_F_NOTIFY,
        .val_handle = &s_tx_handle,
    },
    {0},
};

static struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics = s_chrs,
    },
    {0},
};

static void start_advertising(void)
{
    struct ble_hs_adv_fields fields = {0};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &s_svc_uuid;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGW(TAG, "adv fields failed: %d", rc);
    }

    // 名字放 scan response：31 字节的广播包放不下 UUID + 完整名字
    struct ble_hs_adv_fields rsp = {0};
    rsp.name = (const uint8_t *)s_name;
    rsp.name_len = (uint8_t)strlen(s_name);
    rsp.name_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc != 0) {
        ESP_LOGW(TAG, "scan rsp failed: %d", rc);
    }

    struct ble_gap_adv_params params = {0};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = BLE_GAP_ADV_ITVL_MS(100);
    params.itvl_max = BLE_GAP_ADV_ITVL_MS(150);
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params,
                           gap_event_cb, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGW(TAG, "adv start failed: %d", rc);
    }
}

static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    (void)arg;

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            s_conn = event->connect.conn_handle;
            ESP_LOGI(TAG, "connected, conn=%d", s_conn);
            // 先用主机默认的连接参数：主动改参数在部分 BlueZ 适配器上会
            // 触发连接超时，表情命令的实时性并不依赖 15 ms 间隔。
        } else {
            start_advertising();
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected, reason=%d", event->disconnect.reason);
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        start_advertising();
        break;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        start_advertising();
        break;

    default:
        break;
    }
    return 0;
}

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "ensure addr failed: %d", rc);
        return;
    }
    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "infer addr failed: %d", rc);
        return;
    }
    start_advertising();
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset, reason=%d", reason);
}

static void host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

bool ble_link_init(void)
{
    s_rxq = xQueueCreate(RX_QUEUE_LEN, sizeof(uint8_t));
    if (s_rxq == NULL) {
        ESP_LOGE(TAG, "rx queue alloc failed");
        return false;
    }

    // 用工厂 MAC 的后两字节区分多台方块，和 @V 里的 MAC 保持一致
    uint8_t mac[6] = {0};
    if (esp_efuse_mac_get_default(mac) != ESP_OK) {
        memset(mac, 0, sizeof(mac));
    }
    snprintf(s_name, sizeof(s_name), "AI-CUBE-%02X%02X", mac[4], mac[5]);

    nimble_port_init();
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;

    ble_svc_gap_init();
    ble_svc_gatt_init();

    int rc = ble_gatts_count_cfg(s_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "gatts count failed: %d", rc);
        return false;
    }
    rc = ble_gatts_add_svcs(s_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "gatts add failed: %d", rc);
        return false;
    }

    ble_svc_gap_device_name_set(s_name);
    s_inited = true;
    nimble_port_freertos_init(host_task);

    ESP_LOGI(TAG, "advertising as %s", s_name);
    return true;
}

int ble_link_read(uint8_t *buf, size_t max)
{
    if (!s_inited || s_rxq == NULL || buf == NULL) {
        return 0;
    }
    int n = 0;
    uint8_t byte;
    while ((size_t)n < max && xQueueReceive(s_rxq, &byte, 0) == pdTRUE) {
        buf[n++] = byte;
    }
    return n;
}

void ble_link_notify_line(const char *line)
{
    if (!s_inited || s_conn == BLE_HS_CONN_HANDLE_NONE || s_tx_handle == 0 || line == NULL) {
        return;
    }

    size_t len = strlen(line);
    size_t chunk = NOTIFY_CHUNK_MAX;
    uint16_t mtu = ble_att_mtu(s_conn);
    if (mtu > 3 && (size_t)(mtu - 3) < chunk) {
        chunk = mtu - 3;
    }

    for (size_t off = 0; off < len; off += chunk) {
        size_t n = len - off;
        if (n > chunk) {
            n = chunk;
        }
        struct os_mbuf *om = ble_hs_mbuf_from_flat(line + off, n);
        if (om == NULL) {
            return;
        }
        if (ble_gatts_notify_custom(s_conn, s_tx_handle, om) != 0) {
            os_mbuf_free_chain(om);
            return;
        }
    }
}
