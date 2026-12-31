#ifndef ROT_SHELF_LAYER_H
#define ROT_SHELF_LAYER_H

#include "layer_clear.h"
#include "shelf_socket.h"

typedef struct rot_shelf_layer {
    const struct rot_skin *skin;
    ush_layer *host;
    struct wp_presentation *presentation;
    uint32_t opened; /* views so far */
} rot_shelf_layer;

typedef struct rot_shelf_view {
    const struct rot_skin *skin;
    rot_layer_target target;
    ush_layer_output_info output;
    int left, top;
    uint32_t order; /* A view lies over those with a lower one. */
    ush_layer *host;
    bool drawn, confirmed, has_glass;
    int64_t shown;
    bool followed; /* another frame may come as soon as this one is on screen */
} rot_shelf_view;

bool rot_shelf_layer_open(rot_shelf_layer *layer);
void rot_shelf_layer_close(rot_shelf_layer *layer);
/* The first part of opening, which does not wait for the compositor. Once it has answered, dress the view. */
bool rot_shelf_view_begin(rot_shelf_layer *layer, rot_shelf_view *view, const ush_layer_output_info *output,
                          ush_layer_rect bounds, const char *name);
bool rot_shelf_view_open(rot_shelf_layer *layer, rot_shelf_view *view, const ush_layer_output_info *output,
                         ush_layer_rect bounds, const char *name);
/* Give an open view the fonts of the layer's look. Its images have to be uploaded again. */
/* The output where the compositor puts a surface that names none, which is the one in use. */
bool rot_shelf_layer_focus(rot_shelf_layer *layer, char *name, size_t cap);
bool rot_shelf_view_dress(rot_shelf_layer *layer, rot_shelf_view *view);
void rot_shelf_view_close(rot_shelf_view *view);
/* Commit transparent buffers before acknowledging a capture. Hidden views stay mapped. */
bool rot_shelf_clear(rot_shelf_layer *layer, rot_shelf_view **views, size_t count, const rot_shelf_bus *bus);

#endif
