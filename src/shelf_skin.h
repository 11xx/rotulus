#ifndef ROT_SHELF_SKIN_H
#define ROT_SHELF_SKIN_H

#include "shelf_ground.h"
#include "shelf_images.h"
#include "shelf_moves.h"

enum { ROT_LOOKS = 8 };

typedef struct rot_canvas {
    float scale; /* Output pixels for each layout unit. */
    bool snap; /* Whole pixels, where units are not, so neighbours meet without a seam. */
    uint32_t colour;
    umber *core;
    ush_layer_cpu_target *target;
    umber_cpu *cpu;
    umber_command commands[1024];
    uint32_t count;
    int32_t clip[12]; /* The drag tip, then the rows of the settings card, then a sheet that unrolls. */
    float shift_x, shift_y; /* output pixels that everything is drawn away from its place, */
    bool aside; /* what is drawn does not go along with the pile */
    float gone; /* and how much of it is missing, up to 1 */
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
    /* CENTER and MIDDLE are those of the pile, from the edges it hangs at. */
    int fonts, margin, closed, open, start, gap, center, middle, card_width, tail, bar, inset, bar_height;
    int widths[5]; /* of the actions in their order; 0 for a look that folds them up */
    bool stepped; /* moves in a few hard steps, and never fades */
    bool coarse; /* icons are made of large pixels */
    bool sheet; /* the pictures stay on one sheet, which unrolls */
    bool samples; /* the look depends on the brightness beneath its controls */
    void (*layout)(rot_shelf_layout *, const rot_shelf_model *);
    void (*draw)(rot_canvas *);
    void (*button)(rot_canvas *, rot_shelf_box, rot_shelf_action, const char *); /* ACTION is also its icon. */
    void (*caption)(rot_canvas *, float);
} rot_skin;

extern const rot_skin rot_spines, rot_pills, rot_bits, rot_roll, rot_liquid, rot_water;
const rot_skin *rot_skin_find(const char *name);
/* NULL past the last look. */
const rot_skin *rot_skin_at(size_t index);
rot_shelf_box rot_place(const rot_shelf_layout *l, int x, int y, int w, int h);
rot_shelf_box rot_area(int x, int y, int w, int h);
rot_shelf_box rot_expand(rot_shelf_box b, int d);
/* What is drawn next belongs to a thing on its way: DX and DY are layout units from its place, SHOW its opacity. */
void rot_carry(rot_canvas *c, float dx, float dy, float show);
void rot_carry_none(rot_canvas *c);
/* What is there only while the pile is open. */
void rot_carry_open(rot_canvas *c);
void rot_carry_newest(rot_canvas *c);
void rot_carry_row(rot_canvas *c, size_t row);
void rot_carry_bar(rot_canvas *c);
/* How many pictures the pile shows: REST, or as many as follow it while it is carried. */
size_t rot_sheets(const rot_canvas *c, size_t rest);
/* What follows is picture I of them, which may be behind the pile. */
void rot_carry_sheet(rot_canvas *c, size_t i);
/* Together with any of these: what follows is B, a part of the pile, which may be on its way to the other side. */
void rot_turn(rot_canvas *c, rot_shelf_box b);
/* A second colour of what is drawn. rot_put does this to the first one. */
uint32_t rot_faded(const rot_canvas *c, uint32_t colour);
/* From 0 to 1, how much ACTION is lit. */
float rot_glow(const rot_canvas *c, rot_shelf_action action);
/* A light that passes over picture INDEX in B while its text is being read. */
void rot_sheen(rot_canvas *c, size_t index, rot_shelf_box b, float radius);
umber_command *rot_put(rot_canvas *c, rot_shelf_box b, uint16_t kind, uint32_t colour, float radius);
void rot_label(rot_canvas *c, rot_shelf_box b, const char *text, int px, int weight, uint32_t family, uint32_t colour);
typedef struct rot_type {
    int px, weight;
    uint32_t family;
} rot_type;
/* TEXT with its icon, both centred. The icon goes when the box is too narrow. */
void rot_worded(rot_canvas *c, rot_shelf_box b, rot_shelf_action icon, const char *text, rot_type type, uint32_t ink);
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
/* The mark of the Settings button in B. */
void rot_sliders(rot_canvas *c, rot_shelf_box b, uint32_t ink, bool round);

#endif
