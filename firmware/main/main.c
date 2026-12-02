#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "face_link.h"
#include "mpu6500.h"
#include "robot_face.h"
#include "ssd1306.h"

#define OLED_SDA 5
#define OLED_SCL 4
#define OLED_ADDR 0x3C

#define IMU_SDA 18
#define IMU_SCL 10

// 1 = 审阅模式：没有主机命令时逐个播放、不眨眼、不被倾斜打断
#define REVIEW_MODE 1

// 主机超过这么久没发命令就回到演示轮播
#define EXT_IDLE_US (5LL * 1000 * 1000)

static const char *TAG = "cube";

// 没有主机命令时循环播放的表情
static const robot_expr_t k_cycle[] = {
    ROBOT_EXPR_NEUTRAL,   ROBOT_EXPR_HAPPY, ROBOT_EXPR_LAUGH,
    ROBOT_EXPR_SMUG,      ROBOT_EXPR_LEFT,  ROBOT_EXPR_SQUINT,
    ROBOT_EXPR_SURPRISED, ROBOT_EXPR_DEAD,  ROBOT_EXPR_DIZZY,
};

#define CYCLE_LEN (sizeof(k_cycle) / sizeof(k_cycle[0]))
#define FRAMES_PER_EXPR 90 // 3 s

void app_main(void)
{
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
        ESP_LOGW(TAG, "no host link, demo only");
    }

    float roll = 0.0f;
    float pitch = 0.0f;
    uint32_t frames = 0;
    int64_t next_frame = esp_timer_get_time();

    // 外部控制状态：主机命令优先，超时回落到演示轮播
    bool ext_active = false;
    robot_expr_t ext_expr = ROBOT_EXPR_NEUTRAL;
    uint32_t ext_ttl_ms = 0;
    int64_t ext_deadline = 0;
    int64_t ext_last_cmd = 0;
    bool blink_override_set = false;
    bool blink_override = false;

    robot_expr_t last_expr = ROBOT_EXPR_COUNT; // 保证第一帧会打印
    int last_active = -1;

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

        if (imu_ok) {
            float a[3];
            if (mpu6500_read_accel(a)) {
                float nr = atan2f(a[1], sqrtf(a[0] * a[0] + a[2] * a[2]));
                float np = atan2f(-a[0], sqrtf(a[1] * a[1] + a[2] * a[2]));
                roll = roll * 0.85f + nr * 0.15f;
                pitch = pitch * 0.85f + np * 0.15f;
            }
        }

        face_cmd_t cmd;
        while (face_link_poll(&cmd)) {
            ext_active = true;
            ext_last_cmd = now;
            if (cmd.set_expr) {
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
            blink_override_set = false;
            ESP_LOGI(TAG, "host idle, back to demo");
        }

        robot_expr_t expr;
        if (ext_active) {
            if (ext_ttl_ms > 0 && now >= ext_deadline) {
                ext_expr = ROBOT_EXPR_NEUTRAL;
                ext_ttl_ms = 0;
            }
            expr = ext_expr;
        } else {
            expr = k_cycle[(frames / FRAMES_PER_EXPR) % CYCLE_LEN];
        }

        bool tilt = fabsf(roll) > 0.6f || fabsf(pitch) > 0.6f;
#if REVIEW_MODE
        if (ext_active && tilt) {
            expr = ROBOT_EXPR_SURPRISED;
        }
#else
        if (tilt) {
            expr = ROBOT_EXPR_SURPRISED;
        }
#endif

        bool blink = false;
#if !REVIEW_MODE
        if (!ext_active) {
            blink = (frames % 96) < 4;
        }
#endif
        if (blink_override_set) {
            blink = blink_override;
        }

        if (oled_ok) {
            ssd1306_clear();
            robot_face_draw(expr, blink);
            if (ssd1306_flush() != ESP_OK) {
                ESP_LOGW(TAG, "flush failed");
            }
        }

        if (expr != last_expr || (int)ext_active != last_active) {
            ESP_LOGI(TAG, "%s %s", ext_active ? "ext" : "demo", robot_expr_name(expr));
            last_expr = expr;
            last_active = (int)ext_active;
        }

        frames++;
    }
}
