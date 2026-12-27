#ifndef ROT_SHELF_PICKER_H
#define ROT_SHELF_PICKER_H

#include "shelf_layout.h"

struct rot_canvas;

/* Each from 0 to 1. The hue survives while the colour is grey. */
typedef struct rot_hsv {
    float hue, saturation, value;
} rot_hsv;

rot_hsv rot_to_hsv(uint32_t rgb, rot_hsv before);
uint32_t rot_from_hsv(rot_hsv colour);
/* A pointer outside the control picks its nearest edge. */
void rot_pick_field(rot_hsv *colour, rot_shelf_box box, float x, float y);
void rot_pick_hue(rot_hsv *colour, rot_shelf_box box, float x);
void rot_draw_field(struct rot_canvas *c, rot_shelf_box box, rot_hsv colour);
void rot_draw_hue(struct rot_canvas *c, rot_shelf_box box, rot_hsv colour);
void rot_draw_derived(struct rot_canvas *c, rot_shelf_box box, uint32_t rgb);

#endif
