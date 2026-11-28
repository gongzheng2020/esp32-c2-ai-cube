#include "robot_face.h"

#include "ssd1306.h"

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

// 圆弧近似：半径 20，取 30°~150° 的 7 个点
static void smile(int cx, int cy)
{
    static const int arc[7][2] = {
        {17, 10}, {13, 15}, {7, 19}, {0, 20}, {-7, 19}, {-13, 15}, {-17, 10},
    };
    for (int i = 0; i < 6; i++) {
        tline(cx + arc[i][0], cy - 8 + arc[i][1],
              cx + arc[i + 1][0], cy - 8 + arc[i + 1][1]);
    }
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

static void caret(int cx, int cy)
{
    tline(cx - CHEV_HW, cy + 6, cx, cy - 14);
    tline(cx, cy - 14, cx + CHEV_HW, cy + 6);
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
        underline(RX, CY + 10);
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
