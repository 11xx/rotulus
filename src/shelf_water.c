#include "shelf_skin.h"

#include <math.h>
#include <string.h>

#include "shelf_fonts.h"

static const uint32_t white = UINT32_MAX, deep = 0xff261c0bU;
static const rot_type face = {.px = 14, .weight = 600};

static void layout(rot_shelf_layout *l, const rot_shelf_model *m) {
    int behind = m->count < 3 ? (int)m->count - 1 : 2;
    l->pile[0] = rot_place(l, 27, 24, 150 + 5 * behind, 100 + 7 * behind);
    l->badge = rot_place(l, 38, 34, 52, 52);
    /* These two wait for the sample, because it cannot see beneath them once they are drawn. */
    if (l->rows && !m->sampling) {
        l->close = rot_place(l, 197, 42, 36, 36);
        l->settings = rot_place(l, 197, 84, 36, 36);
        l->hint = rot_place(l, 243, 58, 222, 46);
    }
    if (l->terms.w > 320) {
        l->terms = rot_area(l->left ? l->bar.x : l->bar.x + l->bar.w - 320, l->terms.y, 320, 30);
    }
}

static umber_material body(float refraction, float band) {
    umber_material m = umber_default_material();
    m.transmission = 1;
    m.frost_space = UMBER_FROST_EXACT;
    m.light_anchor = UMBER_ANCHOR_ELEMENT;
    m.flags = UMBER_MATERIAL_FLAG_EXACT | UMBER_MATERIAL_FLAG_ANCHOR_ELEMENT;
    m.refraction = refraction;
    m.rim_band = band;
    m.tint[3] = 0;
    m.studio_gain = 0;
    return m;
}

static void material(rot_canvas *c) {
    ush_glass_material clear = ush_glass_material_default();
    clear.optics = body(24, 15);
    clear.optics.frost = 3.5f;
    clear.optics.rim_curve = .35f;
    memcpy(clear.optics.tint, (float[4]){.75f, .93f, 1, .07f}, sizeof clear.optics.tint);
    clear.clear_rim = 10;
    clear.clear_tint = 1;
    ush_glass_material smoky = clear;
    smoky.optics.frost = 7;
    memcpy(smoky.optics.tint, (float[4]){.03f, .10f, .15f, .66f}, sizeof smoky.optics.tint);
    smoky.clear_tint = .6f;
    c->glass[0] = clear;
    c->glass[1] = smoky;
    c->material = body(18 * c->scale, 20 * c->scale);
}

/* Clear water has no colour to write on, so its ink follows the screen beneath. Smoke stands in where that is
 * mixed or not known. */
static uint32_t drop(rot_canvas *c, rot_shelf_box b, float glow) {
    static const uint32_t painted[] = {0xe6221a0bU, 0xdbfffbf5U, 0xb8302010U};
    rot_ground_tone tone = rot_ground_under(c->ground, c->l, b);
    bool light = tone == ROT_GROUND_LIGHT;
    float r = (float)b.h / 2;
    rot_shelf_box foot = {b.x + 4, b.y + 4, b.w - 8, b.h - 4};
    rot_shadow(c, foot, r - 2, 4, 10, light ? 0x3d000000U : 0x57000000U);
    if (c->has_glass) {
        rot_pane(c, b, r, tone == ROT_GROUND_MIXED ? 1 : 0);
    } else {
        rot_put(c, b, UMBER_FILL, painted[tone], r);
    }
    if (glow > 0) {
        uint32_t veil = light ? 0x2e3c3012U : 0x1fffffffU;
        rot_put(c, b, UMBER_FILL, rot_mix(veil & 0xffffffU, veil, glow), r);
    }
    if (light) {
        rot_put(c, b, UMBER_BORDER, 0x4d3c3012U, r)->p[0] = c->scale;
        b = rot_expand(b, -1);
        r--;
    }
    rot_rim(c, b, r, white, 0x59ffffffU, 1.4f);
    rot_rim(c, rot_expand(b, -3), r - 3, light ? 0xccffffffU : 0x61ffffffU, 0x00ffffffU, 1);
    return light ? deep : white;
}

/* A thin halo of the other ink holds a mark if the page beneath it changes. */
static uint32_t other(uint32_t ink) {
    return ink == white ? 0x401c1404U : 0x59ffffffU;
}

static void halo(rot_canvas *c, uint32_t ink) {
    umber_command word = c->commands[--c->count];
    float reach = 1.1f * c->scale;
    for (int i = 0; i < 4; i++) {
        umber_command *k = &c->commands[c->count++];
        *k = word;
        k->x += i & 1 ? reach : -reach;
        k->y += i & 2 ? reach : -reach;
        k->colour = rot_faded(c, other(ink));
    }
    c->commands[c->count++] = word;
}

static void words(rot_canvas *c, rot_shelf_box b, const char *text, int px, uint32_t ink) {
    rot_worded(c, b, ROT_SHELF_NONE, text, (rot_type){.px = px, .weight = 600}, ink);
    halo(c, ink);
}

static void mark(rot_canvas *c, rot_shelf_action icon, int x, int y, uint32_t ink) {
    for (int i = 0; i < 4; i++) {
        rot_icon(c, icon, x + (i & 1 ? 1 : -1), y + (i & 2 ? 1 : -1), other(ink));
    }
    rot_icon(c, icon, x, y, ink);
}

/* An icon and its words, which share the room of the button. */
static void named(rot_canvas *c, rot_shelf_box b, rot_shelf_action icon, const char *text, uint32_t ink) {
    uint32_t first = c->count;
    rot_worded(c, b, icon, text, face, ink);
    bool fits = c->count > first + 1;
    int x = (int)((c->commands[first].x - c->shift_x) / c->scale) - 12;
    c->count = first + 1;
    halo(c, ink);
    if (fits) {
        mark(c, icon, x, b.y + b.h / 2, ink);
    }
}

static void slab(rot_canvas *c, size_t i, rot_shelf_box b, bool on, bool pile) {
    b = on ? rot_expand(b, 6) : b;
    if (!pile || i != 1) {
        rot_shadow(c, b, 20, 3, 10, on ? 0x80000000U : 0x66000000U);
    }
    rot_draw_card(c, i, b,
                  (rot_card){.radius = 20,
                             .bend = on ? 17 : 9,
                             .place = pile ? ROT_CARD_PILE
                                      : on ? ROT_CARD_POINTED
                                           : ROT_CARD_ROW});
    if (on) {
        rot_rim(c, rot_expand(b, -7), 13, 0x8cffffffU, 0x0dffffffU, 1);
    }
    rot_rim(c, b, 20, white, on ? 0x80ffffffU : 0x26ffffffU, on ? 2.5f : 1.25f);
}

static void bead(rot_canvas *c, rot_shelf_box b, rot_shelf_action action) {
    if (!b.w) {
        return;
    }
    bool settings = action == ROT_SHELF_SETTINGS;
    uint32_t ink = drop(c, b, settings && c->m->settings ? 1 : rot_glow(c, action));
    if (!settings) {
        mark(c, action, b.x + 18, b.y + 18, ink);
        return;
    }
    for (int i = 0; i < 5; i++) {
        int x = i == 4 ? 0 : i & 1 ? 1 : -1, y = i == 4 ? 0 : i & 2 ? 1 : -1;
        rot_sliders(c, rot_area(b.x + x, b.y + y, b.w, b.h), i == 4 ? ink : other(ink), true);
    }
}

static void draw(rot_canvas *c) {
    const rot_shelf_layout *l = c->l;
    material(c);
    if (c->m->alone) {
        return;
    }
    for (size_t i = 0; i < l->rows; i++) {
        rot_carry_row(c, i);
        slab(c, l->first + i, l->cards[i], l->first + i == l->selected, false);
        rot_sheen(c, l->first + i, rot_expand(l->cards[i], -2), 18);
    }
    rot_carry_none(c);
    for (size_t i = rot_sheets(c, 3); i-- > 0;) {
        int at = i < 2 ? (int)i : 2;
        rot_shelf_box b = rot_place(l, 27 + 5 * at, 24 + 7 * at, 150, 100);
        rot_carry_sheet(c, i);
        rot_turn(c, b);
        slab(c, i, b, false, true);
    }
    rot_carry_none(c);
    rot_shelf_box n = l->badge;
    rot_turn(c, n);
    rot_shadow(c, rot_expand(n, -3), 22, 4, 8, 0x80000000U);
    /* The count rests on the pile and bends the picture beneath it. */
    c->lens = umber_default_placement(0);
    c->lens.backdrop = c->count;
    c->lens.opacity = 1 - c->gone;
    rot_put(c, n, UMBER_MATERIAL, 0, 26);
    rot_put(c, n, UMBER_FILL, 0x5c2c2204U, 26);
    rot_gradient(c, n, 26, 0x66ffffffU, 0x00ffffffU);
    rot_rim(c, n, 26, white, 0x4dffffffU, 1.4f);
    words(c, n, c->number, 19, white);
    if (!l->rows) {
        return;
    }
    rot_carry_bar(c);
    for (size_t i = 0; i < l->actions; i++) {
        rot_shelf_control a = l->controls[i];
        rot_shelf_box b = rot_area(a.box.x + 3, a.box.y, a.box.w - 6, a.box.h);
        b = c->m->pressed == a.action ? rot_expand(b, -1) : b;
        named(c, b, a.icon, a.label, drop(c, b, rot_glow(c, a.action)));
    }
    if (l->terms.w) {
        words(c, l->terms, c->m->terms, 13, drop(c, l->terms, 0));
    }
    rot_carry_open(c);
    bead(c, l->close, ROT_SHELF_CLOSE);
    bead(c, l->settings, ROT_SHELF_SETTINGS);
}

static void sample(rot_canvas *c, rot_shelf_box b) {
    rot_gradient(c, b, 13, 0xffe0c89aU, 0xff9c6e34U);
    rot_put(c, rot_expand(b, -5), UMBER_FILL, 0x33fff4e0U, 9);
    rot_rim(c, rot_expand(b, -5), 9, 0x9effffffU, 0x40ffffffU, 1);
    rot_rim(c, b, 13, white, 0x59ffffffU, 1.4f);
    rot_put(c, rot_area(b.x + 9, b.y + 6, 12, 4), UMBER_FILL, 0xb3ffffffU, 2);
}

/* The drop breaks into three beads, which dry up. */
static void caption(rot_canvas *c, float progress) {
    rot_shelf_box b = c->l->hint;
    if (progress <= 0) {
        words(c, b, c->hint, 14, drop(c, b, 0));
        return;
    }
    float left = 1 - progress;
    int h = (int)roundf((float)b.h * left), part = b.w / 3;
    int w = (int)roundf((float)b.h * left + (float)(part - b.h) * left * left);
    for (int i = 0; i < 3 && h > 3; i++) {
        drop(c, rot_area(b.x + part * i + (part - w) / 2, b.y + (b.h - h) / 2, w, h), 0);
    }
}

static void button(rot_canvas *c, rot_shelf_box b, rot_shelf_action action, const char *text) {
    material(c);
    uint32_t ink = drop(c, b, rot_glow(c, action));
    rot_worded(c, b, action, text, face, ink);
}

const rot_skin rot_water = {
    .name = "water",
    .card = {.paper = 0x102030,
             .ink = 0xffffff,
             .quiet = 0xdcebf4,
             .field = 0x2c3e50,
             .chosen = 0xd6f1ff,
             .warning = 0xffc79e,
             .radius = 24,
             .blur = 12,
             .text = 13,
             .weight = 600,
             .glass = 2},
    .sample = sample,
    .faces = {{.data = fonts_Inter_SemiBold_ttf, .size = sizeof fonts_Inter_SemiBold_ttf, .weight = 600}},
    .fonts = 1,
    .margin = 22,
    .samples = true,
    .closed = 225,
    .open = 820,
    .start = 150,
    .gap = 18,
    .card_width = 150,
    .center = 102,
    .middle = 74,
    .tail = 26,
    .bar = 200,
    .bar_height = 46,
    .widths = {96, 134, 148, 92, 114},
    .layout = layout,
    .draw = draw,
    .button = button,
    .caption = caption,
};
