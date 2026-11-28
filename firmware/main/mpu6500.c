// MPU6500 驱动：C2 只有一个硬件 I2C，这条总线用 GPIO 模拟
#include "mpu6500.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define MPU_ADDR 0x69 // AD0 接 3V3
#define LSB_PER_G 8192.0f // ±4g

static const char *TAG = "mpu6500";

static int s_sda;
static int s_scl;
static bool s_ready;

static void half_bit(void)
{
    esp_rom_delay_us(5); // 约 100 kHz
}

static void sda_high(void)
{
    gpio_set_level(s_sda, 1);
}

static void sda_low(void)
{
    gpio_set_level(s_sda, 0);
}

static void scl_high(void)
{
    gpio_set_level(s_scl, 1);
}

static void scl_low(void)
{
    gpio_set_level(s_scl, 0);
}

static void i2c_start(void)
{
    sda_high();
    scl_high();
    half_bit();
    sda_low();
    half_bit();
    scl_low();
    half_bit();
}

static void i2c_stop(void)
{
    sda_low();
    half_bit();
    scl_high();
    half_bit();
    sda_high();
    half_bit();
}

static bool i2c_write_byte(uint8_t byte)
{
    for (int i = 7; i >= 0; i--) {
        if ((byte >> i) & 1) {
            sda_high();
        } else {
            sda_low();
        }
        half_bit();
        scl_high();
        half_bit();
        scl_low();
        half_bit();
    }

    // 第 9 个时钟读 ACK
    sda_high();
    half_bit();
    scl_high();
    half_bit();
    bool ack = gpio_get_level(s_sda) == 0;
    scl_low();
    half_bit();
    return ack;
}

static uint8_t i2c_read_byte(bool ack)
{
    uint8_t byte = 0;
    sda_high();
    for (int i = 0; i < 8; i++) {
        half_bit();
        scl_high();
        half_bit();
        byte = (uint8_t)((byte << 1) | (gpio_get_level(s_sda) ? 1 : 0));
        scl_low();
    }

    if (ack) {
        sda_low();
    } else {
        sda_high();
    }
    half_bit();
    scl_high();
    half_bit();
    scl_low();
    sda_high();
    half_bit();
    return byte;
}

/// 上一次传输被打断时从机会把 SDA 拉住，用 9 个时钟 + STOP 解锁
static void bus_recover(void)
{
    sda_high();
    scl_high();
    half_bit();

    for (int i = 0; i < 9; i++) {
        scl_low();
        half_bit();
        scl_high();
        half_bit();
    }

    sda_low();
    half_bit();
    scl_high();
    half_bit();
    sda_high();
    half_bit();
}

static bool write_reg(uint8_t reg, uint8_t val)
{
    i2c_start();
    bool ok = i2c_write_byte(MPU_ADDR << 1) && i2c_write_byte(reg) && i2c_write_byte(val);
    i2c_stop();
    return ok;
}

static bool read_regs(uint8_t reg, uint8_t *buf, size_t len)
{
    i2c_start();
    if (!(i2c_write_byte(MPU_ADDR << 1) && i2c_write_byte(reg))) {
        i2c_stop();
        return false;
    }

    i2c_start();
    if (!i2c_write_byte((MPU_ADDR << 1) | 1)) {
        i2c_stop();
        return false;
    }

    for (size_t i = 0; i < len; i++) {
        buf[i] = i2c_read_byte(i + 1 < len);
    }
    i2c_stop();
    return true;
}

bool mpu6500_init(int sda_gpio, int scl_gpio)
{
    s_sda = sda_gpio;
    s_scl = scl_gpio;

    gpio_config_t io = {
        .pin_bit_mask = (1ULL << s_sda) | (1ULL << s_scl),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    bus_recover();

    uint8_t who = 0;
    if (!read_regs(0x75, &who, 1)) {
        ESP_LOGE(TAG, "no ack on soft i2c (sda=%d scl=%d)", s_sda, s_scl);
        return false;
    }
    ESP_LOGI(TAG, "who_am_i = 0x%02X", who);

    write_reg(0x6B, 0x80); // 复位
    vTaskDelay(pdMS_TO_TICKS(100));
    write_reg(0x6B, 0x01); // 唤醒，PLL 时钟
    write_reg(0x1A, 0x03); // DLPF ~44 Hz
    write_reg(0x1C, 0x08); // 加速度 ±4g

    s_ready = true;
    return true;
}

bool mpu6500_read_accel(float out[3])
{
    if (!s_ready) {
        return false;
    }

    uint8_t b[6];
    if (!read_regs(0x3B, b, sizeof(b))) {
        return false;
    }

    out[0] = (int16_t)((b[0] << 8) | b[1]) / LSB_PER_G;
    out[1] = (int16_t)((b[2] << 8) | b[3]) / LSB_PER_G;
    out[2] = (int16_t)((b[4] << 8) | b[5]) / LSB_PER_G;
    return true;
}
