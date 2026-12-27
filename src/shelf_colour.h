#ifndef ROT_SHELF_COLOUR_H
#define ROT_SHELF_COLOUR_H

#include "rotulus/rotulus.h"

enum { ROT_SLATE = 0x536579, ROT_COAL = 0x14161a };

/* Opaque, in the byte order umber draws with. */
static inline uint32_t rot_paint(uint32_t rgb) {
    return 0xff000000U | rgb >> 16 | (rgb & 0xff00) | (rgb & 255) << 16;
}

typedef struct rot_oklch {
    float lightness, chroma, radians;
} rot_oklch;

rot_oklch rot_to_oklch(uint32_t rgb);
uint32_t rot_from_oklch(rot_oklch colour);
uint32_t rot_thumbnail_colour(rot_image image);
uint32_t rot_derived(uint32_t rgb, size_t position);
uint32_t rot_distinct(uint32_t rgb, uint32_t newer);
uint32_t rot_stripe_ink(uint32_t rgb);
uint32_t rot_stripe_shade(uint32_t rgb, size_t position);

#endif
