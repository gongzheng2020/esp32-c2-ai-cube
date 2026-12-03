#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/**
 * 初始化 SSD1306（128x64，I2C）
 *
 * 先按 hz 建总线并探测；探测失败会退回 100 kHz 再试一次。
 */
esp_err_t ssd1306_init(uint8_t addr, int sda_gpio, int scl_gpio, uint32_t hz);

bool ssd1306_ready(void);

/**
 * 切换明/暗两档。本模块忽略 0x81 对比度，实际调的是预充电和 VCOMH。
 * 只改亮度，不重绘，可随时调用。
 */
esp_err_t ssd1306_set_dim(bool dim);

void ssd1306_clear(void);
void ssd1306_pixel(int x, int y);
void ssd1306_line(int x0, int y0, int x1, int y1);

/** 5x7 点阵文字，目前只包含 "AI CUBE" 用到的字符 */
void ssd1306_text(int x, int y, const char *text);

/** 把整个 1 KB 帧缓冲刷到屏上 */
esp_err_t ssd1306_flush(void);
