#ifndef SCENES_CONTENT_H
#define SCENES_CONTENT_H

#include "glyphs.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Procedural document generator for scene testing.
 * Everything is derived deterministically from a seed with zero external files.
 */

typedef struct sc_rng {
    uint64_t state;
} sc_rng;

uint64_t sc_rng_next(sc_rng *rng);
uint32_t sc_rng_u32(sc_rng *rng, uint32_t bound);
float sc_rng_f32(sc_rng *rng);

typedef enum sc_doc_kind {
    SC_DOC_ARTICLE = 0,
    SC_DOC_ARTICLE_UNIFORM,
    SC_DOC_TERMINAL,
    SC_DOC_TABLE,
    SC_DOC_MAP,
    SC_DOC_BLANK_STRETCH,
    SC_DOC_CHAT,
    SC_DOC_CODE,
    SC_DOC_MILLION,
    SC_DOC_AMBIG_CHAT,
    SC_DOC_IDENTICAL_TABLE,
    SC_DOC_CALENDAR_GRID,
} sc_doc_kind;

typedef struct sc_doc_config {
    sc_doc_kind kind;
    uint64_t seed;
    uint32_t width;
    uint32_t height;
    float font_scale; /* 0 selects 1.0 */
    uint32_t blank_y0; /* for SC_DOC_BLANK_STRETCH */
    uint32_t blank_y1;
} sc_doc_config;

typedef struct sc_block_info {
    uint32_t y0;
    uint32_t y1;
    uint32_t x0;
    uint32_t x1;
    bool is_picture;
    uint32_t picture_index;
} sc_block_info;

typedef struct sc_render_opts {
    const uint8_t *block_alpha; /* NULL or block_count entries (0..255) */
    size_t block_alpha_count;
    const bool *picture_pending; /* NULL or picture_count entries (true = grey placeholder) */
    size_t picture_pending_count;
    int32_t anim_picture_idx; /* -1 for none */
    uint32_t anim_frame;
} sc_render_opts;

typedef struct sc_doc sc_doc;

bool sc_doc_open(const sc_doc_config *cfg, sc_doc **out);
void sc_doc_close(sc_doc *doc);

uint32_t sc_doc_width(const sc_doc *doc);
uint32_t sc_doc_height(const sc_doc *doc);
sc_rgba sc_doc_background(const sc_doc *doc);

size_t sc_doc_block_count(const sc_doc *doc);
sc_block_info sc_doc_block(const sc_doc *doc, size_t index);
size_t sc_doc_picture_count(const sc_doc *doc);

/* Renders [x, x+w) x [y, y+h) into caller-owned RGBA buffer. */
void sc_doc_render_rect(const sc_doc *doc, int32_t x, int32_t y, uint32_t w, uint32_t h, uint8_t *rgba, size_t stride,
                        const sc_render_opts *opts);

/* Renders at sub-pixel origin (fx, fy), re-rasterising glyphs analytically. */
void sc_doc_render_fractional(const sc_doc *doc, double fx, double fy, uint32_t w, uint32_t h, uint8_t *rgba,
                              size_t stride);

/* Drawing primitives shared across content modules and scene effects. */
void sc_fill_rect(uint8_t *rgba, uint32_t bw, uint32_t bh, size_t stride, int32_t x, int32_t y, int32_t w, int32_t h,
                  sc_rgba c);
void sc_fill_rrect(uint8_t *rgba, uint32_t bw, uint32_t bh, size_t stride, int32_t x, int32_t y, int32_t w, int32_t h,
                   int32_t radius, sc_rgba c);
void sc_stroke_rrect(uint8_t *rgba, uint32_t bw, uint32_t bh, size_t stride, int32_t x, int32_t y, int32_t w, int32_t h,
                     int32_t radius, sc_rgba c);
void sc_fill_circle(uint8_t *rgba, uint32_t bw, uint32_t bh, size_t stride, float cx, float cy, float r, sc_rgba c);
void sc_draw_thick_line(uint8_t *rgba, uint32_t bw, uint32_t bh, size_t stride, float x0, float y0, float x1, float y1,
                        float width, sc_rgba c);

/* Renders a full map into a newly allocated RGBA buffer (w * h * 4 bytes). */
uint8_t *sc_map_generate(uint64_t seed, uint32_t w, uint32_t h, const sc_font *label_font);

/* Renders an identical-row table or 2D equal-cell calendar grid rect on the fly. */
void sc_draw_identical_table_rect(const sc_font *body, uint32_t doc_h, int32_t ox, int32_t oy, uint32_t w, uint32_t h,
                                  uint8_t *rgba, size_t stride);
void sc_draw_calendar_grid_rect(const sc_font *body, const sc_font *small, uint32_t doc_w, uint32_t doc_h, int32_t ox,
                                int32_t oy, uint32_t w, uint32_t h, uint8_t *rgba, size_t stride);

#endif
