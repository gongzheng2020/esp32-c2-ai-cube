#pragma once

#include <stdbool.h>

/** Codex 小机器人的表情（对应精灵图里的 9 种脸） */
typedef enum {
    ROBOT_EXPR_NEUTRAL,   // > _
    ROBOT_EXPR_HAPPY,     // ^ ^
    ROBOT_EXPR_LAUGH,     // ⌣ ⌣  闭眼笑
    ROBOT_EXPR_SMUG,      // > ~
    ROBOT_EXPR_LEFT,      // _ <  往左看
    ROBOT_EXPR_SQUINT,    // > <
    ROBOT_EXPR_SURPRISED, // | |
    ROBOT_EXPR_DEAD,      // x x
    ROBOT_EXPR_DIZZY,     // ≈ ≈  晕
    ROBOT_EXPR_COUNT,
} robot_expr_t;

/**
 * 在帧缓冲里画一张脸（调用前需 ssd1306_clear）
 *
 * blink 为 true 时左眼变成一条横线，模拟眨眼。
 */
void robot_face_draw(robot_expr_t expr, bool blink);

/** 表情的串口名字（"neutral"、"happy"……），用于日志和主机命令 */
const char *robot_expr_name(robot_expr_t expr);

/** 按名字查表情，未知名字返回 false 且不修改 *out */
bool robot_expr_parse(const char *name, robot_expr_t *out);
