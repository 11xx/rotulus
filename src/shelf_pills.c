#include "shelf_skin.h"

static const uint32_t blue = 0xffff840aU, pale = 0xfff5f3f2U;
static const rot_type face = {.px = 13, .weight = 500};

static void layout(rot_shelf_layout *l, const rot_shelf_model *m) {
    static const int sheets[][2] = {{28, 30}, {23, 34}, {35, 38}};
    for (size_t i = 0; i < 3 && i < m->count; i++) {
        l->pile[i] = rot_place(l, sheets[i][0], sheets[i][1], 136, 104);
    }
    l->badge = rot_place(l, 16, 120, m->count < 100 ? 32 : 58, 32);
    if (l->rows) {
        l->close = rot_place(l, 182, 50, 32, 32);
        l->settings = rot_place(l, 182, 88, 32, 32);
        l->hint = rot_place(l, 224, 69, 224, 32);
    }
}

static void label(rot_canvas *c, rot_shelf_box b, const char *text, int px, int weight) {
    rot_label(c, b, text, px, weight, 0, pale);
}

static void pill(rot_canvas *c, rot_shelf_box b) {
    float radius = (float)b.h / 2;
    rot_shadow(c, b, radius, 3, 10, 0x79000000U);
    rot_put(c, b, UMBER_FILL, 0xde1d1916U, radius);
    rot_put(c, b, UMBER_BORDER, 0x40ffffffU, radius)->p[0] = c->scale;
}

static void lit(rot_canvas *c, rot_shelf_box b, rot_shelf_action action) {
    float glow = rot_glow(c, action) * (c->m->pressed == action ? .5f : 1);
    if (glow > 0) {
        rot_put(c, b, UMBER_FILL, rot_mix(0xffffffU, 0x3affffffU, glow), (float)b.h / 2);
    }
}

static void draw(rot_canvas *c) {
    static const float angles[] = {-2, 5, -9};
    const rot_shelf_model *m = c->m;
    const rot_shelf_layout *l = c->l;
    for (size_t i = 0; i < l->rows; i++) {
        size_t index = l->first + i;
        rot_carry_row(c, i);
        bool on = index == l->selected;
        rot_shadow(c, l->cards[i], 8, 3, 10, 0x79000000U);
        rot_draw_card(c, index, l->cards[i],
                      (rot_card){.radius = 8,
                                 .degrees = rot_lean(&m->items[index]),
                                 .ring = on ? blue : 0,
                                 .place = on ? ROT_CARD_POINTED : ROT_CARD_ROW});
        rot_sheen(c, index, rot_expand(l->cards[i], -3), 6);
    }
    rot_carry_none(c);
    for (size_t i = rot_sheets(c, 3); i-- > 0;) {
        size_t at = i < 2 ? i : 2;
        rot_carry_sheet(c, i);
        rot_turn(c, l->pile[at]);
        rot_shadow(c, l->pile[at], 8, 3, 10, 0x79000000U);
        rot_draw_card(c, i, l->pile[at], (rot_card){.radius = 8, .degrees = angles[at], .place = ROT_CARD_PILE});
    }
    rot_carry_none(c);
    rot_turn(c, l->badge);
    rot_put(c, l->badge, UMBER_FILL, blue, 16);
    label(c, l->badge, c->number, 15, 700);
    if (!l->rows) {
        return;
    }
    rot_carry_open(c);
    pill(c, l->close);
    lit(c, l->close, ROT_SHELF_CLOSE);
    rot_icon(c, ROT_SHELF_CLOSE, l->close.x + 16, l->close.y + 16, pale);
    rot_shadow(c, l->settings, 16, 3, 10, 0x79000000U);
    rot_carry_bar(c);
    if (l->terms.w) {
        pill(c, l->terms);
        label(c, l->terms, m->terms, 12, 500);
    }
    if (l->actions) {
        pill(c, l->bar);
    }
    for (size_t i = 0; i < l->actions; i++) {
        rot_shelf_control a = l->controls[i];
        lit(c, a.box, a.action);
        rot_worded(c, a.box, a.icon, a.label, face, pale);
    }
}

static void caption(rot_canvas *c, float progress) {
    uint32_t first = c->count;
    pill(c, c->l->hint);
    label(c, c->l->hint, c->hint, 13, 500);
    for (uint32_t i = first; i < c->count; i++) {
        uint32_t colour = c->commands[i].colour;
        c->commands[i].colour = (colour & 0xffffffU) | (uint32_t)((float)(colour >> 24) * (1 - progress)) << 24;
    }
}

static void button(rot_canvas *c, rot_shelf_box b, rot_shelf_action action, const char *text) {
    pill(c, b);
    lit(c, b, action);
    rot_worded(c, b, action, text, face, pale);
}

static void sample(rot_canvas *c, rot_shelf_box b) {
    static const uint32_t papers[] = {0xffc9d8e4U, 0xfff3f7fbU};
    for (int i = 0; i < 2; i++) {
        rot_shelf_box sheet = rot_area(b.x + 7, b.y + 1, b.w - 14, b.h - 8);
        umber_command *turn = rot_put(c, sheet, UMBER_TURN, 0, 0);
        turn->p[0] = i ? -4 : 9;
        turn->ref = 1;
        rot_put(c, sheet, UMBER_FILL, papers[i], 3);
    }
    rot_shelf_box bar = rot_area(b.x + 2, b.y + b.h - 10, b.w - 14, 10);
    rot_put(c, bar, UMBER_FILL, 0xff1d1916U, 5);
    rot_put(c, bar, UMBER_BORDER, 0x59ffffffU, 5)->p[0] = c->scale;
    rot_put(c, rot_area(b.x + b.w - 10, b.y + b.h - 10, 10, 10), UMBER_FILL, blue, 5);
}

const rot_skin rot_pills = {
    .name = "pills",
    .card = {.paper = 0x16191d,
             .ink = 0xf2f3f5,
             .quiet = 0xb4bac4,
             .field = 0x2f343b,
             .edge = 0x474b50,
             .chosen = 0x0a6cdc,
             .warning = 0xffb27a,
             .line = 1,
             .radius = 16,
             .blur = 10,
             .text = 13,
             .weight = 500},
    .sample = sample,
    .margin = 27,
    .closed = 196,
    .open = 780,
    .start = 172,
    .gap = 14,
    .card_width = 160,
    .center = 112,
    .middle = 82,
    .tail = 18,
    .bar = 204,
    .inset = 5,
    .bar_height = 42,
    .widths = {86, 122, 140, 80, 104},
    .layout = layout,
    .draw = draw,
    .button = button,
    .caption = caption,
};
