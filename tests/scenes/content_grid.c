#include "content.h"

#include <stdio.h>

enum {
    ID_ROW_H = 28,
    CAL_CELL_W = 120,
    CAL_CELL_H = 100,
};

/* Rows [16..40] and [58..82] are 25-row (700 px) pages of identical rows. */
static bool is_identical_table_row(int32_t r) {
    return (r >= 16 && r <= 40) || (r >= 58 && r <= 82);
}

void sc_draw_identical_table_rect(const sc_font *body, uint32_t doc_h, int32_t ox, int32_t oy, uint32_t w, uint32_t h,
                                  uint8_t *rgba, size_t stride) {
    int32_t max_r = (int32_t)((doc_h + (uint32_t)ID_ROW_H - 1U) / (uint32_t)ID_ROW_H);
    int32_t r0 = oy / ID_ROW_H - 1;
    int32_t r1 = (oy + (int32_t)h) / ID_ROW_H + 1;
    if (r0 < 0) {
        r0 = 0;
    }
    if (r1 > max_r) {
        r1 = max_r;
    }
    sc_rgba ink = {42, 44, 52, 255};
    for (int32_t r = r0; r <= r1; ++r) {
        int32_t ry = r * ID_ROW_H - oy;
        if (ry >= (int32_t)h || ry + ID_ROW_H <= 0) {
            continue;
        }
        bool ident = is_identical_table_row(r);
        if (!ident && (r & 1) != 0) {
            sc_fill_rect(rgba, w, h, stride, 0, ry, (int32_t)w, ID_ROW_H, (sc_rgba){243, 245, 249, 255});
        }
        sc_fill_rect(rgba, w, h, stride, 0, ry, (int32_t)w, 1, (sc_rgba){206, 210, 218, 255});
        if (ident) {
            sc_font_draw(body, rgba, w, h, stride, 18 - ox, ry + 6, "item ----", ink);
            sc_font_draw(body, rgba, w, h, stride, 160 - ox, ry + 6, "pending", ink);
            sc_font_draw(body, rgba, w, h, stride, 280 - ox, ry + 6, "0.00", ink);
            sc_font_draw(body, rgba, w, h, stride, 380 - ox, ry + 6, "queue", ink);
        } else {
            char num[32];
            snprintf(num, sizeof num, "item %04d", r);
            sc_font_draw(body, rgba, w, h, stride, 18 - ox, ry + 6, num, ink);
            sc_font_draw(body, rgba, w, h, stride, 160 - ox, ry + 6, "active", ink);
            sc_font_draw(body, rgba, w, h, stride, 280 - ox, ry + 6, "12.00", ink);
            sc_font_draw(body, rgba, w, h, stride, 380 - ox, ry + 6, "north", ink);
        }
    }
    sc_rgba vline = {216, 220, 228, 255};
    sc_fill_rect(rgba, w, h, stride, 146 - ox, 0, 1, (int32_t)h, vline);
    sc_fill_rect(rgba, w, h, stride, 266 - ox, 0, 1, (int32_t)h, vline);
    sc_fill_rect(rgba, w, h, stride, 366 - ox, 0, 1, (int32_t)h, vline);
}

void sc_draw_calendar_grid_rect(const sc_font *body, const sc_font *small, uint32_t doc_w, uint32_t doc_h, int32_t ox,
                                int32_t oy, uint32_t w, uint32_t h, uint8_t *rgba, size_t stride) {
    int32_t cols = (int32_t)(doc_w / CAL_CELL_W) + 1;
    int32_t rows = (int32_t)(doc_h / CAL_CELL_H) + 1;
    int32_t c0 = ox / CAL_CELL_W - 1;
    int32_t c1 = (ox + (int32_t)w) / CAL_CELL_W + 1;
    int32_t r0 = oy / CAL_CELL_H - 1;
    int32_t r1 = (oy + (int32_t)h) / CAL_CELL_H + 1;
    if (c0 < 0) {
        c0 = 0;
    }
    if (r0 < 0) {
        r0 = 0;
    }
    if (c1 > cols) {
        c1 = cols;
    }
    if (r1 > rows) {
        r1 = rows;
    }
    for (int32_t r = r0; r < r1; ++r) {
        for (int32_t c = c0; c < c1; ++c) {
            int32_t cx = c * CAL_CELL_W - ox;
            int32_t cy = r * CAL_CELL_H - oy;
            bool outer = (r == 0 || c == 0 || r >= rows - 2 || c >= cols - 2);
            sc_fill_rect(rgba, w, h, stride, cx, cy, CAL_CELL_W, 1, (sc_rgba){204, 210, 222, 255});
            sc_fill_rect(rgba, w, h, stride, cx, cy, 1, CAL_CELL_H, (sc_rgba){204, 210, 222, 255});
            if (outer) {
                char tag[24];
                snprintf(tag, sizeof tag, "W%02d-D%02d", r + 1, c + 1);
                sc_fill_rrect(rgba, w, h, stride, cx + 6, cy + 6, CAL_CELL_W - 12, 22, 4,
                              (sc_rgba){226, 234, 246, 255});
                sc_font_draw(body, rgba, w, h, stride, cx + 12, cy + 9, tag, (sc_rgba){36, 48, 72, 255});
                sc_font_draw(small, rgba, w, h, stride, cx + 12, cy + 40, "edge slot", (sc_rgba){92, 98, 114, 255});
            } else {
                /* Interior cells are strictly identical to create 2D grid ambiguity. */
                sc_fill_rrect(rgba, w, h, stride, cx + 8, cy + 28, CAL_CELL_W - 16, 26, 5,
                              (sc_rgba){218, 232, 248, 255});
                sc_fill_rrect(rgba, w, h, stride, cx + 8, cy + 62, CAL_CELL_W - 24, 22, 4,
                              (sc_rgba){234, 242, 226, 255});
                sc_font_draw(small, rgba, w, h, stride, cx + 12, cy + 8, "09:00", (sc_rgba){96, 102, 118, 255});
                sc_font_draw(small, rgba, w, h, stride, cx + 14, cy + 34, "Standup", (sc_rgba){36, 62, 104, 255});
                sc_font_draw(small, rgba, w, h, stride, cx + 14, cy + 67, "Review", (sc_rgba){54, 92, 58, 255});
            }
        }
    }
}
