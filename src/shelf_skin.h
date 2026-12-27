#ifndef ROT_SHELF_SKIN_H
#define ROT_SHELF_SKIN_H

#include "shelf_images.h"

typedef struct rot_canvas {
    float scale;
    uint32_t colour;
    umber *core;
    ush_layer_cpu_target *target;
    umber_command commands[384];
    uint32_t count;
    int32_t clip[4];
    const rot_shelf_layout *l;
    const rot_shelf_model *m;
    rot_shelf_images *images;
    rot_shelf_action hover;
    char number[32], title[48], hint[80];
} rot_canvas;

typedef struct rot_skin {
    const char *name;
    umber_face faces[2];
    int button_height;
    int fonts, margin, closed, start, gap, center, card_width, tail, bar, inset, bar_height;
    void (*layout)(rot_shelf_layout *, const rot_shelf_model *);
    void (*draw)(rot_canvas *);
    void (*button)(rot_canvas *, rot_shelf_box);
    void (*caption)(rot_canvas *, float);
} rot_skin;

extern const rot_skin rot_spines, rot_bits, rot_roll;
const rot_skin *rot_skin_find(const char *name);
rot_shelf_box rot_place(const rot_shelf_layout *l, int x, int y, int w, int h);
rot_shelf_box rot_area(int x, int y, int w, int h);
rot_shelf_box rot_expand(rot_shelf_box b, int d);
umber_command *rot_put(rot_canvas *c, rot_shelf_box b, uint16_t kind, uint32_t colour, float radius);
void rot_label(rot_canvas *c, rot_shelf_box b, const char *text, int px, int weight, uint32_t family, uint32_t colour);
void rot_draw_picture(rot_canvas *c, size_t i, rot_shelf_box b, int radius, bool mono);
bool rot_shelf_dither(rot_canvas *c, uint32_t ref, rot_shelf_box b, umber_command *img);
void rot_arrow(rot_canvas *c, uint32_t colour);

#endif
