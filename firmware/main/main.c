#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "face_link.h"
#include "ble_link.h"
#include "mpu6500.h"
#include "robot_face.h"
#include "ssd1306.h"

#define OLED_SDA 5
#define OLED_SCL 4
#define OLED_ADDR 0x3C

#define IMU_SDA 18
#define IMU_SCL 10

// 主机超过这么久没发命令就认为掉线，回到默认表情
#define EXT_IDLE_US (5LL * 1000 * 1000)

// 未连接（没有任何主机命令）时的默认脸：⌣ ⌣
#define IDLE_EXPR ROBOT_EXPR_LAUGH
// 带 ttl 的临时表情结束后的落地脸：^ ^
#define REST_EXPR ROBOT_EXPR_HAPPY

// 工作模式：按 > < 、> _ 、> < 、_ < 的顺序固定间隔轮换，和主机事件解耦
#define WORK_FACE_MS 1000
static const robot_expr_t k_work_faces[] = {
    ROBOT_EXPR_SQUINT, ROBOT_EXPR_NEUTRAL, ROBOT_EXPR_SQUINT, ROBOT_EXPR_LEFT,
};
#define WORK_FACES_LEN (sizeof(k_work_faces) / sizeof(k_work_faces[0]))

static const char *TAG = "cube";

void app_main(void)
{
    // BLE 的 RF 校准数据存在 NVS 里，没有它每次开机都会重新做全量校准
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_err = nvs_flash_init();
    }
    if (nvs_err != ESP_OK) {
        ESP_LOGW(TAG, "nvs init failed: %s", esp_err_to_name(nvs_err));
    }

    bool oled_ok = ssd1306_init(OLED_ADDR, OLED_SDA, OLED_SCL, 400000) == ESP_OK;
    if (!oled_ok) {
        ESP_LOGE(TAG, "oled init failed");
    } else {
        ESP_LOGI(TAG, "ssd1306 ready");
    }

    bool imu_ok = mpu6500_init(IMU_SDA, IMU_SCL);
    if (!imu_ok) {
        ESP_LOGW(TAG, "no imu");
    }

    bool link_ok = face_link_init();
    if (!link_ok) {
        ESP_LOGW(TAG, "no host link, idle face only");
    }

    // BLE 是串口之外的备用通道；初始化失败不影响串口和表情
    if (!ble_link_init()) {
        ESP_LOGW(TAG, "ble init failed, serial only");
    }

    int64_t next_frame = esp_timer_get_time();

    // 外部控制状态：主机命令优先，超时回到默认脸（视为未连接）
    bool ext_active = false;
    bool ext_work = false;
    robot_expr_t ext_expr = ROBOT_EXPR_NEUTRAL;
    uint32_t ext_ttl_ms = 0;
    int64_t ext_deadline = 0;
    int64_t ext_last_cmd = 0;
    bool blink_override_set = false;
    bool blink_override = false;

    robot_expr_t last_expr = ROBOT_EXPR_COUNT; // 保证第一帧会打印
    int last_active = -1;
    bool last_work = false;

    while (true) {
        int64_t now = esp_timer_get_time();
        if (now < next_frame) {
            vTaskDelay(1);
            continue;
        }
        next_frame += 33000; // 30 fps
        if (now - next_frame > 100000) {
            next_frame = now + 33000;
        }

        face_cmd_t cmd;
        while (face_link_poll(&cmd)) {
            ext_active = true;
            ext_last_cmd = now;
            if (cmd.set_work) {
                ext_work = cmd.work;
                ext_ttl_ms = 0;
            }
            if (cmd.set_expr) {
                ext_work = false;
                ext_expr = cmd.expr;
                ext_ttl_ms = cmd.ttl_ms;
                ext_deadline = now + (int64_t)cmd.ttl_ms * 1000;
            }
            if (cmd.blink_set) {
                blink_override_set = true;
                blink_override = cmd.blink;
            }
        }

        if (ext_active && now - ext_last_cmd > EXT_IDLE_US) {
            ext_active = false;
            ext_work = false;
            blink_override_set = false;
            ESP_LOGI(TAG, "host idle, back to idle face");
        }

        robot_expr_t expr;
        if (ext_active) {
            if (ext_ttl_ms > 0 && now >= ext_deadline) {
                ext_work = false;
                ext_expr = REST_EXPR;
                ext_ttl_ms = 0;
            }
            if (ext_work) {
                expr = k_work_faces[(now / (WORK_FACE_MS * 1000LL)) % WORK_FACES_LEN];
            } else {
                expr = ext_expr;
            }
        } else {
            expr = IDLE_EXPR;
        }

        bool blink = blink_override_set ? blink_override : false;

        if (oled_ok) {
            ssd1306_clear();
            robot_face_draw(expr, blink);
            if (ssd1306_flush() != ESP_OK) {
                ESP_LOGW(TAG, "flush failed");
            }
        }

        // 工作模式每 1 s 换一次脸，日志只记状态切换，避免刷屏
        if (ext_work != last_work || (int)ext_active != last_active ||
            (!ext_work && expr != last_expr)) {
            ESP_LOGI(TAG, "%s %s", ext_active ? "ext" : "idle",
                     ext_work ? "work" : robot_expr_name(expr));
            last_active = (int)ext_active;
            last_work = ext_work;
        }
        last_expr = expr;
    }
}
