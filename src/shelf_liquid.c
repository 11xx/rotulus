#include "shelf_skin.h"

#include <math.h>
#include <string.h>

#include "shelf_fonts.h"

static const uint32_t white = UINT32_MAX, blue = 0xffff9100U;
static const rot_type face = {.px = 14, .weight = 600};

static void layout(rot_shelf_layout *l, const rot_shelf_model *m) {
    /* The box around the outermost picture of the leaning pile. */
    l->pile[0] = rot_place(l, 19, 13, 166, 122);
    int badge = m->count < 100 ? 32 : 42;
    l->badge = rot_place(l, 12, 104, badge, 32);
    if (l->rows) {
        l->close = rot_place(l, 194, 39, 32, 32);
        l->settings = rot_place(l, 194, 77, 32, 32);
        l->hint = rot_place(l, 236, 53, 214, 42);
    }
    if (l->terms.w > 300) {
        l->terms = rot_area(l->left ? l->bar.x : l->bar.x + l->bar.w - 300, l->terms.y, 300, 30);
    }
}

static void material(rot_canvas *c) {
    ush_glass_material g = ush_glass_material_default();
    g.optics.frost_space = UMBER_FROST_EXACT;
    g.optics.flags |= UMBER_MATERIAL_FLAG_EXACT;
    g.optics.frost = 11;
    g.optics.refraction = 23;
    g.optics.rim_band = 9;
    memcpy(g.optics.tint, (float[4]){.07f, .07f, .085f, .74f}, sizeof g.optics.tint);
    g.clear_rim = 6;
    g.clear_tint = .62f;
    c->glass[0] = c->glass[1] = g;
}

/* Smoke that white words can be read on over any page. */
static void smoke(rot_canvas *c, rot_shelf_box b) {
    float r = (float)b.h / 2;
    rot_shadow(c, b, r, 3, 10, 0x40000000U);
    if (c->has_glass) {
        rot_pane(c, b, r, 0);
    } else {
        rot_put(c, b, UMBER_FILL, 0xeb1e1a1aU, r);
    }
    rot_rim(c, b, r, 0x9effffffU, 0x1fffffffU, 1);
}

static void lit(rot_canvas *c, rot_shelf_box b, float glow) {
    float r = (float)b.h / 2;
    rot_gradient(c, b, r, rot_mix(0xffffa22aU, 0xffffb44dU, glow), rot_mix(0xfff27f00U, 0xffff9119U, glow));
    rot_rim(c, b, r, 0xbfffffffU, 0x26ffffffU, 1);
}

static void bead(rot_canvas *c, rot_shelf_box b, rot_shelf_action action) {
    if (!b.w) {
        return;
    }
    smoke(c, b);
    float glow = action == ROT_SHELF_SETTINGS && c->m->settings ? 1 : rot_glow(c, action);
    if (glow > 0) {
        rot_put(c, b, UMBER_FILL, rot_mix(0xffffffU, 0x47ffffffU, glow), 16);
    }
    if (action == ROT_SHELF_SETTINGS) {
        rot_sliders(c, b, white, true);
    } else {
        rot_icon(c, action, b.x + 16, b.y + 16, white);
    }
}

static void draw(rot_canvas *c) {
    const rot_shelf_layout *l = c->l;
    static const float pile[] = {-2, 5, -9};
    material(c);
    if (c->m->alone) {
        return;
    }
    for (size_t i = 0; i < l->rows; i++) {
        size_t index = l->first + i;
        rot_carry_row(c, i);
        rot_shadow(c, l->cards[i], 14, 3, 12, 0x73000000U);
        rot_card card = {.radius = 14, .degrees = rot_lean(&c->m->items[index])};
        if (index == l->selected) {
            card.ring = blue;
            card.place = ROT_CARD_POINTED;
        }
        rot_draw_card(c, index, l->cards[i], card);
        rot_sheen(c, index, rot_expand(l->cards[i], -3), 11);
    }
    rot_carry_none(c);
    rot_shelf_box top = rot_place(l, 27, 24, 150, 100);
    for (size_t i = rot_sheets(c, 3); i-- > 0;) {
        rot_carry_sheet(c, i);
        rot_turn(c, top);
        if (i != 1 || (c->m->moves && c->m->moves->trailing)) {
            rot_shadow(c, top, 14, 3, 12, 0x73000000U);
        }
        rot_draw_card(c, i, top, (rot_card){.radius = 14, .degrees = pile[i < 2 ? i : 2], .place = ROT_CARD_PILE});
    }
    rot_carry_none(c);
    rot_turn(c, l->badge);
    lit(c, l->badge, 0);
    rot_label(c, l->badge, c->number, 15, 600, 0, white);
    if (!l->rows) {
        return;
    }
    rot_carry_bar(c);
    if (l->actions) {
        smoke(c, l->bar);
    }
    for (size_t i = 0; i < l->actions; i++) {
        rot_shelf_control a = l->controls[i];
        rot_shelf_box b = rot_area(a.box.x + 2, a.box.y, a.box.w - 4, a.box.h);
        float glow = rot_glow(c, a.action);
        bool down = c->m->pressed == a.action;
        b = down ? rot_expand(b, -1) : b;
        if (i) {
            rot_put(c, b, UMBER_FILL, down ? 0x14ffffffU : rot_mix(0x1affffffU, 0x47ffffffU, glow), 20);
            rot_rim(c, b, 20, 0x6bffffffU, 0x1affffffU, 1);
        } else {
            lit(c, b, glow);
        }
        rot_worded(c, b, a.icon, a.label, face, white);
    }
    if (l->terms.w) {
        smoke(c, l->terms);
        rot_worded(c, l->terms, ROT_SHELF_NONE, c->m->terms, (rot_type){.px = 13, .weight = 600}, white);
    }
    rot_carry_open(c);
    bead(c, l->close, ROT_SHELF_CLOSE);
    bead(c, l->settings, ROT_SHELF_SETTINGS);
}

static void sample(rot_canvas *c, rot_shelf_box b) {
    rot_gradient(c, b, 9, 0xffd9b38cU, 0xff8a5a3aU);
    rot_rim(c, b, 9, 0x9effffffU, 0x1fffffffU, 1);
    lit(c, rot_area(b.x + 4, b.y + b.h - 15, 11, 11), 0);
    rot_shelf_box pill = rot_area(b.x + 18, b.y + b.h - 15, b.w - 22, 11);
    rot_put(c, pill, UMBER_FILL, 0xc71e1a1aU, 5.5f);
    rot_rim(c, pill, 5.5f, 0x9effffffU, 0x1fffffffU, 1);
}

/* The words go first, then the pill draws in to a bead at its middle, and the bead shrinks away. */
static void caption(rot_canvas *c, float progress) {
    rot_shelf_box b = c->l->hint;
    float left = 1 - progress;
    int h = (int)roundf((float)b.h * fminf(1, 3 * left));
    int w = (int)roundf((float)b.h + (float)(b.w - b.h) * left * left);
    w = w < h || left < 1.f / 3 ? h : w;
    smoke(c, rot_area(b.x + (b.w - w) / 2, b.y + (b.h - h) / 2, w, h));
    uint32_t alpha = (uint32_t)(255 * fmaxf(0, 1 - 6 * progress));
    if (alpha) {
        rot_worded(c, b, ROT_SHELF_NONE, c->hint, face, alpha << 24 | 0xffffffU);
    }
}

static void button(rot_canvas *c, rot_shelf_box b, rot_shelf_action action, const char *text) {
    material(c);
    smoke(c, b);
    float glow = rot_glow(c, action);
    if (glow > 0) {
        rot_put(c, b, UMBER_FILL, rot_mix(0xffffffU, 0x47ffffffU, glow), (float)b.h / 2);
    }
    rot_worded(c, b, action, text, face, white);
}

const rot_skin rot_liquid = {
    .name = "liquid-glass",
    .card = {.paper = 0x1a1a1e,
             .ink = 0xffffff,
             .quiet = 0xd9dce3,
             .field = 0x36363c,
             .chosen = 0x0a6cdc,
             .warning = 0xffc79e,
             .radius = 22,
             .blur = 12,
             .text = 13,
             .weight = 600,
             .glass = 1},
    .sample = sample,
    .faces = {{.data = fonts_Inter_SemiBold_ttf, .size = sizeof fonts_Inter_SemiBold_ttf, .weight = 600}},
    .fonts = 1,
    .margin = 19,
    .closed = 225,
    .open = 720,
    .start = 150,
    .gap = 18,
    .card_width = 150,
    .center = 102,
    .middle = 74,
    .tail = 26,
    .bar = 198,
    .inset = 6,
    .bar_height = 52,
    .widths = {82, 116, 130, 76, 96},
    .layout = layout,
    .draw = draw,
    .button = button,
    .caption = caption,
};
