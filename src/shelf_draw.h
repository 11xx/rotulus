#ifndef ROT_SHELF_DRAW_H
#define ROT_SHELF_DRAW_H

#include "shelf_ground.h"
#include "shelf_images.h"
#include "shelf_layer.h"

bool rot_shelf_draw(rot_shelf_view *view, const rot_shelf_layout *layout, const rot_shelf_model *model,
                    rot_shelf_images *images, rot_shelf_action hover, const rot_shelf_ground *ground);
/* True when the frame on screen is missing, or was drawn for another size or without the glass there is now. */
bool rot_shelf_stale(const rot_shelf_view *view);
bool rot_shelf_obstructs(const rot_shelf_view *pile, const rot_shelf_layout *layout, const rot_shelf_view *button);
bool rot_shelf_overlap(const rot_shelf_bus *bus, const rot_shelf_view *view, const rot_shelf_layout *layout);

#endif
