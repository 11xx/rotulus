#include "glyphs.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct glyph_def {
    uint8_t advance;
    const char *strokes;
} glyph_def;

/* Coordinates are hex digits (0..15): cap top 1, x-height 5, baseline 11 (B), descender 14 (E). */
static const glyph_def GLYPHS[95] = {
    [0] = {5, ""}, /* ' ' */
    [1] = {4, "2128;2B2B"}, /* '!' */
    [2] = {6, "2124;5154"}, /* '"' */
    [3] = {9, "312B;716B;1484;1888"}, /* '#' */
    [4] = {8, "404C;7362221315266677796B2B1A"}, /* '$' */
    [5] = {10, "2B81;1232341412;68888A6A68"}, /* '%' */
    [6] = {9, "8B25141221415254171A2B5B87"}, /* '&' */
    [7] = {3, "1114"}, /* '\'' */
    [8] = {5, "4123294B"}, /* '(' */
    [9] = {5, "1133391B"}, /* ')' */
    [10] = {7, "3238;1456;5416"}, /* '*' */
    [11] = {8, "4349;1676"}, /* '+' */
    [12] = {4, "2A2B1D"}, /* ',' */
    [13] = {6, "1656"}, /* '-' */
    [14] = {4, "2B2B"}, /* '.' */
    [15] = {7, "1B61"}, /* '/' */
    [16] = {8, "2151626A5B2B1A1221;2953"}, /* '0' */
    [17] = {7, "23414B;2B6B"}, /* '1' */
    [18] = {8, "13215162641B6B"}, /* '2' */
    [19] = {8, "12215162645535;55666A5B2B1A"}, /* '3' */
    [20] = {8, "5B511777"}, /* '4' */
    [21] = {8, "61111555666A5B2B1A"}, /* '5' */
    [22] = {8, "625121121A2B5B6A66552516"}, /* '6' */
    [23] = {8, "11613B"}, /* '7' */
    [24] = {8, "215162645525141221;25161A2B5B6A6655"}, /* '8' */
    [25] = {8, "1A2B5B6A6251211215265665"}, /* '9' */
    [26] = {4, "2525;2A2A"}, /* ':' */
    [27] = {4, "2525;2A2B1D"}, /* ';' */
    [28] = {7, "62166A"}, /* '<' */
    [29] = {8, "1464;1868"}, /* '=' */
    [30] = {7, "12661A"}, /* '>' */
    [31] = {8, "13215162644648;4B4B"}, /* '?' */
    [32] = {10, "6859493836456569798883613113193B7B"}, /* '@' */
    [33] = {9, "1B417B;2868"}, /* 'A' */
    [34] = {9, "1B115162645515;55767A5B1B"}, /* 'B' */
    [35] = {9, "73613113193B6B79"}, /* 'C' */
    [36] = {9, "1B115173795B1B"}, /* 'D' */
    [37] = {8, "61111B6B;1656"}, /* 'E' */
    [38] = {8, "61111B;1656"}, /* 'F' */
    [39] = {9, "73613113193B6B797646"}, /* 'G' */
    [40] = {9, "111B;717B;1676"}, /* 'H' */
    [41] = {5, "1131;212B;1B3B"}, /* 'I' */
    [42] = {7, "51594B2B19"}, /* 'J' */
    [43] = {9, "111B;71167B"}, /* 'K' */
    [44] = {8, "111B6B"}, /* 'L' */
    [45] = {10, "1B1156919B"}, /* 'M' */
    [46] = {9, "1B117B71"}, /* 'N' */
    [47] = {9, "316173796B3B191331"}, /* 'O' */
    [48] = {8, "1B115162655616"}, /* 'P' */
    [49] = {9, "316173796B3B191331;588C"}, /* 'Q' */
    [50] = {9, "1B115162655616;467B"}, /* 'R' */
    [51] = {8, "62512112142556676A5B2B1A"}, /* 'S' */
    [52] = {9, "1171;414B"}, /* 'T' */
    [53] = {9, "11193B5B7971"}, /* 'U' */
    [54] = {9, "114B71"}, /* 'V' */
    [55] = {10, "113B557B91"}, /* 'W' */
    [56] = {9, "117B;711B"}, /* 'X' */
    [57] = {9, "114671;464B"}, /* 'Y' */
    [58] = {8, "11611B6B"}, /* 'Z' */
    [59] = {5, "41111B4B"}, /* '[' */
    [60] = {7, "116B"}, /* '\\' */
    [61] = {5, "11414B1B"}, /* ']' */
    [62] = {7, "153255"}, /* '^' */
    [63] = {8, "0C7C"}, /* '_' */
    [64] = {4, "1133"}, /* '`' */
    [65] = {8, "2555666B;6828191A2B5B6A"}, /* 'a' */
    [66] = {8, "111B;162555666A5B2B1A"}, /* 'b' */
    [67] = {7, "665525161A2B5B6A"}, /* 'c' */
    [68] = {8, "616B;665525161A2B5B6A"}, /* 'd' */
    [69] = {8, "1868665525161A2B5B6A"}, /* 'e' */
    [70] = {6, "5131222B;1545"}, /* 'f' */
    [71] = {8, "665525161A2B5B6A;656D5E2E1D"}, /* 'g' */
    [72] = {8, "111B;162555666B"}, /* 'h' */
    [73] = {4, "2222;252B"}, /* 'i' */
    [74] = {5, "3232;353D2E1D"}, /* 'j' */
    [75] = {8, "111B;65186B"}, /* 'k' */
    [76] = {4, "212B"}, /* 'l' */
    [77] = {10, "151B;162545565B;566585969B"}, /* 'm' */
    [78] = {8, "151B;162555666B"}, /* 'n' */
    [79] = {8, "2555666A5B2B1A1625"}, /* 'o' */
    [80] = {8, "151E;162555666A5B2B1A"}, /* 'p' */
    [81] = {8, "656E;665525161A2B5B6A"}, /* 'q' */
    [82] = {6, "151B;173555"}, /* 'r' */
    [83] = {7, "66552516172858696A5B2B1A"}, /* 's' */
    [84] = {6, "222A3B5B;1545"}, /* 't' */
    [85] = {8, "151A2B5B6A;656B"}, /* 'u' */
    [86] = {8, "154B75"}, /* 'v' */
    [87] = {10, "153B577B95"}, /* 'w' */
    [88] = {8, "156B;651B"}, /* 'x' */
    [89] = {8, "154B;753E2E"}, /* 'y' */
    [90] = {7, "15651B6B"}, /* 'z' */
    [91] = {6, "41323526373A4B"}, /* '{' */
    [92] = {4, "212C"}, /* '|' */
    [93] = {6, "11222536272A1B"}, /* '}' */
    [94] = {8, "16254766"}, /* '~' */
};

static int hex_val(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return 0;
}

static float dist_point_segment(float px, float py, float ax, float ay, float bx, float by) {
    float dx = bx - ax;
    float dy = by - ay;
    float len2 = dx * dx + dy * dy;
    float t = 0.0f;
    if (len2 > 1e-6f) {
        t = ((px - ax) * dx + (py - ay) * dy) / len2;
        if (t < 0.0f) {
            t = 0.0f;
        } else if (t > 1.0f) {
            t = 1.0f;
        }
    }
    float cx = ax + t * dx - px;
    float cy = ay + t * dy - py;
    return sqrtf(cx * cx + cy * cy);
}

static float glyph_distance(const char *strokes, float gx, float gy) {
    float best = 1e6f;
    const char *p = strokes;
    while (*p != '\0') {
        if (*p == ';') {
            p += 1;
            continue;
        }
        float ax = (float)hex_val(p[0]);
        float ay = (float)hex_val(p[1]);
        p += 2;
        if (*p == '\0' || *p == ';') {
            float d = dist_point_segment(gx, gy, ax, ay, ax, ay);
            if (d < best) {
                best = d;
            }
            continue;
        }
        while (*p != '\0' && *p != ';') {
            float bx = (float)hex_val(p[0]);
            float by = (float)hex_val(p[1]);
            p += 2;
            float d = dist_point_segment(gx, gy, ax, ay, bx, by);
            if (d < best) {
                best = d;
            }
            ax = bx;
            ay = by;
        }
    }
    return best;
}

static uint8_t glyph_advance_units(int idx, bool mono) {
    if (mono) {
        return 9;
    }
    return GLYPHS[idx].advance;
}

static float glyph_stroke_radius(float scale, bool bold) {
    float r = scale * (bold ? 0.80f : 0.54f);
    return r < 0.55f ? 0.55f : r;
}

static void rasterise_glyph_to_cell(const char *strokes, float scale, bool bold, uint8_t *dst, uint32_t cell_w,
                                    uint32_t cell_h, int32_t origin_x, int32_t origin_y) {
    if (strokes[0] == '\0') {
        return;
    }
    float r = glyph_stroke_radius(scale, bold);
    float inv_scale = 1.0f / scale;
    for (uint32_t py = 0; py < cell_h; ++py) {
        float gy = ((float)((int32_t)py - origin_y) + 0.5f) * inv_scale;
        for (uint32_t px = 0; px < cell_w; ++px) {
            float gx = ((float)((int32_t)px - origin_x) + 0.5f) * inv_scale;
            float d_px = glyph_distance(strokes, gx, gy) * scale;
            float cov = r + 0.5f - d_px;
            if (cov > 0.0f) {
                if (cov > 1.0f) {
                    cov = 1.0f;
                }
                dst[(size_t)py * cell_w + px] = (uint8_t)(cov * 255.0f + 0.5f);
            }
        }
    }
}

bool sc_font_init(sc_font *font, float size, bool bold, bool mono) {
    if (font == NULL || size < 6.0f) {
        return false;
    }
    *font = (sc_font){0};
    float scale = size / 12.0f;
    int32_t pad = (int32_t)ceilf(glyph_stroke_radius(scale, bold)) + 2;
    uint32_t cell_w = (uint32_t)ceilf(10.0f * scale) + (uint32_t)(2 * pad);
    uint32_t cell_h = (uint32_t)ceilf(15.0f * scale) + (uint32_t)(2 * pad);
    uint8_t *atlas = calloc((size_t)95 * cell_w * cell_h, 1);
    if (atlas == NULL) {
        return false;
    }
    font->size = size;
    font->bold = bold;
    font->mono = mono;
    font->cell_w = cell_w;
    font->cell_h = cell_h;
    font->origin_x = pad;
    font->origin_y = pad;
    font->atlas = atlas;

    for (int i = 0; i < 95; ++i) {
        float adv = (float)glyph_advance_units(i, mono) * scale;
        uint32_t adv_i = (uint32_t)(adv + 0.5f);
        font->advances[i] = adv_i > 255U ? 255U : (uint8_t)(adv_i == 0U ? 1U : adv_i);
        rasterise_glyph_to_cell(GLYPHS[i].strokes, scale, bold, atlas + (size_t)i * cell_w * cell_h, cell_w, cell_h,
                                pad, pad);
    }
    return true;
}

void sc_font_deinit(sc_font *font) {
    if (font == NULL) {
        return;
    }
    free(font->atlas);
    *font = (sc_font){0};
}

uint32_t sc_font_measure(const sc_font *font, const char *text) {
    if (font == NULL || text == NULL) {
        return 0;
    }
    uint32_t w = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0'; ++p) {
        int idx = (*p >= 32 && *p <= 126) ? (int)(*p - 32) : 0;
        w += font->advances[idx];
    }
    return w;
}

float sc_glyph_measure_f(float size, bool mono, const char *text) {
    if (text == NULL) {
        return 0.0f;
    }
    float scale = size / 12.0f;
    float w = 0.0f;
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0'; ++p) {
        int idx = (*p >= 32 && *p <= 126) ? (int)(*p - 32) : 0;
        w += (float)glyph_advance_units(idx, mono) * scale;
    }
    return w;
}

static inline void blend_pixel(uint8_t *dst, sc_rgba c, uint32_t cov) {
    uint32_t a = (cov * c.a + 127U) / 255U;
    if (a == 0U) {
        return;
    }
    if (a == 255U) {
        dst[0] = c.r;
        dst[1] = c.g;
        dst[2] = c.b;
        dst[3] = 255U;
        return;
    }
    uint32_t inv = 255U - a;
    dst[0] = (uint8_t)((dst[0] * inv + c.r * a + 127U) / 255U);
    dst[1] = (uint8_t)((dst[1] * inv + c.g * a + 127U) / 255U);
    dst[2] = (uint8_t)((dst[2] * inv + c.b * a + 127U) / 255U);
    dst[3] = 255U;
}

void sc_font_draw(const sc_font *font, uint8_t *rgba, uint32_t buf_w, uint32_t buf_h, size_t stride, int32_t x,
                  int32_t y, const char *text, sc_rgba colour) {
    if (font == NULL || rgba == NULL || text == NULL) {
        return;
    }
    int32_t pen_x = x;
    int32_t top_y = y - font->origin_y;
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0'; ++p) {
        int idx = (*p >= 32 && *p <= 126) ? (int)(*p - 32) : 0;
        int32_t left_x = pen_x - font->origin_x;
        pen_x += (int32_t)font->advances[idx];
        if (idx == 0) {
            continue;
        }
        int32_t x0 = left_x < 0 ? 0 : left_x;
        int32_t y0 = top_y < 0 ? 0 : top_y;
        int32_t x1 = left_x + (int32_t)font->cell_w;
        int32_t y1 = top_y + (int32_t)font->cell_h;
        if (x1 > (int32_t)buf_w) {
            x1 = (int32_t)buf_w;
        }
        if (y1 > (int32_t)buf_h) {
            y1 = (int32_t)buf_h;
        }
        if (x0 >= x1 || y0 >= y1) {
            continue;
        }
        const uint8_t *glyph = font->atlas + (size_t)idx * font->cell_w * font->cell_h;
        for (int32_t dy = y0; dy < y1; ++dy) {
            const uint8_t *src_row = glyph + (size_t)(dy - top_y) * font->cell_w;
            uint8_t *dst_row = rgba + (size_t)dy * stride;
            for (int32_t dx = x0; dx < x1; ++dx) {
                uint8_t cov = src_row[dx - left_x];
                if (cov != 0U) {
                    blend_pixel(dst_row + (size_t)dx * 4U, colour, cov);
                }
            }
        }
    }
}

void sc_draw_text_subpixel(float size, bool bold, bool mono, uint8_t *rgba, uint32_t buf_w, uint32_t buf_h,
                           size_t stride, float fx, float fy, const char *text, sc_rgba colour) {
    if (rgba == NULL || text == NULL || size < 6.0f) {
        return;
    }
    float scale = size / 12.0f;
    float inv_scale = 1.0f / scale;
    float r = glyph_stroke_radius(scale, bold);
    float pad = r + 1.5f;
    float pen_x = fx;

    for (const unsigned char *p = (const unsigned char *)text; *p != '\0'; ++p) {
        int idx = (*p >= 32 && *p <= 126) ? (int)(*p - 32) : 0;
        float adv = (float)glyph_advance_units(idx, mono) * scale;
        const char *strokes = GLYPHS[idx].strokes;
        if (strokes[0] != '\0') {
            int32_t x0 = (int32_t)floorf(pen_x - pad);
            int32_t y0 = (int32_t)floorf(fy - pad);
            int32_t x1 = (int32_t)ceilf(pen_x + 10.0f * scale + pad);
            int32_t y1 = (int32_t)ceilf(fy + 15.0f * scale + pad);
            if (x0 < 0) {
                x0 = 0;
            }
            if (y0 < 0) {
                y0 = 0;
            }
            if (x1 > (int32_t)buf_w) {
                x1 = (int32_t)buf_w;
            }
            if (y1 > (int32_t)buf_h) {
                y1 = (int32_t)buf_h;
            }
            for (int32_t py = y0; py < y1; ++py) {
                float gy = ((float)py + 0.5f - fy) * inv_scale;
                uint8_t *dst_row = rgba + (size_t)py * stride;
                for (int32_t px = x0; px < x1; ++px) {
                    float gx = ((float)px + 0.5f - pen_x) * inv_scale;
                    float d_px = glyph_distance(strokes, gx, gy) * scale;
                    float cov = r + 0.5f - d_px;
                    if (cov > 0.0f) {
                        if (cov > 1.0f) {
                            cov = 1.0f;
                        }
                        blend_pixel(dst_row + (size_t)px * 4U, colour, (uint32_t)(cov * 255.0f + 0.5f));
                    }
                }
            }
        }
        pen_x += adv;
    }
}
