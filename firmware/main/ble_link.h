#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * BLE 外设侧的控制通道。
 *
 * GATT 服务与 UART 使用同一套文本行协议：
 *   RX（write）      主机 -> 方块   E/B/PING/V
 *   TX（notify）     方块 -> 主机   @BOOT/@PONG/@V/@ERR
 *
 * 不配对、不加密，连接后即可读写；断开后自动重新广播。
 */

/** 初始化 NimBLE 并开始广播。返回 false 时串口通道仍然可用。 */
bool ble_link_init(void);

/** 从 BLE 接收队列取字节（非阻塞），供 face_link_poll 统一解析。 */
int ble_link_read(uint8_t *buf, size_t max);

/** 把一行应答发给已连接的主机；未连接或未初始化时静默忽略。 */
void ble_link_notify_line(const char *line);
