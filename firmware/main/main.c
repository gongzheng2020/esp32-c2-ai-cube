#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "mpu6500.h"
#include "ssd1306.h"

#define OLED_SDA 5
#define OLED_SCL 4
#define OLED_ADDR 0x3C

#define IMU_SDA 18
#define IMU_SCL 10

#define WIDTH 128
#define HEIGHT 64

static const char *TAG = "cube";

static const float k_vertices[8][3] = {
    {-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
    {-1, -1, 1},  {1, -1, 1},  {1, 1, 1},  {-1, 1, 1},
};

static const int k_edges[12][2] = {
    {0, 1}, {1, 2}, {2, 3}, {3, 0},
    {4, 5}, {5, 6}, {6, 7}, {7, 4},
    {0, 4}, {1, 5}, {2, 6}, {3, 7},
};

static void draw_cube(float ax, float ay, float az)
{
    float sx = sinf(ax), cx = cosf(ax);
    float sy = sinf(ay), cy = cosf(ay);
    float sz = sinf(az), cz = cosf(az);

    int pts[8][2];
    for (int i = 0; i < 8; i++) {
        float vx = k_vertices[i][0];
        float vy = k_vertices[i][1];
        float vz = k_vertices[i][2];

        float y1 = vy * cx - vz * sx;
        float z1 = vy * sx + vz * cx;
        float x2 = vx * cy + z1 * sy;
        float z2 = -vx * sy + z1 * cy;
        float x3 = x2 * cz - y1 * sz;
        float y3 = x2 * sz + y1 * cz;

        float k = 10.0f * 4.0f / (4.0f - z2); // 透视
        pts[i][0] = WIDTH / 2 + (int)(x3 * k);
        pts[i][1] = HEIGHT / 2 - (int)(y3 * k);
    }

    for (int i = 0; i < 12; i++) {
        int a = k_edges[i][0];
        int b = k_edges[i][1];
        ssd1306_line(pts[a][0], pts[a][1], pts[b][0], pts[b][1]);
    }

    ssd1306_text(43, 56, "AI CUBE");
}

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
        ESP_LOGW(TAG, "no imu, time-based rotation");
    }

    float roll = 0.0f;
    float pitch = 0.0f;
    float accel[3] = {0};
    float t = 0.0f;
    uint32_t frames = 0;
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
        t += 0.05f;

        if (imu_ok) {
            float a[3];
            if (mpu6500_read_accel(a)) {
                accel[0] = a[0];
                accel[1] = a[1];
                accel[2] = a[2];

                // 加速度计倾角 + 一阶低通
                float nr = atan2f(a[1], sqrtf(a[0] * a[0] + a[2] * a[2]));
                float np = atan2f(-a[0], sqrtf(a[1] * a[1] + a[2] * a[2]));
                roll = roll * 0.85f + nr * 0.15f;
                pitch = pitch * 0.85f + np * 0.15f;
            }
        }

        float ax = imu_ok ? -roll : t * 1.1f;
        float ay = imu_ok ? -pitch : t * 1.7f;
        float az = imu_ok ? 0.0f : t * 0.4f;

        if (oled_ok) {
            ssd1306_clear();
            draw_cube(ax, ay, az);
            esp_err_t err = ssd1306_flush();
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "flush failed: %s", esp_err_to_name(err));
            }
        }

        frames++;
        if (frames % 30 == 0) {
            ESP_LOGI(TAG, "a=(%.2f,%.2f,%.2f)g roll=%.0f pitch=%.0f",
                     accel[0], accel[1], accel[2],
                     roll * 57.2958f, pitch * 57.2958f);
        }
    }
}
