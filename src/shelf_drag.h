#ifndef ROT_SHELF_DRAG_H
#define ROT_SHELF_DRAG_H

#include "shelf_images.h"

bool rot_shelf_drag(ush_layer *layer, uint32_t scale, const rot_shelf_images *images, const rot_config *cfg,
                    const rot_item *items, size_t count, ush_layer_drag_fn callback, void *user);

#endif
