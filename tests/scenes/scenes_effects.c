#include "scenes.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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

uint32_t sc_header_height(uint32_t view_h) {
    if (view_h >= 360U) {
        return SC_HEADER_H;
    }
    uint32_t h = (view_h / 6U) & ~7U;
    return h < 24U ? 24U : h;
}

uint32_t sc_footer_height(uint32_t view_h) {
    if (view_h >= 360U) {
        return SC_FOOTER_H;
    }
    uint32_t h = (view_h / 7U) & ~7U;
    return h < 24U ? 24U : h;
}

void sc_effect_apply_fade(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, sc_rgba bg, uint32_t top_offset,
                          bool top, bool bottom) {
    uint32_t usable = h > top_offset ? h - top_offset : 0U;
    uint32_t band = 70U;
    if (band > usable / 3U) {
        band = usable / 3U;
    }
    if (top && band > 1U) {
        for (uint32_t i = 0; i < band; ++i) {
            uint32_t y = top_offset + i;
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

void sc_effect_draw_header(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font, uint32_t hdr_h) {
    if (hdr_h > h) {
        hdr_h = h;
    }
    sc_fill_rect(rgba, w, h, stride, 0, 0, (int32_t)w, (int32_t)hdr_h, (sc_rgba){36, 44, 60, 255});
    sc_fill_rect(rgba, w, h, stride, 0, (int32_t)hdr_h - 2, (int32_t)w, 2, (sc_rgba){72, 118, 192, 255});
    int32_t ty = (int32_t)(hdr_h / 2U) - 8;
    sc_font_draw(font, rgba, w, h, stride, 14, ty > 2 ? ty : 2, "Field Notes   Archive   Settings",
                 (sc_rgba){238, 242, 248, 255});
}

void sc_effect_draw_footer(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font, uint32_t foot_h) {
    if (foot_h > h) {
        foot_h = h;
    }
    int32_t y0 = (int32_t)(h - foot_h);
    sc_fill_rect(rgba, w, h, stride, 0, y0, (int32_t)w, (int32_t)foot_h, (sc_rgba){236, 238, 244, 255});
    sc_fill_rect(rgba, w, h, stride, 0, y0, (int32_t)w, 1, (sc_rgba){194, 198, 208, 255});
    int32_t ty = y0 + (int32_t)(foot_h / 2U) - 7;
    sc_font_draw(font, rgba, w, h, stride, 14, ty, "Page 1 of 4   Status: Ready", (sc_rgba){64, 70, 84, 255});
}

static void box_blur_band(uint8_t *rgba, uint32_t w, uint32_t band_h, size_t stride, int radius) {
    uint8_t *tmp = malloc((size_t)band_h * w * 4U);
    if (tmp == NULL) {
        return;
    }
    int span = 2 * radius + 1;
    for (uint32_t y = 0; y < band_h; ++y) {
        const uint8_t *src = rgba + (size_t)y * stride;
        uint8_t *dst = tmp + (size_t)y * w * 4U;
        for (uint32_t x = 0; x < w; ++x) {
            int acc[3] = {0, 0, 0};
            for (int k = -radius; k <= radius; ++k) {
                int sx = (int)x + k;
                if (sx < 0) {
                    sx = 0;
                } else if (sx >= (int)w) {
                    sx = (int)w - 1;
                }
                acc[0] += src[sx * 4 + 0];
                acc[1] += src[sx * 4 + 1];
                acc[2] += src[sx * 4 + 2];
            }
            dst[x * 4U + 0U] = (uint8_t)(acc[0] / span);
            dst[x * 4U + 1U] = (uint8_t)(acc[1] / span);
            dst[x * 4U + 2U] = (uint8_t)(acc[2] / span);
            dst[x * 4U + 3U] = 255U;
        }
    }
    for (uint32_t y = 0; y < band_h; ++y) {
        uint8_t *dst = rgba + (size_t)y * stride;
        for (uint32_t x = 0; x < w; ++x) {
            int acc[3] = {0, 0, 0};
            for (int k = -radius; k <= radius; ++k) {
                int sy = (int)y + k;
                if (sy < 0) {
                    sy = 0;
                } else if (sy >= (int)band_h) {
                    sy = (int)band_h - 1;
                }
                const uint8_t *p = tmp + ((size_t)sy * w + x) * 4U;
                acc[0] += p[0];
                acc[1] += p[1];
                acc[2] += p[2];
            }
            dst[x * 4U + 0U] = (uint8_t)(acc[0] / span);
            dst[x * 4U + 1U] = (uint8_t)(acc[1] / span);
            dst[x * 4U + 2U] = (uint8_t)(acc[2] / span);
        }
    }
    free(tmp);
}

void sc_effect_draw_glass_header(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font,
                                 uint32_t hdr_h) {
    if (hdr_h > h) {
        hdr_h = h;
    }
    box_blur_band(rgba, w, hdr_h, stride, 5);
    sc_fill_rect(rgba, w, h, stride, 0, 0, (int32_t)w, (int32_t)hdr_h, (sc_rgba){34, 42, 58, 150});
    sc_fill_rect(rgba, w, h, stride, 0, (int32_t)hdr_h - 1, (int32_t)w, 1, (sc_rgba){98, 114, 146, 200});
    int32_t ty = (int32_t)(hdr_h / 2U) - 8;
    sc_font_draw(font, rgba, w, h, stride, 14, ty > 2 ? ty : 2, "Session Stream   Filters   Search",
                 (sc_rgba){238, 244, 252, 255});
}

void sc_effect_draw_shrink_header(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font,
                                  bool expanded) {
    uint32_t hdr_h = expanded ? SC_SHRINK_BIG_H : SC_SHRINK_SMALL_H;
    if (hdr_h > h) {
        hdr_h = h;
    }
    sc_fill_rect(rgba, w, h, stride, 0, 0, (int32_t)w, (int32_t)hdr_h, (sc_rgba){34, 48, 72, 255});
    sc_fill_rect(rgba, w, h, stride, 0, (int32_t)hdr_h - 2, (int32_t)w, 2, (sc_rgba){94, 144, 218, 255});
    if (expanded) {
        sc_font_draw(font, rgba, w, h, stride, 18, 18, "Field Ledger   Annual Report", (sc_rgba){246, 248, 252, 255});
        sc_font_draw(font, rgba, w, h, stride, 18, 50, "Summary   Charts   Export   Help",
                     (sc_rgba){186, 204, 230, 255});
    } else {
        sc_font_draw(font, rgba, w, h, stride, 18, 16, "Field Ledger   Compact", (sc_rgba){242, 246, 252, 255});
    }
}

void sc_effect_draw_floating_ui(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font) {
    int32_t sw = (int32_t)w > SC_SEARCH_W + 40 ? SC_SEARCH_W : (int32_t)w / 2;
    sc_fill_rrect(rgba, w, h, stride, SC_SEARCH_X, SC_SEARCH_Y, sw, SC_SEARCH_H, 8, (sc_rgba){252, 252, 254, 255});
    sc_stroke_rrect(rgba, w, h, stride, SC_SEARCH_X, SC_SEARCH_Y, sw, SC_SEARCH_H, 8, (sc_rgba){140, 148, 164, 255});
    sc_font_draw(font, rgba, w, h, stride, SC_SEARCH_X + 14, SC_SEARCH_Y + 12, "Search map...",
                 (sc_rgba){110, 116, 128, 255});

    int32_t fx = (int32_t)w - SC_FAB_W - SC_FAB_MARGIN;
    int32_t fy = (int32_t)h - SC_FAB_H - SC_FAB_MARGIN;
    if (fx > 0 && fy > 0) {
        sc_fill_rrect(rgba, w, h, stride, fx, fy, SC_FAB_W, SC_FAB_H, 12, (sc_rgba){44, 108, 196, 255});
        sc_fill_rect(rgba, w, h, stride, fx + 22, fy + 12, 4, 24, (sc_rgba){255, 255, 255, 255});
        sc_fill_rect(rgba, w, h, stride, fx + 12, fy + 22, 24, 4, (sc_rgba){255, 255, 255, 255});
    }
}

static const char *const POINTER_SHAPE[20] = {
    "W               ", "WW              ", "WBW             ", "WBBW            ", "WBBBW           ",
    "WBBBBW          ", "WBBBBBW         ", "WBBBBBBW        ", "WBBBBBBBW       ", "WBBBBBBBBW      ",
    "WBBBBBBBBBW     ", "WBBBBBBBBBBW    ", "WBBBBBBWWWWW    ", "WBBBWBBW        ", "WBBW WBBW       ",
    "WBW  WBBW       ", "WW    WBBW      ", "W     WBBW      ", "       WW       ", "                ",
};

bool sc_effect_pointer_pixel(int32_t vx, int32_t vy, int32_t px, int32_t py, uint8_t out_rgba[4]) {
    int32_t r = vy - py;
    int32_t c = vx - px;
    if (r < 0 || r >= 20 || c < 0 || c >= 16) {
        return false;
    }
    char ch = POINTER_SHAPE[r][c];
    if (ch == ' ') {
        return false;
    }
    uint8_t v = (ch == 'W') ? 255U : 16U;
    out_rgba[0] = v;
    out_rgba[1] = v;
    out_rgba[2] = v;
    out_rgba[3] = 255U;
    return true;
}

void sc_effect_draw_pointer(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, int32_t px, int32_t py) {
    for (int r = 0; r < 20; ++r) {
        int32_t dy = py + r;
        if (dy < 0 || dy >= (int32_t)h) {
            continue;
        }
        uint8_t *row = rgba + (size_t)dy * stride;
        for (int c = 0; c < 16; ++c) {
            char ch = POINTER_SHAPE[r][c];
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

static void scrollbar_thumb_geom(uint32_t h, double frac, int32_t *out_ty, int32_t *out_th) {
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
    *out_ty = 4 + (int32_t)(frac * (double)(travel > 0 ? travel : 0) + 0.5);
    *out_th = thumb_h;
}

void sc_effect_draw_scrollbar(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, double frac) {
    if (w <= SC_SCROLLBAR_W) {
        return;
    }
    int32_t sx = (int32_t)(w - SC_SCROLLBAR_W);
    sc_fill_rect(rgba, w, h, stride, sx, 0, SC_SCROLLBAR_W, (int32_t)h, (sc_rgba){232, 234, 240, 255});
    sc_fill_rect(rgba, w, h, stride, sx, 0, 1, (int32_t)h, (sc_rgba){204, 208, 218, 255});
    int32_t ty = 0;
    int32_t thumb_h = 0;
    scrollbar_thumb_geom(h, frac, &ty, &thumb_h);
    sc_fill_rrect(rgba, w, h, stride, sx + 3, ty, SC_SCROLLBAR_W - 6, thumb_h, 4, (sc_rgba){138, 144, 158, 255});
}

bool sc_effect_scrollbar_pixel(uint32_t w, uint32_t h, double frac, int32_t vx, int32_t vy, uint8_t out_rgba[4]) {
    if (w <= SC_SCROLLBAR_W) {
        return false;
    }
    int32_t sx = (int32_t)(w - SC_SCROLLBAR_W);
    if (vx < sx || vx >= (int32_t)w || vy < 0 || vy >= (int32_t)h) {
        return false;
    }
    if (vx == sx) {
        out_rgba[0] = 204U;
        out_rgba[1] = 208U;
        out_rgba[2] = 218U;
        out_rgba[3] = 255U;
        return true;
    }
    out_rgba[0] = 232U;
    out_rgba[1] = 234U;
    out_rgba[2] = 240U;
    out_rgba[3] = 255U;
    int32_t ty = 0;
    int32_t thumb_h = 0;
    scrollbar_thumb_geom(h, frac, &ty, &thumb_h);
    sc_fill_rrect(out_rgba, 1U, 1U, 4U, (sx + 3) - vx, ty - vy, SC_SCROLLBAR_W - 6, thumb_h, 4,
                  (sc_rgba){138, 144, 158, 255});
    return true;
}

void sc_effect_draw_carousel(uint8_t *rgba, uint32_t vw, uint32_t vh, size_t stride, const sc_font *font, int32_t doc_x,
                             int32_t doc_y, int32_t box_x, int32_t box_y, int32_t box_w, int32_t box_h,
                             uint32_t frame_idx) {
    int32_t rx = box_x - doc_x;
    int32_t ry = box_y - doc_y;
    if (ry + box_h <= 0 || ry >= (int32_t)vh || rx + box_w <= 0 || rx >= (int32_t)vw) {
        return;
    }
    sc_fill_rrect(rgba, vw, vh, stride, rx, ry, box_w, box_h, 8, (sc_rgba){236, 239, 245, 255});
    static const sc_rgba CARDS[5] = {
        {74, 130, 198, 255}, {198, 102, 84, 255}, {80, 162, 118, 255}, {160, 100, 188, 255}, {204, 148, 62, 255},
    };
    int32_t card_w = 136;
    int32_t gap = 14;
    int32_t pitch = card_w + gap;
    int32_t shift = (int32_t)(frame_idx * 14U) % (pitch * 5);
    for (int k = -1; k < 10; ++k) {
        int32_t cx = rx + 12 + k * pitch - shift;
        if (cx + card_w <= rx + 4 || cx >= rx + box_w - 4) {
            continue;
        }
        int32_t clip_x0 = cx < rx + 6 ? rx + 6 : cx;
        int32_t clip_x1 = cx + card_w > rx + box_w - 6 ? rx + box_w - 6 : cx + card_w;
        int idx = ((k % 5) + 5) % 5;
        sc_fill_rect(rgba, vw, vh, stride, clip_x0, ry + 14, clip_x1 - clip_x0, box_h - 28, CARDS[idx]);
        if (cx >= rx + 10 && cx + 80 <= rx + box_w - 6) {
            char label[24];
            snprintf(label, sizeof label, "Slide %d", idx + 1);
            sc_font_draw(font, rgba, vw, vh, stride, cx + 12, ry + box_h / 2 - 8, label, (sc_rgba){250, 250, 254, 255});
        }
    }
    sc_stroke_rrect(rgba, vw, vh, stride, rx, ry, box_w, box_h, 8, (sc_rgba){176, 184, 198, 255});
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

void sc_effect_sample_blur_2d_rgb24(const uint8_t *src_rgba, uint32_t sw, uint32_t sh, size_t src_stride, double sub_x,
                                    double sub_y, uint32_t vw, uint32_t vh, uint8_t *dst_rgb24) {
    /* Separable 3-tap Gaussian (sigma = 0.45) over bilinear sub-pixel shifted image. */
    static const float K[3] = {0.072f, 0.856f, 0.072f};
    float fx = (float)sub_x;
    float fy = (float)sub_y;
    float ix = 1.0f - fx;
    float iy = 1.0f - fy;
    float *tmp = malloc((size_t)(vh + 2U) * vw * 3U * sizeof *tmp);
    if (tmp == NULL) {
        return;
    }
    for (uint32_t y = 0; y < vh + 2U; ++y) {
        int sy0 = (int)y - 1;
        if (sy0 < 0) {
            sy0 = 0;
        }
        if (sy0 >= (int)sh - 1) {
            sy0 = (int)sh - 2;
        }
        const uint8_t *r0 = src_rgba + (size_t)sy0 * src_stride;
        const uint8_t *r1 = src_rgba + (size_t)(sy0 + 1) * src_stride;
        float *trow = tmp + (size_t)y * vw * 3U;
        for (uint32_t x = 0; x < vw; ++x) {
            float acc[3] = {0.0f, 0.0f, 0.0f};
            for (int kx = -1; kx <= 1; ++kx) {
                int sx0 = (int)x + kx;
                if (sx0 < 0) {
                    sx0 = 0;
                }
                if (sx0 >= (int)sw - 1) {
                    sx0 = (int)sw - 2;
                }
                float w = K[kx + 1];
                const uint8_t *p00 = r0 + (size_t)sx0 * 4U;
                const uint8_t *p10 = r0 + (size_t)(sx0 + 1) * 4U;
                const uint8_t *p01 = r1 + (size_t)sx0 * 4U;
                const uint8_t *p11 = r1 + (size_t)(sx0 + 1) * 4U;
                for (int c = 0; c < 3; ++c) {
                    float top = (float)p00[c] * ix + (float)p10[c] * fx;
                    float bot = (float)p01[c] * ix + (float)p11[c] * fx;
                    acc[c] += w * (top * iy + bot * fy);
                }
            }
            trow[x * 3U + 0U] = acc[0];
            trow[x * 3U + 1U] = acc[1];
            trow[x * 3U + 2U] = acc[2];
        }
    }
    for (uint32_t y = 0; y < vh; ++y) {
        const float *t0 = tmp + (size_t)y * vw * 3U;
        const float *t1 = tmp + (size_t)(y + 1U) * vw * 3U;
        const float *t2 = tmp + (size_t)(y + 2U) * vw * 3U;
        uint8_t *out_row = dst_rgb24 + (size_t)y * vw * 3U;
        for (uint32_t i = 0; i < vw * 3U; ++i) {
            float v = K[0] * t0[i] + K[1] * t1[i] + K[2] * t2[i];
            out_row[i] = clamp_u8((int)(v + 0.5f));
        }
    }
    free(tmp);
}
