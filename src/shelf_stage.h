#ifndef ROT_SHELF_STAGE_H
#define ROT_SHELF_STAGE_H

#include "shelf_draw.h"

enum { ROT_STAGES = 8 };

/* Empty surfaces on the outputs that a carried pile is not on, with everything prepared to show it there at once. They
 * exist from the press of the button that can carry it until that button is up. */
typedef struct rot_shelf_stage {
    rot_shelf_view view;
    rot_shelf_known known; /* the pictures that its renderer holds */
    bool ready;
} rot_shelf_stage;

typedef struct rot_shelf_stages {
    rot_shelf_stage all[ROT_STAGES];
    size_t count;
    const ush_layer_surface *grabbed; /* The compositor sends a drag to the surface where it began, wherever it goes. */
    bool due; /* there is a step to take */
} rot_shelf_stages;

/* Asks for a surface on every output but that of PILE. Does not wait for them. */
void rot_shelf_stages_open(rot_shelf_stages *stages, rot_shelf_layer *layer, const rot_shelf_view *pile);
/* Prepares a bit more, which takes a few milliseconds. */
void rot_shelf_stages_step(rot_shelf_stages *stages, rot_shelf_layer *layer, const rot_shelf_model *model,
                           rot_shelf_images *images, const rot_shelf_ground *ground);
/* PILE becomes the view on OUTPUT, and its surface so far stays as an empty one. */
bool rot_shelf_stages_enter(rot_shelf_stages *stages, rot_shelf_layer *layer, rot_shelf_view *pile,
                            rot_shelf_images *images, const ush_layer_output_info *output);
/* The surface where the drag began, or NULL while the pile is on it. */
const rot_shelf_view *rot_shelf_stages_held(const rot_shelf_stages *stages);
void rot_shelf_stages_close(rot_shelf_stages *stages);

#endif
