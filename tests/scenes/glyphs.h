#ifndef SCENES_GLYPHS_H
#define SCENES_GLYPHS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Self-contained anti-aliased vector glyph renderer for ASCII 32..126.
 * No external font files and no global mutable state; callers own sc_font instances.
 */

typedef struct sc_rgba {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} sc_rgba;

typedef struct sc_font {
    float size;
    bool bold;
    bool mono;
    uint32_t cell_w;
    uint32_t cell_h;
    int32_t origin_x;
    int32_t origin_y;
    uint8_t advances[95];
    uint8_t *atlas; /* 95 * cell_w * cell_h alpha bytes */
} sc_font;

bool sc_font_init(sc_font *font, float size, bool bold, bool mono);
void sc_font_deinit(sc_font *font);

uint32_t sc_font_measure(const sc_font *font, const char *text);
float sc_glyph_measure_f(float size, bool mono, const char *text);

/* Draws UTF-8/ASCII text clipped to [0, buf_w) x [0, buf_h) at integer pixel position (x, y). */
void sc_font_draw(const sc_font *font, uint8_t *rgba, uint32_t buf_w, uint32_t buf_h, size_t stride, int32_t x,
                  int32_t y, const char *text, sc_rgba colour);

/* Draws text freshly rasterised at floating-point sub-pixel position (fx, fy). */
void sc_draw_text_subpixel(float size, bool bold, bool mono, uint8_t *rgba, uint32_t buf_w, uint32_t buf_h,
                           size_t stride, float fx, float fy, const char *text, sc_rgba colour);

#endif
