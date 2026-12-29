#ifndef ROT_SHELF_SKIN_H
#define ROT_SHELF_SKIN_H

#include "shelf_ground.h"
#include "shelf_images.h"

enum { ROT_LOOKS = 8 };

typedef struct rot_canvas {
    float scale; /* Output pixels for each layout unit. */
    bool snap; /* Whole pixels, where units are not, so neighbours meet without a seam. */
    uint32_t colour;
    umber *core;
    ush_layer_cpu_target *target;
    umber_cpu *cpu;
    umber_command commands[640];
    uint32_t count;
    int32_t clip[8]; /* The drag tip, then the rows of the settings card. */
    const rot_shelf_layout *l;
    const rot_shelf_model *m;
    rot_shelf_images *images;
    rot_shelf_action hover;
    char number[32], title[48], hint[80], looks[ROT_LOOKS][20];
    float surface; /* pixels per surface unit, which glass is measured in */
    bool has_glass; /* the compositor draws glass; otherwise a look paints its own */
    ush_glass_material glass[2];
    ush_glass_shape panes[24];
    uint32_t pane_count;
    umber_material material;
    umber_material_placement lens;
    const rot_shelf_ground *ground;
} rot_canvas;

/* Colours are 0xRRGGBB. A look without a text size gets a plain dark card. GLASS is one more than the material of a
 * card of compositor glass, which has PAPER only where there is no glass. Such a look draws its own Settings button. */
typedef struct rot_card_style {
    uint32_t paper, ink, quiet, field, edge, chosen, warning;
    int line, radius, blur, drop, text, weight, glass;
} rot_card_style;

typedef struct rot_skin {
    const char *name;
    bool dyed; /* Uses shelf.colour, also for the chosen settings on its card. */
    rot_card_style card;
    void (*sample)(rot_canvas *, rot_shelf_box); /* NULL for a sample in the colours of the card. */
    umber_face faces[2];
    int button_height;
    int fonts, margin, closed, open, start, gap, center, card_width, tail, bar, inset, bar_height;
    int widths[5]; /* of the actions in their order; 0 takes the common width */
    bool samples; /* the look depends on the brightness beneath its controls */
    void (*layout)(rot_shelf_layout *, const rot_shelf_model *);
    void (*draw)(rot_canvas *);
    void (*button)(rot_canvas *, rot_shelf_box);
    void (*caption)(rot_canvas *, float);
} rot_skin;

extern const rot_skin rot_spines, rot_pills, rot_bits, rot_roll, rot_liquid, rot_water;
const rot_skin *rot_skin_find(const char *name);
/* NULL past the last look. */
const rot_skin *rot_skin_at(size_t index);
rot_shelf_box rot_place(const rot_shelf_layout *l, int x, int y, int w, int h);
rot_shelf_box rot_area(int x, int y, int w, int h);
rot_shelf_box rot_expand(rot_shelf_box b, int d);
umber_command *rot_put(rot_canvas *c, rot_shelf_box b, uint16_t kind, uint32_t colour, float radius);
void rot_label(rot_canvas *c, rot_shelf_box b, const char *text, int px, int weight, uint32_t family, uint32_t colour);
/* LABEL with its icon, both centred. The icon goes when the box is too narrow. */
void rot_worded(rot_canvas *c, rot_shelf_box b, rot_shelf_action icon, const char *text, int px, uint32_t ink);
/* Opens the surface for compositor glass of MATERIAL. Boxes become surface units only here. */
void rot_pane(rot_canvas *c, rot_shelf_box b, float radius, uint32_t material);
void rot_rim(rot_canvas *c, rot_shelf_box b, float radius, uint32_t lit, uint32_t far, float width);
void rot_shadow(rot_canvas *c, rot_shelf_box b, float radius, int dy, int blur, uint32_t colour);
umber_command *rot_gradient(rot_canvas *c, rot_shelf_box b, float radius, uint32_t from, uint32_t to);
void rot_draw_picture(rot_canvas *c, size_t i, rot_shelf_box b, int radius, bool mono);
typedef struct rot_card {
    float radius, degrees;
    float bend; /* as wide a rim as this bends the picture; 0 gives it a pale edge instead */
    uint32_t ring; /* drawn around the card; 0 for none */
    enum { ROT_CARD_ROW, ROT_CARD_PILE, ROT_CARD_POINTED } place;
} rot_card;
/* The few degrees that a picture leans in a row, always the same for one picture. */
float rot_lean(const rot_item *item);
/* A picture with round corners, which may lean. Its pixels are prepared once and then only copied,
 * because turning or bending it in every frame costs too much. */
void rot_draw_card(rot_canvas *c, size_t i, rot_shelf_box b, rot_card card);
bool rot_shelf_dither(rot_canvas *c, size_t i, rot_shelf_box b, umber_command *img);
void rot_icon(rot_canvas *c, rot_shelf_action action, int x, int y, uint32_t ink);
void rot_arrow(rot_canvas *c, uint32_t colour);
/* The mark of the Settings button in B. */
void rot_sliders(rot_canvas *c, rot_shelf_box b, uint32_t ink, bool round);

#endif
