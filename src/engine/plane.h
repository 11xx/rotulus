#ifndef ROT_ENGINE_PLANE_H
#define ROT_ENGINE_PLANE_H

#include "rotulus/rotulus.h"

/*
 * One byte of brightness a pixel: (77 R + 150 G + 29 B) >> 8. Rows are tightly packed (stride == width).
 * A mask holds one byte a pixel in the same layout; nonzero means "do not use this pixel".
 */
typedef struct rot_plane {
    uint32_t width;
    uint32_t height;
    uint8_t *luma;
} rot_plane;

/* Brightness of one little-endian RGBX pixel, or BGRX when bgr is set. */
static inline uint32_t rot_pixel_luma(uint32_t pixel, bool bgr) {
    uint32_t outer = (pixel & 0x00FF00FFU) * (bgr ? (29U << 16) + 77U : (77U << 16) + 29U);
    return ((outer >> 16) + ((pixel >> 8) & 0xFFU) * 150U) >> 8;
}

/* Swaps the first and third colour byte of a pixel and clears the fourth byte. */
static inline uint32_t rot_pixel_swap(uint32_t pixel) {
    return ((pixel >> 16) & 0xFFU) | (pixel & 0xFF00U) | ((pixel & 0xFFU) << 16);
}

rot_status rot_plane_alloc(uint32_t width, uint32_t height, rot_plane *out);
void rot_plane_free(rot_plane *plane);
/* dst must already have the size of the frame. */
void rot_plane_from_frame(const rot_frame *frame, rot_plane *dst);
/* Converts frame to luma in dst and computes the exact 128-bit RGB frame hash in one pass. */
rot_status rot_plane_from_frame_hashed(const rot_frame *frame, rot_plane *dst, uint64_t *out_hash_a,
                                       uint64_t *out_hash_b);
bool rot_plane_equal(const rot_plane *a, const rot_plane *b);

/* What a comparison of two placed planes found, counted in 16 by 16 pixel blocks of the first plane. */
typedef struct rot_agreement {
    uint32_t textured; /* blocks usable in both, with detail in at least one */
    uint32_t equal; /* of those, blocks where at least 15 in 16 usable pixels are identical */
    uint32_t alike; /* of those, blocks whose own correlation is at least 0.6 */
    uint64_t overlap; /* pixels usable in both */
} rot_agreement;

/* Steps 16-pixel aligned blocks covering [lo, hi) without 32-bit wrap near UINT32_MAX. */
static inline bool rot_plane_step_block(uint32_t *cursor, uint32_t lo, uint32_t hi, uint32_t *out_start,
                                        uint32_t *out_end) {
    if (lo >= hi || *cursor >= hi) {
        return false;
    }
    uint32_t b = *cursor;
    *out_start = b < lo ? lo : b;
    uint32_t rem = hi - b;
    if (rem <= 16U) {
        *out_end = hi;
        *cursor = hi;
    } else {
        *out_end = b + 16U;
        *cursor = b + 16U;
    }
    return true;
}

/* Pixel (x, y) of b lies at (x + dx, y + dy) of a. Masks may be NULL. */
rot_agreement rot_plane_compare(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b, const uint8_t *b_mask,
                                int32_t dx, int32_t dy);

/* The same without counting alike, and all zero as soon as equal / textured is certain to end below min_ratio. */
rot_agreement rot_plane_compare_above(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                                      const uint8_t *b_mask, int32_t dx, int32_t dy, double min_ratio);

#endif
