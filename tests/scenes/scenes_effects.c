#include "scenes.h"

#include <math.h>
#include <string.h>

static uint8_t clamp_u8(int v) {
    if (v < 0) {
        return 0;
    }
    if (v > 255) {
        return 255;
    }
    return (uint8_t)v;
}

void sc_effect_apply_fade(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, sc_rgba bg, bool top, bool bottom) {
    uint32_t band = 70U;
    if (band > h / 2U) {
        band = h / 2U;
    }
    if (top && band > 1U) {
        for (uint32_t y = 0; y < band; ++y) {
            float a = (float)y / (float)(band - 1U);
            float inv = 1.0f - a;
            uint8_t *row = rgba + (size_t)y * stride;
            for (uint32_t x = 0; x < w; ++x) {
                uint8_t *p = row + (size_t)x * 4U;
                p[0] = (uint8_t)(p[0] * a + bg.r * inv + 0.5f);
                p[1] = (uint8_t)(p[1] * a + bg.g * inv + 0.5f);
                p[2] = (uint8_t)(p[2] * a + bg.b * inv + 0.5f);
            }
        }
    }
    if (bottom && band > 1U) {
        for (uint32_t i = 0; i < band; ++i) {
            uint32_t y = h - 1U - i;
            float a = (float)i / (float)(band - 1U);
            float inv = 1.0f - a;
            uint8_t *row = rgba + (size_t)y * stride;
            for (uint32_t x = 0; x < w; ++x) {
                uint8_t *p = row + (size_t)x * 4U;
                p[0] = (uint8_t)(p[0] * a + bg.r * inv + 0.5f);
                p[1] = (uint8_t)(p[1] * a + bg.g * inv + 0.5f);
                p[2] = (uint8_t)(p[2] * a + bg.b * inv + 0.5f);
            }
        }
    }
}

void sc_effect_draw_header(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font) {
    sc_fill_rect(rgba, w, h, stride, 0, 0, (int32_t)w, SC_HEADER_H, (sc_rgba){36, 44, 60, 255});
    sc_fill_rect(rgba, w, h, stride, 0, SC_HEADER_H - 2, (int32_t)w, 2, (sc_rgba){72, 118, 192, 255});
    sc_font_draw(font, rgba, w, h, stride, 18, 18, "Field Notes   Archive   Settings", (sc_rgba){238, 242, 248, 255});
}

void sc_effect_draw_footer(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font) {
    int32_t y0 = (int32_t)h - SC_FOOTER_H;
    sc_fill_rect(rgba, w, h, stride, 0, y0, (int32_t)w, SC_FOOTER_H, (sc_rgba){236, 238, 244, 255});
    sc_fill_rect(rgba, w, h, stride, 0, y0, (int32_t)w, 1, (sc_rgba){194, 198, 208, 255});
    sc_font_draw(font, rgba, w, h, stride, 18, y0 + 16, "Page 1 of 4   Status: Ready", (sc_rgba){64, 70, 84, 255});
}

void sc_effect_draw_floating_ui(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font) {
    sc_fill_rrect(rgba, w, h, stride, SC_SEARCH_X, SC_SEARCH_Y, SC_SEARCH_W, SC_SEARCH_H, 8,
                  (sc_rgba){252, 252, 254, 255});
    sc_stroke_rrect(rgba, w, h, stride, SC_SEARCH_X, SC_SEARCH_Y, SC_SEARCH_W, SC_SEARCH_H, 8,
                    (sc_rgba){140, 148, 164, 255});
    sc_font_draw(font, rgba, w, h, stride, SC_SEARCH_X + 14, SC_SEARCH_Y + 12, "Search map...",
                 (sc_rgba){110, 116, 128, 255});

    int32_t fx = (int32_t)w - SC_FAB_W - SC_FAB_MARGIN;
    int32_t fy = (int32_t)h - SC_FAB_H - SC_FAB_MARGIN;
    sc_fill_rrect(rgba, w, h, stride, fx, fy, SC_FAB_W, SC_FAB_H, 12, (sc_rgba){44, 108, 196, 255});
    sc_fill_rect(rgba, w, h, stride, fx + 22, fy + 12, 4, 24, (sc_rgba){255, 255, 255, 255});
    sc_fill_rect(rgba, w, h, stride, fx + 12, fy + 22, 24, 4, (sc_rgba){255, 255, 255, 255});
}

void sc_effect_draw_pointer(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, int32_t px, int32_t py) {
    /* 16x22 crisp arrow pointer: 'W' white outline, 'B' black interior. */
    static const char *const SHAPE[20] = {
        "W               ", "WW              ", "WBW             ", "WBBW            ", "WBBBW           ",
        "WBBBBW          ", "WBBBBBW         ", "WBBBBBBW        ", "WBBBBBBBW       ", "WBBBBBBBBW      ",
        "WBBBBBBBBBW     ", "WBBBBBBBBBBW    ", "WBBBBBBWWWWW    ", "WBBBWBBW        ", "WBBW WBBW       ",
        "WBW  WBBW       ", "WW    WBBW      ", "W     WBBW      ", "       WW       ", "                ",
    };
    for (int r = 0; r < 20; ++r) {
        int32_t dy = py + r;
        if (dy < 0 || dy >= (int32_t)h) {
            continue;
        }
        uint8_t *row = rgba + (size_t)dy * stride;
        for (int c = 0; c < 16; ++c) {
            char ch = SHAPE[r][c];
            if (ch == ' ') {
                continue;
            }
            int32_t dx = px + c;
            if (dx < 0 || dx >= (int32_t)w) {
                continue;
            }
            uint8_t *p = row + (size_t)dx * 4U;
            uint8_t v = (ch == 'W') ? 255U : 16U;
            p[0] = v;
            p[1] = v;
            p[2] = v;
            p[3] = 255U;
        }
    }
}

void sc_effect_draw_scrollbar(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, double frac) {
    if (w <= SC_SCROLLBAR_W) {
        return;
    }
    int32_t sx = (int32_t)(w - SC_SCROLLBAR_W);
    sc_fill_rect(rgba, w, h, stride, sx, 0, SC_SCROLLBAR_W, (int32_t)h, (sc_rgba){232, 234, 240, 255});
    sc_fill_rect(rgba, w, h, stride, sx, 0, 1, (int32_t)h, (sc_rgba){204, 208, 218, 255});
    int32_t thumb_h = 84;
    if (thumb_h > (int32_t)h / 2) {
        thumb_h = (int32_t)h / 2;
    }
    if (frac < 0.0) {
        frac = 0.0;
    }
    if (frac > 1.0) {
        frac = 1.0;
    }
    int32_t travel = (int32_t)h - thumb_h - 8;
    int32_t ty = 4 + (int32_t)(frac * (double)(travel > 0 ? travel : 0) + 0.5);
    sc_fill_rrect(rgba, w, h, stride, sx + 3, ty, SC_SCROLLBAR_W - 6, thumb_h, 4, (sc_rgba){138, 144, 158, 255});
}

void sc_effect_apply_flicker(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, int delta) {
    if (delta == 0) {
        return;
    }
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *row = rgba + (size_t)y * stride;
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t *p = row + (size_t)x * 4U;
            p[0] = clamp_u8((int)p[0] + delta);
            p[1] = clamp_u8((int)p[1] + delta);
            p[2] = clamp_u8((int)p[2] + delta);
        }
    }
}

void sc_effect_sample_blur_rgb24(const uint8_t *src_rgba, uint32_t sw, uint32_t sh, size_t src_stride, double sub_y,
                                 uint32_t vw, uint32_t vh, uint8_t *dst_rgb24) {
    /* 3x3 Gaussian kernel for sigma = 0.45 over linearly shifted sub-pixel rows. */
    static const float K[3] = {0.072f, 0.856f, 0.072f};
    float fy = (float)sub_y;
    float iy = 1.0f - fy;
    for (uint32_t y = 0; y < vh; ++y) {
        uint8_t *out_row = dst_rgb24 + (size_t)y * vw * 3U;
        for (uint32_t x = 0; x < vw; ++x) {
            float acc[3] = {0.0f, 0.0f, 0.0f};
            for (int ky = -1; ky <= 1; ++ky) {
                int sy0 = (int)y + ky;
                if (sy0 < 0) {
                    sy0 = 0;
                }
                if (sy0 >= (int)sh - 1) {
                    sy0 = (int)sh - 2;
                }
                const uint8_t *r0 = src_rgba + (size_t)sy0 * src_stride;
                const uint8_t *r1 = src_rgba + (size_t)(sy0 + 1) * src_stride;
                for (int kx = -1; kx <= 1; ++kx) {
                    int sx = (int)x + kx;
                    if (sx < 0) {
                        sx = 0;
                    }
                    if (sx >= (int)sw) {
                        sx = (int)sw - 1;
                    }
                    float w = K[ky + 1] * K[kx + 1];
                    const uint8_t *p0 = r0 + (size_t)sx * 4U;
                    const uint8_t *p1 = r1 + (size_t)sx * 4U;
                    acc[0] += w * ((float)p0[0] * iy + (float)p1[0] * fy);
                    acc[1] += w * ((float)p0[1] * iy + (float)p1[1] * fy);
                    acc[2] += w * ((float)p0[2] * iy + (float)p1[2] * fy);
                }
            }
            out_row[x * 3U + 0U] = clamp_u8((int)(acc[0] + 0.5f));
            out_row[x * 3U + 1U] = clamp_u8((int)(acc[1] + 0.5f));
            out_row[x * 3U + 2U] = clamp_u8((int)(acc[2] + 0.5f));
        }
    }
}
