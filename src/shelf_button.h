#ifndef ROT_SHELF_BUTTON_H
#define ROT_SHELF_BUTTON_H

#include "shelf_ground.h"
#include "shelf_layer.h"
#include "shelf_layout.h"
#include "store.h"

typedef struct rot_shelf_button {
    rot_shelf_view view;
    char id[ROT_ID_LEN + 1];
    int64_t expires, colour_due;
    uint32_t colour;
    rot_rect region;
    rot_shelf_ground ground;
    bool pressed;
} rot_shelf_button;

void rot_shelf_button_update(rot_shelf_button *button, const rot_item *item, bool snip);
bool rot_shelf_button_show(rot_shelf_button *button, rot_shelf_layer *layer, const ush_layer_output_info *output,
                           const rot_shelf_bus *bus);
extern const rot_shelf_layout rot_button_alone;
rot_shelf_box rot_button_box(const struct rot_skin *skin);
bool rot_shelf_button_draw(rot_shelf_view *view, uint32_t colour, const rot_shelf_ground *ground);

#endif
