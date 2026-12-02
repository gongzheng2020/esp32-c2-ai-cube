#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "robot_face.h"

/**
 * 主机（CodeBuddy 守护进程）通过 UART0 发来的表情命令。
 *
 * 同一帧内可能收到多条命令，字段会被合并：例如先 "E laugh 2000"
 * 再 "B 1"，out->set_expr 和 out->blink_set 都为 true。
 */
typedef struct {
    bool set_expr;      // 本批命令里是否指定了新表情
    robot_expr_t expr;
    bool set_work;      // 本批命令里是否指定了工作模式（"E work"）
    bool work;          // true = 固件按固定间隔轮换工作中三张脸
    uint32_t ttl_ms;    // 0 = 一直保持；否则到期回落 happy
    bool blink_set;     // 本批命令里是否显式指定了眨眼
    bool blink;
} face_cmd_t;

/**
 * 在 UART0 上装驱动并开始接收命令。
 *
 * UART0 同时是 console，引脚和波特率都沿用 console 的默认配置
 * （TX=GPIO20，RX=GPIO19，CONFIG_ESP_CONSOLE_UART_BAUDRATE），
 * 所以这里既不调用 uart_set_pin 也不调用 uart_param_config。
 * 初始化成功后主动发一条 "@BOOT\n"。
 */
bool face_link_init(void);

/**
 * 非阻塞读一次串口，解析出完整命令行就返回 true 并填充 out。
 *
 * 必须在主循环里轮询，timeout 固定为 0，不阻塞 30 fps 节拍。
 */
bool face_link_poll(face_cmd_t *out);
