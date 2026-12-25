#ifndef ROT_ENGINE_MOTION_H
#define ROT_ENGINE_MOTION_H

#include "engine/plane.h"

/*
 * Approximate matching, for views that are never pixel-identical: compressed video, fractional movement.
 * The estimate is where b lies in a: pixel (px, py) of b corresponds to (px + x, py + y) of a.
 */
typedef struct rot_motion {
    double x;
    double y;
    double agreement; /* share of textured blocks that correlate at the estimate, 0..1 */
    double rival; /* the same for the best clearly different offset (4 px or more away) */
    uint32_t blocks; /* textured blocks behind the agreement */
} rot_motion;

typedef struct rot_motion_hint {
    double x;
    double y;
    double radius; /* pixels; a search this near is tried first */
} rot_motion_hint;

typedef struct rot_motion_work rot_motion_work;

/* Scratch memory for one view size, reused between calls. */
rot_status rot_motion_open(uint32_t width, uint32_t height, rot_motion_work **out);
void rot_motion_close(rot_motion_work *work);

/* Cache target plane b and optional b_mask across repeated estimates on this work buffer. */
void rot_motion_prepare_target(rot_motion_work *work, const rot_plane *b, const uint8_t *b_mask);
void rot_motion_clear_target(rot_motion_work *work);

/* a and b have the opened size. hint may be NULL. ROT_ERR_EMPTY when either view has too little detail. */
rot_status rot_motion_estimate(rot_motion_work *work, const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                               const uint8_t *b_mask, const rot_motion_hint *hint, rot_motion *out);

#endif
