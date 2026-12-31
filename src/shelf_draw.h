#ifndef ROT_SHELF_DRAW_H
#define ROT_SHELF_DRAW_H

#include "shelf_ground.h"
#include "shelf_images.h"
#include "shelf_layer.h"

bool rot_shelf_draw(rot_shelf_view *view, const rot_shelf_layout *layout, const rot_shelf_model *model,
                    rot_shelf_images *images, rot_shelf_action hover, const rot_shelf_ground *ground);
/* Does the work on a folded pile that only the first frame of a view needs, and leaves the view empty. */
void rot_shelf_warm(rot_shelf_view *view, const rot_shelf_model *model, rot_shelf_images *images,
                    const rot_shelf_ground *ground);
/* Milliseconds to wait at most before another frame, because the compositor has not used the last one yet. A screen
 * that is off never answers. */
int rot_shelf_wait(const rot_shelf_view *view);
/* True once when the compositor has used the last frame, which is the time to draw the next one of a movement. */
bool rot_shelf_used(rot_shelf_view *view);
/* True when the frame on screen is missing, or was drawn for another size or without the glass there is now. */
bool rot_shelf_stale(const rot_shelf_view *view);
bool rot_shelf_obstructs(const rot_shelf_view *pile, const rot_shelf_layout *layout, const rot_shelf_view *button);
/* True when something on its way to its place would pass over a capture. */
bool rot_shelf_passes(const rot_shelf_bus *bus, const rot_shelf_view *view, const rot_shelf_layout *layout);
bool rot_shelf_overlap(const rot_shelf_bus *bus, const rot_shelf_view *view, const rot_shelf_layout *layout);

#endif
