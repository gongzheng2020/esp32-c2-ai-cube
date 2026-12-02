// 主机控制通道：UART0 上按行收发极简文本协议
//
//   主机 → 固件
//     E <name> [ttl_ms]   设置表情，ttl 到期回落 happy
//     E work              进入工作模式，固件按固定间隔轮换三张工作脸
//     B <0|1>             强制不眨眼 / 眨眼
//     PING                心跳
//     V                   查询版本
//
//   固件 → 主机（以 @ 开头，和 ESP_LOG 日志区分）
//     @BOOT               上电初始化完成
//     @PONG
//     @V 2 cube <mac>     版本 + 型号 + 12 位十六进制 MAC，供主机握手识别
//     @ERR <原因>
#include "face_link.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ble_link.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_mac.h"

#define CMD_MAX 600000 // ttl 上限，防止主机笔误把脸锁死

static const char *TAG = "link";

static char s_line[64];
// "@V 2 cube " + 12 位 MAC + '\0'
static char s_identity[24];
static size_t s_len;
static face_cmd_t s_pending;
static bool s_has_pending;

static void reply(const char *text)
{
    uart_write_bytes(UART_NUM_0, text, strlen(text));
    ble_link_notify_line(text);
}

// MAC 从 efuse 读，不依赖 Wi-Fi 初始化；读不到时退回旧格式，主机仍能识别
static void build_identity(void)
{
    uint8_t mac[6] = {0};
    if (esp_efuse_mac_get_default(mac) != ESP_OK) {
        snprintf(s_identity, sizeof(s_identity), "@V 1 cube");
        return;
    }
    snprintf(s_identity, sizeof(s_identity),
             "@V 2 cube %02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static void handle_line(char *line)
{
    if (strncmp(line, "E ", 2) == 0) {
        char *name = line + 2;
        while (*name == ' ') {
            name++;
        }
        char *ttl_str = strchr(name, ' ');
        if (ttl_str != NULL) {
            *ttl_str++ = '\0';
        }

        // 工作模式不是一张脸，由固件按固定间隔轮换，ttl 对它无意义
        if (strcmp(name, "work") == 0) {
            s_pending.set_work = true;
            s_pending.work = true;
            s_has_pending = true;
            return;
        }

        robot_expr_t expr;
        if (!robot_expr_parse(name, &expr)) {
            reply("@ERR expr\n");
            return;
        }

        uint32_t ttl = 0;
        if (ttl_str != NULL) {
            ttl = (uint32_t)strtoul(ttl_str, NULL, 10);
            if (ttl > CMD_MAX) {
                ttl = CMD_MAX;
            }
        }

        s_pending.set_expr = true;
        s_pending.expr = expr;
        s_pending.ttl_ms = ttl;
        s_has_pending = true;
    } else if (strncmp(line, "B ", 2) == 0) {
        s_pending.blink_set = true;
        s_pending.blink = line[2] == '1';
        s_has_pending = true;
    } else if (strcmp(line, "PING") == 0) {
        reply("@PONG\n");
    } else if (strcmp(line, "V") == 0) {
        reply(s_identity);
        reply("\n");
    } else {
        reply("@ERR cmd\n");
    }
}

bool face_link_init(void)
{
    // 只装驱动，**不要**调用 uart_param_config：
    // C2 上它会按 40 MHz APB 算分频，而 console 实际跑在 26 MHz 晶振上，
    // 结果是 115200 被改写成 74880，日志和命令全变乱码。
    // console 已经把 UART0 配成 8N1 + CONFIG_ESP_CONSOLE_UART_BAUDRATE，
    // 这里沿用它即可；tx_buffer 为 0，短命令直接写 FIFO。
    esp_err_t err = uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "uart driver install failed: %s", esp_err_to_name(err));
        return false;
    }

    s_len = 0;
    s_has_pending = false;
    memset(&s_pending, 0, sizeof(s_pending));
    build_identity();

    reply("@BOOT\n");
    return true;
}

// UART 和 BLE 共用：逐字节拼行，完整行交给 handle_line
static void feed_bytes(const uint8_t *data, int n)
{
    for (int i = 0; i < n; i++) {
        char c = (char)data[i];
        if (c == '\n' || c == '\r') {
            if (s_len > 0) {
                s_line[s_len] = '\0';
                handle_line(s_line);
                s_len = 0;
            }
            continue;
        }
        if (s_len + 1 >= sizeof(s_line)) {
            // 超长行：丢弃到下一个换行，避免把已收到的半截当命令
            s_len = 0;
            continue;
        }
        s_line[s_len++] = c;
    }
}

bool face_link_poll(face_cmd_t *out)
{
    uint8_t buf[32];

    int n = uart_read_bytes(UART_NUM_0, buf, sizeof(buf), 0);
    if (n > 0) {
        feed_bytes(buf, n);
    }

    int m = ble_link_read(buf, sizeof(buf));
    if (m > 0) {
        feed_bytes(buf, m);
    }

    if (!s_has_pending) {
        return false;
    }
    *out = s_pending;
    memset(&s_pending, 0, sizeof(s_pending));
    s_has_pending = false;
    return true;
}
