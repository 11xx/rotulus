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

rot_status rot_plane_alloc(uint32_t width, uint32_t height, rot_plane *out);
void rot_plane_free(rot_plane *plane);
/* dst must already have the size of the frame. */
void rot_plane_from_frame(const rot_frame *frame, rot_plane *dst);
bool rot_plane_equal(const rot_plane *a, const rot_plane *b);

/* What a comparison of two placed planes found, counted in 16 by 16 pixel blocks of the first plane. */
typedef struct rot_agreement {
    uint32_t textured; /* blocks usable in both, with detail in at least one */
    uint32_t equal; /* of those, blocks where at least 15 in 16 usable pixels are identical */
    uint32_t alike; /* of those, blocks whose own correlation is at least 0.6 */
    uint64_t overlap; /* pixels usable in both */
} rot_agreement;

/* Pixel (x, y) of b lies at (x + dx, y + dy) of a. Masks may be NULL. */
rot_agreement rot_plane_compare(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b, const uint8_t *b_mask,
                                int32_t dx, int32_t dy);

#endif
