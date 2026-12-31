#ifndef ROTULUS_SCREEN_STREAM_FMT_H
#define ROTULUS_SCREEN_STREAM_FMT_H

#include "rotulus/rotulus.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum rot_color_tf {
    ROT_COLOR_TF_SRGB = 0,
    ROT_COLOR_TF_LINEAR,
    ROT_COLOR_TF_PQ,
    ROT_COLOR_TF_HLG,
} rot_color_tf;

enum {
    ROT_COLOR_TF_COUNT = ROT_COLOR_TF_HLG + 1,
};

typedef enum rot_color_primaries {
    ROT_COLOR_PRIM_BT709 = 0,
    ROT_COLOR_PRIM_BT2020,
} rot_color_primaries;

enum {
    ROT_COLOR_PRIM_COUNT = ROT_COLOR_PRIM_BT2020 + 1,
};

typedef struct rot_color_desc {
    rot_color_tf tf;
    rot_color_primaries primaries;
} rot_color_desc;

typedef struct rot_damage_rect {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} rot_damage_rect;

typedef struct rot_slot_geom {
    int32_t local_x;
    int32_t local_y;
    int32_t local_w;
    int32_t local_h;
    int32_t src_x0;
    int32_t src_y0;
    int32_t dst_x0;
    int32_t dst_y0;
    uint32_t slice_w;
    uint32_t slice_h;
    uint32_t src_w; /* Differs from slice_w where the output has another scale than the grid. */
    uint32_t src_h;
} rot_slot_geom;

/* Pixels are counted from the corner of an output, which lies at a logical position. */
typedef struct rot_pixel_grid {
    int32_t x;
    int32_t y;
    double scale_x;
    double scale_y;
} rot_pixel_grid;

/* Part of an output in its own logical coordinates, and the same part in its upright pixels. */
typedef struct rot_grab {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
    uint32_t px;
    uint32_t py;
    uint32_t pw;
    uint32_t ph;
} rot_grab;

/* Logical sizes are whole, so outputs of one scale can differ by this much. */
#define ROT_SAME_SCALE 0.01

static inline bool rot_color_desc_is_sdr(rot_color_desc desc) {
    return desc.tf == ROT_COLOR_TF_SRGB && desc.primaries == ROT_COLOR_PRIM_BT709;
}

int rot_shm_format_rank(uint32_t wl_format);
int rot_shm_format_rank_for_color(uint32_t wl_format, rot_color_desc color);
bool rot_shm_format_is_direct(uint32_t wl_format);
bool rot_shm_format_is_bgr(uint32_t wl_format);
bool rot_shm_format_is_16bit(uint32_t wl_format);
uint32_t rot_shm_format_bpp(uint32_t wl_format);

float rot_fp16_to_float(uint16_t bits);
void rot_hdr_rgb_to_srgb8(float r, float g, float b, rot_color_desc color, uint8_t dst[4]);
void rot_shm_convert_row(const uint8_t *src, uint32_t count, uint32_t wl_format, rot_color_desc color, uint8_t *dst);
/* The same for pixels that lie step bytes apart, which may be negative. */
void rot_shm_convert_line(const uint8_t *src, ptrdiff_t step, uint32_t count, uint32_t wl_format, rot_color_desc color,
                          uint8_t *dst);

bool rot_transform_swaps_axes(int32_t transform);
void rot_transform_inverse_pixel(uint32_t ux, uint32_t uy, uint32_t bw, uint32_t bh, int32_t transform, uint32_t *sx,
                                 uint32_t *sy);
void rot_transform_damage_to_upright(rot_damage_rect d, uint32_t bw, uint32_t bh, int32_t transform, int64_t *ox0,
                                     int64_t *oy0, int64_t *ox1, int64_t *oy1);

bool rot_stream_region_pixels(rot_rect region, const rot_pixel_grid *grid, uint32_t *out_w, uint32_t *out_h);
/* All slots of a region share GRID, so that their slices meet. */
bool rot_stream_compute_slot_geom(rot_rect region, int32_t out_logical_x, int32_t out_logical_y, int32_t out_logical_w,
                                  int32_t out_logical_h, uint32_t out_upright_w, uint32_t out_upright_h,
                                  const rot_pixel_grid *grid, rot_slot_geom *out);
/* COUNT pixels of a row between two rows of WIDTH pixels, whose colours are stretched or shrunk to COUNT. BELOW is how
 * much of the second row counts, up to 256. */
void rot_stretch_row(const uint8_t *above, const uint8_t *under, uint32_t below, uint32_t width, uint32_t count,
                     uint8_t *dst);
/* Where the middle of pixel AT of COUNT falls among SIZE pixels, in 1/256 of a pixel. */
uint32_t rot_stretch_at(uint32_t at, uint32_t count, uint32_t size);
/* The least part around a slot whose edges are whole pixels. Compositors round other edges each in its own way. */
rot_grab rot_stream_grab(const rot_slot_geom *geom, int32_t out_logical_w, int32_t out_logical_h,
                         uint32_t out_upright_w, uint32_t out_upright_h);

#endif
