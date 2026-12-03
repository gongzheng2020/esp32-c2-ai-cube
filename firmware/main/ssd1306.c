#include "ssd1306.h"

#include <inttypes.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define WIDTH 128
#define HEIGHT 64
#define PAGES (HEIGHT / 8)

// 实测这块屏的驱动芯片会 ACK 但忽略 0x81（对比度）命令：设成 0x00 亮度也不变。
// 真正有效的是模拟档位——0xD9 预充电和 0xDB VCOMH，取低值能明显变暗并省电。
#define SSD1306_CONTRAST_UNUSED 0x1F // 只对标准 SSD1306 有效，本模块无效
#define SSD1306_PRECHARGE_BRIGHT 0xF1 // 亮档预充电
#define SSD1306_VCOMH_BRIGHT 0x40     // 亮档 VCOMH（约 0.83×Vcc）
#define SSD1306_PRECHARGE_DIM 0x22    // 暗档预充电，0x22 是芯片默认
#define SSD1306_VCOMH_DIM 0x00        // 暗档 VCOMH（约 0.65×Vcc）

static const char *TAG = "ssd1306";

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static bool s_ready;
static uint8_t s_fb[WIDTH * PAGES];

static const uint8_t k_init_cmds[] = {
    0xAE,       // display off
    0xD5, 0x80, // clock div
    0xA8, 0x3F, // multiplex 1/64
    0xD3, 0x00, // display offset
    0x40,       // start line 0
    0x8D, 0x14, // charge pump on
    0x20, 0x00, // horizontal addressing
    0xA1,       // segment remap
    0xC8,       // COM scan dec
    0xDA, 0x12, // COM pins
    0xD9, SSD1306_PRECHARGE_BRIGHT, // pre-charge，低 = 暗
    0xDB, SSD1306_VCOMH_BRIGHT,     // VCOMH，低 = 暗
    0xA4,       // resume from RAM
    0xA6,       // normal (not inverted)
    0x2E,       // no scroll
    0xAF,       // display on
    0x81, SSD1306_CONTRAST_UNUSED, // contrast（本模块忽略，留作兼容）
};

static esp_err_t send_cmds(const uint8_t *cmds, size_t len)
{
    uint8_t buf[64];
    if (len + 1 > sizeof(buf)) {
        return ESP_ERR_INVALID_SIZE;
    }
    buf[0] = 0x00; // Co=0, D/C=0：后面全是命令
    memcpy(&buf[1], cmds, len);
    return i2c_master_transmit(s_dev, buf, len + 1, 100);
}

static esp_err_t create_bus(int sda_gpio, int scl_gpio, uint32_t hz, uint8_t addr)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = sda_gpio,
        .scl_io_num = scl_gpio,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (err != ESP_OK) {
        return err;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = hz,
    };
    return i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev);
}

esp_err_t ssd1306_init(uint8_t addr, int sda_gpio, int scl_gpio, uint32_t hz)
{
    esp_err_t err = create_bus(sda_gpio, scl_gpio, hz, addr);
    if (err != ESP_OK) {
        return err;
    }

    if (i2c_master_probe(s_bus, addr, 100) != ESP_OK) {
        ESP_LOGW(TAG, "%" PRIu32 " Hz no ack, retry at 100 kHz", hz);
        i2c_master_bus_rm_device(s_dev);
        i2c_del_master_bus(s_bus);

        err = create_bus(sda_gpio, scl_gpio, 100000, addr);
        if (err != ESP_OK) {
            return err;
        }
        if (i2c_master_probe(s_bus, addr, 100) != ESP_OK) {
            ESP_LOGE(TAG, "no ssd1306 at 0x3C");
            return ESP_ERR_NOT_FOUND;
        }
    }

    err = send_cmds(k_init_cmds, sizeof(k_init_cmds));
    if (err != ESP_OK) {
        return err;
    }

    memset(s_fb, 0, sizeof(s_fb));
    s_ready = true;
    return ssd1306_flush();
}

bool ssd1306_ready(void)
{
    return s_ready;
}

esp_err_t ssd1306_set_dim(bool dim)
{
    if (s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    const uint8_t cmd[] = {
        0xD9, dim ? SSD1306_PRECHARGE_DIM : SSD1306_PRECHARGE_BRIGHT,
        0xDB, dim ? SSD1306_VCOMH_DIM : SSD1306_VCOMH_BRIGHT,
    };
    return send_cmds(cmd, sizeof(cmd));
}

void ssd1306_clear(void)
{
    memset(s_fb, 0, sizeof(s_fb));
}

void ssd1306_pixel(int x, int y)
{
    if (x < 0 || x >= WIDTH || y < 0 || y >= HEIGHT) {
        return;
    }
    s_fb[(y / 8) * WIDTH + x] |= (uint8_t)(1u << (y % 8));
}

void ssd1306_line(int x0, int y0, int x1, int y1)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0; // 取负，配合 Bresenham
    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;

    while (true) {
        ssd1306_pixel(x0, y0);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

// 5x7 点阵，每行低 5 位有效（bit4 = 最左）
static const uint8_t *glyph_for(char c)
{
    static const uint8_t g_a[7] = {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
    static const uint8_t g_b[7] = {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E};
    static const uint8_t g_c[7] = {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E};
    static const uint8_t g_e[7] = {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F};
    static const uint8_t g_i[7] = {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x1F};
    static const uint8_t g_u[7] = {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};

    switch (c) {
    case 'A': return g_a;
    case 'B': return g_b;
    case 'C': return g_c;
    case 'E': return g_e;
    case 'I': return g_i;
    case 'U': return g_u;
    default: return NULL;
    }
}

void ssd1306_text(int x, int y, const char *text)
{
    for (; *text; text++, x += 6) {
        const uint8_t *g = glyph_for(*text);
        if (!g) {
            continue;
        }
        for (int row = 0; row < 7; row++) {
            for (int col = 0; col < 5; col++) {
                if (g[row] & (1u << (4 - col))) {
                    ssd1306_pixel(x + col, y + row);
                }
            }
        }
    }
}

esp_err_t ssd1306_flush(void)
{
    if (s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    // 设置列 0..127、页 0..7，之后连续写 1024 字节
    const uint8_t window[] = {0x21, 0x00, 0x7F, 0x22, 0x00, 0x07};
    esp_err_t err = send_cmds(window, sizeof(window));
    if (err != ESP_OK) {
        return err;
    }

    uint8_t buf[1 + WIDTH];
    for (int page = 0; page < PAGES; page++) {
        buf[0] = 0x40; // Co=0, D/C=1：数据
        memcpy(&buf[1], &s_fb[page * WIDTH], WIDTH);
        err = i2c_master_transmit(s_dev, buf, sizeof(buf), 100);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
