#ifndef ROTULUS_OVERLAY_GEOM_H
#define ROTULUS_OVERLAY_GEOM_H

#include "rotulus/rotulus.h"

#include <limits.h>

enum {
    ROT_OVERLAY_STRIP_COUNT = 4,
    ROT_OVERLAY_OUTWARD_GAP_PX = 1,
};

typedef struct rot_overlay_rect {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} rot_overlay_rect;

/* Colours are 0xRRGGBBAA in rotulus and 0xAABBGGRR in umber-shell strips. */
static inline uint32_t rot_overlay_strip_rgba(uint32_t rgba) {
    return (rgba >> 24U) | ((rgba >> 8U) & 0xFF00U) | ((rgba << 8U) & 0xFF0000U) | (rgba << 24U);
}

static inline bool rot_overlay_fits_i32(int64_t v) {
    return v >= (int64_t)INT32_MIN && v <= (int64_t)INT32_MAX;
}

static inline bool rot_overlay_fits_pos_i32(int64_t v) {
    return v > 0 && v <= (int64_t)INT32_MAX;
}

/* Computes 4 outside-the-region strips with a 1px gap; negative offsets stay intact for wl_subsurface clipping. */
static inline bool rot_overlay_compute_rects(rot_rect region, uint32_t bw,
                                             rot_overlay_rect out[ROT_OVERLAY_STRIP_COUNT]) {
    if (out == NULL || bw == 0U || bw > (uint32_t)INT32_MAX || region.width == 0U || region.height == 0U ||
        region.width > (uint32_t)INT32_MAX || region.height > (uint32_t)INT32_MAX) {
        return false;
    }
    int64_t pad = (int64_t)bw + (int64_t)ROT_OVERLAY_OUTWARD_GAP_PX;
    int64_t x0 = (int64_t)region.x - pad;
    int64_t y0 = (int64_t)region.y - pad;
    int64_t full_w = (int64_t)region.width + 2 * pad;
    int64_t bottom_y = (int64_t)region.y + (int64_t)region.height + (int64_t)ROT_OVERLAY_OUTWARD_GAP_PX;
    int64_t side_y = (int64_t)region.y - (int64_t)ROT_OVERLAY_OUTWARD_GAP_PX;
    int64_t side_h = (int64_t)region.height + 2 * (int64_t)ROT_OVERLAY_OUTWARD_GAP_PX;
    int64_t right_x = (int64_t)region.x + (int64_t)region.width + (int64_t)ROT_OVERLAY_OUTWARD_GAP_PX;

    if (!rot_overlay_fits_i32(x0) || !rot_overlay_fits_i32(y0) || !rot_overlay_fits_pos_i32(full_w) ||
        !rot_overlay_fits_i32(bottom_y) || !rot_overlay_fits_i32(side_y) || !rot_overlay_fits_pos_i32(side_h) ||
        !rot_overlay_fits_i32(right_x)) {
        return false;
    }

    out[0] = (rot_overlay_rect){.x = (int32_t)x0, .y = (int32_t)y0, .width = (int32_t)full_w, .height = (int32_t)bw};
    out[1] =
        (rot_overlay_rect){.x = (int32_t)x0, .y = (int32_t)bottom_y, .width = (int32_t)full_w, .height = (int32_t)bw};
    out[2] =
        (rot_overlay_rect){.x = (int32_t)x0, .y = (int32_t)side_y, .width = (int32_t)bw, .height = (int32_t)side_h};
    out[3] = (rot_overlay_rect){
        .x = (int32_t)right_x, .y = (int32_t)side_y, .width = (int32_t)bw, .height = (int32_t)side_h};
    return true;
}

/* Clips a global strip rect to an output box and returns output-local coordinates. */
static inline bool rot_overlay_clip_rect(rot_overlay_rect global_strip, int32_t out_x, int32_t out_y, uint32_t out_w,
                                         uint32_t out_h, rot_overlay_rect *out_local) {
    if (out_local == NULL || global_strip.width <= 0 || global_strip.height <= 0 || out_w == 0U || out_h == 0U) {
        return false;
    }
    int64_t sx0 = (int64_t)global_strip.x;
    int64_t sy0 = (int64_t)global_strip.y;
    int64_t sx1 = sx0 + (int64_t)global_strip.width;
    int64_t sy1 = sy0 + (int64_t)global_strip.height;
    int64_t ox0 = (int64_t)out_x;
    int64_t oy0 = (int64_t)out_y;
    int64_t ox1 = ox0 + (int64_t)out_w;
    int64_t oy1 = oy0 + (int64_t)out_h;

    int64_t ix0 = sx0 > ox0 ? sx0 : ox0;
    int64_t iy0 = sy0 > oy0 ? sy0 : oy0;
    int64_t ix1 = sx1 < ox1 ? sx1 : ox1;
    int64_t iy1 = sy1 < oy1 ? sy1 : oy1;
    if (ix1 <= ix0 || iy1 <= iy0) {
        return false;
    }
    int64_t lx = ix0 - ox0;
    int64_t ly = iy0 - oy0;
    int64_t lw = ix1 - ix0;
    int64_t lh = iy1 - iy0;
    if (!rot_overlay_fits_i32(lx) || !rot_overlay_fits_i32(ly) || !rot_overlay_fits_pos_i32(lw) ||
        !rot_overlay_fits_pos_i32(lh)) {
        return false;
    }
    *out_local = (rot_overlay_rect){
        .x = (int32_t)lx,
        .y = (int32_t)ly,
        .width = (int32_t)lw,
        .height = (int32_t)lh,
    };
    return true;
}

#endif
