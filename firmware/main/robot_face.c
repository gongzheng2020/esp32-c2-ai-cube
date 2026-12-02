#include "robot_face.h"

#include <string.h>

#include "ssd1306.h"

static const char *k_expr_names[ROBOT_EXPR_COUNT] = {
    "neutral", "happy", "laugh", "smug", "left",
    "squint", "surprised", "dead", "dizzy",
};

// 左右符号中心：尽量贴边，眼距拉满
#define LX 23
#define RX 104
#define CY 31

#define CHEV_HW 20 // 人字形半宽
#define CHEV_HH 27 // 人字形半高
#define MOUTH_HW 20
#define THICK 4

// 粗线：按 4 px 描边
static void tline(int x0, int y0, int x1, int y1)
{
    for (int i = 0; i < THICK; i++) {
        ssd1306_line(x0 + i, y0, x1 + i, y1);
        ssd1306_line(x0, y0 + i, x1, y1 + i);
    }
}

static void polyline(const int (*pts)[2], int n, int cx, int cy)
{
    for (int i = 0; i + 1 < n; i++) {
        tline(cx + pts[i][0], cy + pts[i][1], cx + pts[i + 1][0], cy + pts[i + 1][1]);
    }
}

static void chevron_right(int cx, int cy)
{
    tline(cx - CHEV_HW, cy - CHEV_HH, cx + CHEV_HW, cy);
    tline(cx + CHEV_HW, cy, cx - CHEV_HW, cy + CHEV_HH);
}

static void chevron_left(int cx, int cy)
{
    tline(cx + CHEV_HW, cy - CHEV_HH, cx - CHEV_HW, cy);
    tline(cx - CHEV_HW, cy, cx + CHEV_HW, cy + CHEV_HH);
}

static void underline(int cx, int cy)
{
    tline(cx - MOUTH_HW, cy, cx + MOUTH_HW, cy);
}

// ⌣ 闭眼笑的眼睛
static void u_eye(int cx, int cy)
{
    static const int pts[5][2] = {
        {-13, -6}, {-8, 1}, {0, 4}, {8, 1}, {13, -6},
    };
    polyline(pts, 5, cx, cy);
}

// ^ 开心时的眼睛
static void caret(int cx, int cy)
{
    tline(cx - CHEV_HW, cy + 6, cx, cy - 14);
    tline(cx, cy - 14, cx + CHEV_HW, cy + 6);
}

// ~ 得意的嘴
static void wave_mouth(int cx, int cy)
{
    static const int pts[5][2] = {
        {-13, 0}, {-7, -5}, {0, 0}, {7, 5}, {13, 0},
    };
    polyline(pts, 5, cx, cy);
}

// ≈ 晕眩的眼睛
static void squiggle(int cx, int cy)
{
    static const int pts[5][2] = {
        {-13, -4}, {-7, 4}, {0, -4}, {7, 4}, {13, -4},
    };
    polyline(pts, 5, cx, cy);
}

static void bar(int cx, int cy)
{
    tline(cx, cy - 28, cx, cy + 28);
}

static void cross(int cx, int cy)
{
    tline(cx - 16, cy - 16, cx + 16, cy + 16);
    tline(cx + 16, cy - 16, cx - 16, cy + 16);
}

void robot_face_draw(robot_expr_t expr, bool blink)
{
    switch (expr) {
    case ROBOT_EXPR_NEUTRAL:
        if (blink) {
            underline(LX, CY);
        } else {
            chevron_right(LX, CY);
        }
        underline(RX, CY + 10);
        break;

    case ROBOT_EXPR_HAPPY:
        caret(LX, CY);
        caret(RX, CY);
        break;

    case ROBOT_EXPR_LAUGH:
        u_eye(LX, CY);
        u_eye(RX, CY);
        break;

    case ROBOT_EXPR_SMUG:
        if (blink) {
            underline(LX, CY);
        } else {
            chevron_right(LX, CY);
        }
        wave_mouth(RX, CY + 6);
        break;

    case ROBOT_EXPR_LEFT:
        underline(LX, CY + 10);
        chevron_left(RX, CY);
        break;

    case ROBOT_EXPR_SQUINT:
        if (blink) {
            underline(LX, CY);
        } else {
            chevron_right(LX, CY);
        }
        chevron_left(RX, CY);
        break;

    case ROBOT_EXPR_SURPRISED:
        bar(LX, CY);
        bar(RX, CY);
        break;

    case ROBOT_EXPR_DEAD:
        cross(LX, CY);
        cross(RX, CY);
        break;

    case ROBOT_EXPR_DIZZY:
        squiggle(LX, CY);
        squiggle(RX, CY);
        break;

    default:
        break;
    }
}

const char *robot_expr_name(robot_expr_t expr)
{
    if (expr < 0 || expr >= ROBOT_EXPR_COUNT) {
        return "unknown";
    }
    return k_expr_names[expr];
}

bool robot_expr_parse(const char *name, robot_expr_t *out)
{
    for (int i = 0; i < ROBOT_EXPR_COUNT; i++) {
        if (strcmp(name, k_expr_names[i]) == 0) {
            *out = (robot_expr_t)i;
            return true;
        }
    }
    return false;
}
