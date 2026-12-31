#include "shelf_skin.h"

#include <math.h>
#include <stdio.h>

#include "shelf_fonts.h"

static const uint32_t ink = 0xff1f2a3bU, red = 0xff1c2aa3U, vellum = 0xffd7eaf4U, edge = 0xffb6d5e6U;

static void layout(rot_shelf_layout *l, const rot_shelf_model *m) {
    int w = l->width < 234 ? l->width - 50 : 176, x = (l->width < 234 ? l->width : 234) / 2 - w / 2;
    int end = l->rows ? l->height - 22 : 149;
    l->pile[0] = rot_place(l, x - 22, 16, w + 44, 34);
    l->pile[1] = rot_place(l, x, 42, w, end - 42);
    l->pile[2] = rot_place(l, x - 20, end - 9, w + 40, 18);
    int seal = m->count >= 100 ? 52 : 42;
    l->badge = rot_place(l, x + 33 - seal / 2, 12, seal, 42);
    if (l->rows) {
        l->close = rot_place(l, 234, 15, 28, 28);
        l->hint = rot_place(l, 232, 47, 240, 32);
    }
}

static void rod(rot_canvas *c, rot_shelf_box b) {
    int y = b.y + b.h / 2;
    rot_put(c, rot_area(b.x + 6, y - 4, b.w - 12, 8), UMBER_FILL, 0xff2b4574U, 2);
    for (int i = 0; i < 2; i++) {
        rot_gradient(c, rot_area(i ? b.x + b.w - 10 : b.x, y - 9, 10, 18), 4, 0xff3a5a8fU, 0xff1e3257U);
    }
    b.x += 18;
    b.w -= 36;
    rot_shadow(c, b, (float)(b.h / 2), 4, 9, 0x69000000U);
    int half = (b.h * 4 + 5) / 10;
    umber_command *k = rot_gradient(c, rot_area(b.x, b.y, b.w, half), 7, 0xff86b0c9U, 0xffe2f4fcU);
    k->radii[2] = k->radii[3] = 0;
    k = rot_gradient(c, rot_area(b.x, b.y + half, b.w, b.h - half), 7, 0xffe2f4fcU, 0xff5f92b0U);
    k->radii[0] = k->radii[1] = 0;
    rot_put(c, b, UMBER_BORDER, 0xcc527f9cU, 7)->p[0] = .75f * c->scale;
}

static void seal(rot_canvas *c, rot_shelf_box b) {
    static const int bumps[][3] = {{0, 0, 19},   {-9, -9, 10}, {10, -7, 11}, {8, 10, 10},
                                   {-10, 8, 11}, {0, 13, 8},   {1, -13, 9}};
    rot_shadow(c, rot_expand(b, -3), 18, 4, 7, 0x69000000U);
    for (size_t i = 0; i < 7; i++) {
        int r = bumps[i][2];
        rot_put(c, rot_area(b.x + 21 + bumps[i][0] - r, b.y + 21 + bumps[i][1] - r, 2 * r + b.w - 42, 2 * r),
                UMBER_FILL, 0xff19249dU, (float)r);
    }
    b = rot_expand(b, -7);
    rot_gradient(c, b, 14, 0xff111a7fU, 0xff2b3abdU)->p[0] = 60;
    rot_put(c, b, UMBER_BORDER, 0xb34f60d9U, 14)->p[0] = c->scale;
    b.y++;
    rot_label(c, b, c->number, 19, 400, 0, 0xff0a115fU);
    b.y--;
    rot_label(c, b, c->number, 19, 400, 0, 0xffa8b9f3U);
}

static void slip(rot_canvas *c, rot_shelf_box b) {
    rot_shadow(c, b, 2, 4, 9, 0x69000000U);
    rot_gradient(c, b, 2, vellum, 0xffc4dfedU);
    rot_put(c, b, UMBER_BORDER, 0xff6d9cb9U, 2)->p[0] = .75f * c->scale;
}

static void actions(rot_canvas *c) {
    const rot_shelf_layout *l = c->l;
    rot_carry_bar(c);
    if (l->actions) {
        slip(c, l->bar);
    }
    for (size_t i = 0; i < l->actions; i++) {
        rot_shelf_control a = l->controls[i];
        rot_shelf_box b = a.box;
        bool on = c->hover == a.action;
        float glow = rot_glow(c, a.action);
        if (b.x > l->bar.x + l->skin->inset) {
            rot_put(c, rot_area(b.x, b.y + 8, 1, 18), UMBER_FILL, 0xff608fb0U, 0);
        }
        if (glow > 0) {
            /* The line is drawn from the middle outwards. */
            int w = (int)((float)(b.w - 24) * glow);
            rot_put(c, rot_area(b.x + (b.w - w) / 2, b.y + 28, w, 1), UMBER_FILL, red, 0);
        }
        b.y += c->m->pressed == a.action ? 2 : 0;
        rot_worded(c, b, a.icon, a.label, (rot_type){.px = 17, .weight = 400, .family = on ? 0 : 1}, on ? red : ink);
    }
    if (l->terms.w) {
        slip(c, l->terms);
        rot_label(c, l->terms, c->m->terms, 16, 400, 0, ink);
    }
    rot_carry_open(c);
    slip(c, l->close);
    rot_label(c, l->close, "×", 20, 400, 0, c->hover == ROT_SHELF_CLOSE ? red : ink);
}

static void draw(rot_canvas *c) {
    const rot_shelf_layout *l = c->l;
    rot_shelf_box s = l->pile[1];
    /* The sheet unrolls from the length it has at rest, and shows only the pictures above the lower rod. */
    float open = l->rows && c->m->moves ? c->m->moves->open : 1;
    int hidden = l->rows ? (int)((float)(s.h - 107) * (1 - open)) : 0;
    s.y += l->top ? 0 : hidden;
    s.h -= hidden;
    /* The pictures that follow a scroll that is carried are loose slips. */
    for (size_t i = rot_sheets(c, 1); i-- > 1;) {
        rot_shelf_box b = rot_area(s.x + 13, l->top ? 55 : l->height - 135, s.w - 26, 80);
        rot_carry_sheet(c, i);
        rot_turn(c, b);
        slip(c, rot_expand(b, 5));
        rot_draw_picture(c, i, b, 0, false);
    }
    rot_carry_none(c);
    rot_turn(c, s);
    rot_shadow(c, s, 0, 4, 16, 0x69000000U);
    if (l->rows) {
        actions(c);
    }
    rot_carry_none(c);
    rot_turn(c, s);
    rot_gradient(c, s, 0, edge, vellum)->p[0] = 0;
    rot_gradient(c, rot_area(s.x + 60, s.y, s.w - 60, s.h), 0, vellum & 0xffffffU, edge)->p[0] = 0;
    for (int i = 0; i < 2; i++) {
        rot_put(c, rot_area(i ? s.x + s.w - 6 : s.x + 5, s.y, 1, s.h), UMBER_FILL, 0x591c2aa3U, 0);
    }
    uint32_t first = c->count;
    for (size_t i = 0; i < (l->rows ? l->rows : 1); i++) {
        if (l->rows) {
            rot_carry_row(c, i);
        } else {
            rot_carry(c, 0, 0, c->m->moves ? c->m->moves->land : 1);
        }
        rot_shelf_box b = l->rows ? l->cards[i] : rot_area(s.x + 13, l->top ? 55 : l->height - 135, s.w - 26, 80);
        if (!l->rows) {
            rot_turn(c, b);
        }
        bool on = l->rows && l->first + i == l->selected;
        rot_put(c, rot_expand(b, 3), UMBER_FILL, 0xfff0faffU, 0);
        rot_draw_picture(c, l->rows ? l->first + i : 0, b, 0, false);
        if (l->rows) {
            rot_sheen(c, l->first + i, b, 0);
        }
        rot_put(c, rot_expand(b, 3), UMBER_BORDER, on ? red : 0xff5c8aa9U, 0)->p[0] = (on ? 3 : .8f) * c->scale;
        if (i) {
            int y = l->top ? b.y - 9 : b.y + b.h + 9;
            rot_gradient(c, rot_area(s.x, y, s.w, 7), 0, 0x57345c7aU, 0x00345c7aU);
            rot_put(c, rot_area(s.x, y, s.w, 1), UMBER_FILL, 0xcc456f8dU, 0);
            for (int x = s.x + 9; x < s.x + s.w - 9; x += 12) {
                rot_shelf_box stitch = rot_area(x, y - 5, 2, 11);
                umber_command *k = rot_put(c, stitch, UMBER_TURN, 0, 0);
                k->p[0] = 32;
                k->ref = 1;
                rot_put(c, stitch, UMBER_FILL, 0xf22c4a6bU, 1);
            }
        }
    }
    rot_carry_none(c);
    if (hidden) {
        c->clip[8] = (int)(roundf((float)(s.x - 4) * c->scale) + c->shift_x);
        c->clip[9] = (int)roundf((float)s.y * c->scale);
        c->clip[10] = (int)roundf((float)(s.w + 8) * c->scale);
        c->clip[11] = (int)roundf((float)s.h * c->scale);
        for (uint32_t i = first; i < c->count; i++) {
            c->commands[i].clip = 3;
        }
    }
    rot_shelf_box far = l->pile[2];
    far.y += l->top ? -hidden : hidden;
    const rot_shelf_box parts[] = {far, l->pile[0], l->badge};
    for (int i = 0; i < 3; i++) {
        rot_carry_none(c);
        rot_turn(c, parts[i]);
        (i < 2 ? rod : seal)(c, parts[i]);
    }
}

static void caption(rot_canvas *c, float progress) {
    rot_shelf_box b = c->l->hint;
    bool left = c->l->left;
    int dx = (int)((float)(b.w + 40) * progress);
    int x = left ? b.x - 27 : b.x + b.w + 27;
    c->clip[0] = left ? (int)roundf((float)x * c->scale) : 0;
    c->clip[2] = (int)roundf((float)(left ? c->l->width : x) * c->scale);
    c->clip[3] = (int)roundf((float)c->l->height * c->scale);
    b.x += left ? -dx : dx;
    uint32_t first = c->count;
    slip(c, b);
    snprintf(c->hint, sizeof c->hint, c->m->count == 1 ? "drag to take this picture" : "drag the roll to take all %s",
             c->number);
    rot_label(c, rot_area(left ? b.x + 40 : b.x + 8, b.y, b.w - 48, b.h), c->hint, 16, 400, 1, ink);
    rot_label(c, rot_area(left ? b.x + 6 : b.x + b.w - 38, b.y, 32, b.h), left ? "☜" : "☞", 20, 400, 0, red);
    for (uint32_t i = first; i < c->count; i++) {
        c->commands[i].clip = 1;
    }
}

static void button(rot_canvas *c, rot_shelf_box b, rot_shelf_action action, const char *text) {
    slip(c, b);
    rot_worded(c, b, action, text, (rot_type){.px = 17, .weight = 400}, red);
}

static void sample(rot_canvas *c, rot_shelf_box b) {
    rot_put(c, rot_area(b.x + 5, b.y + 3, b.w - 10, b.h - 6), UMBER_FILL, vellum, 0);
    for (int i = 0; i < 3; i++) {
        rot_put(c, rot_area(b.x + 10, b.y + 10 + 4 * i, b.w - (i == 2 ? 28 : 20), 1), UMBER_FILL, ink, 0);
    }
    for (int i = 0; i < 2; i++) {
        rot_gradient(c, rot_area(b.x, i ? b.y + b.h - 6 : b.y, b.w, 6), 3, 0xffe2f4fcU, 0xff5f92b0U);
    }
    rot_put(c, rot_area(b.x + 6, b.y + 1, 10, 10), UMBER_FILL, red, 5);
}

const rot_skin rot_roll = {
    .name = "roll",
    .card = {.paper = 0xf4ead7,
             .ink = 0x3b2a1f,
             .quiet = 0x6f5236,
             .field = 0xe9dabc,
             .edge = 0xb99c6d,
             .chosen = 0xa32a1c,
             .warning = 0xa32a1c,
             .line = 1,
             .radius = 2,
             .blur = 9,
             .text = 16,
             .weight = 400},
    .sample = sample,
    .faces = {{.data = fonts_IMFellDWPica_Roman_ttf, .size = sizeof fonts_IMFellDWPica_Roman_ttf, .weight = 400},
              {.data = fonts_IMFellDWPica_Italic_ttf,
               .size = sizeof fonts_IMFellDWPica_Italic_ttf,
               .weight = 400,
               .family = 1}},
    .fonts = 2,
    .sheet = true,
    .margin = 21,
    .closed = 234,
    .open = 780,
    .start = 71,
    .gap = 18,
    .card_width = 150,
    .center = 117,
    .middle = 87,
    .tail = 40,
    .bar = 205,
    .inset = 4,
    .bar_height = 42,
    .widths = {88, 126, 140, 82, 106},
    .layout = layout,
    .draw = draw,
    .button = button,
    .caption = caption,
};
