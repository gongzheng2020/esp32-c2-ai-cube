#include "robot_face.h"

#include "ssd1306.h"

// 左右符号中心
#define LX 44
#define RX 88
#define CY 32

// 3 px 粗的线
static void tline(int x0, int y0, int x1, int y1)
{
    ssd1306_line(x0, y0, x1, y1);
    ssd1306_line(x0 + 1, y0, x1 + 1, y1);
    ssd1306_line(x0, y0 + 1, x1, y1 + 1);
    ssd1306_line(x0 + 2, y0, x1 + 2, y1);
    ssd1306_line(x0, y0 + 2, x1, y1 + 2);
}

static void chevron_right(int cx, int cy)
{
    tline(cx - 12, cy - 20, cx + 12, cy);
    tline(cx + 12, cy, cx - 12, cy + 20);
}

static void chevron_left(int cx, int cy)
{
    tline(cx + 12, cy - 20, cx - 12, cy);
    tline(cx - 12, cy, cx + 12, cy + 20);
}

static void underline(int cx, int cy)
{
    tline(cx - 13, cy, cx + 13, cy);
}

static void smile(int cx, int cy)
{
    tline(cx - 14, cy - 1, cx - 6, cy + 6);
    tline(cx - 6, cy + 6, cx + 6, cy + 6);
    tline(cx + 6, cy + 6, cx + 14, cy - 1);
}

static void bar(int cx, int cy)
{
    tline(cx, cy - 18, cx, cy + 16);
}

static void cross(int cx, int cy)
{
    tline(cx - 11, cy - 11, cx + 11, cy + 11);
    tline(cx + 11, cy - 11, cx - 11, cy + 11);
}

static void caret(int cx, int cy)
{
    tline(cx - 12, cy + 6, cx, cy - 8);
    tline(cx, cy - 8, cx + 12, cy + 6);
}

void robot_face_draw(robot_expr_t expr, bool blink)
{
    bool can_blink = (expr == ROBOT_EXPR_NEUTRAL || expr == ROBOT_EXPR_HAPPY ||
                      expr == ROBOT_EXPR_SQUINT);

    // 左符号
    if (can_blink && blink) {
        underline(LX, CY);
    } else {
        switch (expr) {
        case ROBOT_EXPR_WINK:
            caret(LX, CY);
            break;
        case ROBOT_EXPR_SURPRISED:
            bar(LX, CY);
            break;
        case ROBOT_EXPR_DEAD:
            cross(LX, CY);
            break;
        case ROBOT_EXPR_SLEEPY:
            underline(LX, CY);
            break;
        default:
            chevron_right(LX, CY);
            break;
        }
    }

    // 右符号
    switch (expr) {
    case ROBOT_EXPR_NEUTRAL:
    case ROBOT_EXPR_WINK:
        underline(RX, CY + 8);
        break;
    case ROBOT_EXPR_HAPPY:
        smile(RX, CY);
        break;
    case ROBOT_EXPR_SQUINT:
        chevron_left(RX, CY);
        break;
    case ROBOT_EXPR_SURPRISED:
        bar(RX, CY);
        break;
    case ROBOT_EXPR_DEAD:
        cross(RX, CY);
        break;
    case ROBOT_EXPR_SLEEPY:
        underline(RX, CY);
        break;
    default:
        break;
    }
}
