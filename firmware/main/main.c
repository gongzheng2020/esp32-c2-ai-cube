#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "mpu6500.h"
#include "robot_face.h"
#include "ssd1306.h"

#define OLED_SDA 5
#define OLED_SCL 4
#define OLED_ADDR 0x3C

#define IMU_SDA 18
#define IMU_SCL 10

// 1 = 审阅模式：逐个播放、不眨眼、不被倾斜打断
#define REVIEW_MODE 1

static const char *TAG = "cube";

// 循环播放的表情
static const robot_expr_t k_cycle[] = {
    ROBOT_EXPR_NEUTRAL,   ROBOT_EXPR_HAPPY, ROBOT_EXPR_LAUGH,
    ROBOT_EXPR_SMUG,      ROBOT_EXPR_LEFT,  ROBOT_EXPR_SQUINT,
    ROBOT_EXPR_SURPRISED, ROBOT_EXPR_DEAD,  ROBOT_EXPR_DIZZY,
};
static const char *k_names[] = {
    "neutral", "happy", "laugh", "smug", "left",
    "squint", "surprised", "dead", "dizzy",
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

    float roll = 0.0f;
    float pitch = 0.0f;
    uint32_t frames = 0;
    size_t last_idx = CYCLE_LEN; // 保证第一帧会打印
    int64_t next_frame = esp_timer_get_time();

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

        size_t idx = (frames / FRAMES_PER_EXPR) % CYCLE_LEN;
        robot_expr_t expr = k_cycle[idx];

#if !REVIEW_MODE
        // 大幅倾斜时换成惊讶脸
        if (fabsf(roll) > 0.6f || fabsf(pitch) > 0.6f) {
            expr = ROBOT_EXPR_SURPRISED;
        }
#endif

#if REVIEW_MODE
        bool blink = false;
#else
        bool blink = (frames % 96) < 4;
#endif

        if (oled_ok) {
            ssd1306_clear();
            robot_face_draw(expr, blink);
            if (ssd1306_flush() != ESP_OK) {
                ESP_LOGW(TAG, "flush failed");
            }
        }

        if (idx != last_idx) {
            last_idx = idx;
            ESP_LOGI(TAG, "expr %d %s", (int)idx, k_names[idx]);
        }

        frames++;
    }
}
