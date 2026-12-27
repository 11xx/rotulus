#include "shelf_skin.h"

static void layout(rot_shelf_layout *l, const rot_shelf_model *m) {
    l->pile[0] = rot_place(l, 28, 30, 136, 104);
    if (m->count > 1) {
        l->pile[1] = rot_place(l, 23, 34, 136, 104);
    }
    if (m->count > 2) {
        l->pile[2] = rot_place(l, 35, 38, 136, 104);
    }
    l->badge = rot_place(l, 16, 120, m->count < 100 ? 32 : 58, 32);
    if (l->rows) {
        l->close = rot_place(l, 152, 120, 32, 32);
        l->hint = rot_place(l, 190, 58, 224, 32);
    }
}

static const uint32_t blue = 0xffff840aU;

static void label(rot_canvas *c, rot_shelf_box b, const char *text, int px, int weight) {
    rot_label(c, b, text, px, weight, 0, 0xfff5f3f2U);
}

static void shadow(rot_canvas *c, rot_shelf_box b, float radius) {
    b.y += 3;
    rot_put(c, b, UMBER_SHADOW, 0x79000000U, radius)->p[0] = 10 * c->scale;
}

static void pill(rot_canvas *c, rot_shelf_box b) {
    float radius = (float)b.h / 2;
    shadow(c, b, radius);
    rot_put(c, b, UMBER_FILL, 0xde1d1916U, radius);
    rot_put(c, b, UMBER_BORDER, 0x40ffffffU, radius)->p[0] = c->scale;
}

static void card(rot_canvas *c, size_t i, rot_shelf_box b, float angle, bool active) {
    umber_command *turn = rot_put(c, b, UMBER_TURN, 0, 0);
    turn->p[0] = angle;
    turn->ref = 3;
    shadow(c, b, 8);
    rot_draw_picture(c, i, b, 8, false);
    rot_put(c, b, UMBER_BORDER, active ? blue : 0x42ffffffU, 8)->p[0] = (active ? 3 : 1) * c->scale;
}

static void draw(rot_canvas *c) {
    const rot_shelf_model *m = c->m;
    const rot_shelf_layout *l = c->l;
    rot_shelf_image(c->images, c->target, m->items);
    static const float angles[] = {-2, 5, -9};
    for (size_t i = m->count < 3 ? m->count : 3; i-- > 0;) {
        card(c, i, l->pile[i], angles[i], false);
    }
    rot_put(c, l->badge, UMBER_FILL, blue, 16);
    label(c, l->badge, c->number, 15, 700);
    if (l->rows) {
        pill(c, l->close);
        label(c, l->close, "×", 18, 600);
        for (size_t i = 0; i < l->rows; i++) {
            size_t idx = l->first + i;
            card(c, idx, l->cards[i], i % 2 ? -1 : 2, idx == l->selected);
        }
        if (l->terms.w) {
            pill(c, l->terms);
            label(c, l->terms, m->terms, 12, 500);
        }
        pill(c, l->bar);
        for (size_t i = 0; i < l->actions; i++) {
            rot_shelf_control a = l->controls[i];
            if (c->hover == a.action) {
                rot_put(c, a.box, UMBER_FILL, 0x3affffffU, 16);
            }
            label(c, a.box, a.label, 13, 500);
        }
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

static void button(rot_canvas *c, rot_shelf_box b) {
    pill(c, b);
    rot_arrow(c, UINT32_MAX);
    b.x += 9;
    label(c, b, "Scroll", 14, 600);
}

const rot_skin rot_pills = {
    .name = "pills",
    .margin = 27,
    .closed = 196,
    .start = 172,
    .gap = 14,
    .card_width = 160,
    .center = 112,
    .tail = 18,
    .bar = 204,
    .inset = 5,
    .bar_height = 42,
    .layout = layout,
    .draw = draw,
    .button = button,
    .caption = caption,
};
