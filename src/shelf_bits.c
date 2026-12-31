#include "shelf_skin.h"

#include <math.h>
#include <stdlib.h>

#include "shelf_fonts.h"

static const uint32_t black = 0xff000000U, white = UINT32_MAX;
static const rot_type face = {.px = 21, .weight = 400};
static const int pattern[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

static void layout(rot_shelf_layout *l, const rot_shelf_model *m) {
    for (int i = 0; i < 3 && (size_t)i < m->count; i++) {
        l->pile[i] = rot_place(l, 25 + 6 * i, 22 + 6 * i, 154, 126);
    }
    if (l->rows) {
        l->close = rot_place(l, 201, 58, 30, 30);
        l->settings = rot_place(l, 201, 94, 30, 30);
        l->hint = rot_place(l, 243, 74, 226, 34);
    }
}

bool rot_shelf_dither(rot_canvas *c, size_t index, rot_shelf_box b, umber_command *img) {
    rot_shelf_thumb *thumb = rot_shelf_find(c->images, &c->m->items[index]);
    rot_image src = thumb->image;
    size_t pile = b.y == c->l->pile[0].y + 24;
    img->x = roundf(img->x);
    img->y = roundf(img->y);
    img->w = roundf(img->w);
    img->h = roundf(img->h);
    if (thumb->copies[pile].ref && thumb->copies[pile].holds == (int)img->h) {
        img->ref = thumb->copies[pile].ref;
        return true;
    }
    int w = (int)img->w, h = (int)img->h;
    uint8_t *pixels = malloc((size_t)w * (size_t)h * 4);
    if (!pixels) {
        return false;
    }
    double step = fmin((double)src.width / b.w, (double)src.height / b.h);
    for (int y = 0; y < h; y++) {
        int j = y * b.h / h;
        uint32_t sy = (uint32_t)((src.height - b.h * step) / 2 + (j + 0.5) * step);
        for (int x = 0; x < w; x++) {
            int i = x * b.w / w;
            uint32_t sx = (uint32_t)((src.width - b.w * step) / 2 + (i + 0.5) * step);
            const uint8_t *p = src.rgba + sy * src.stride + sx * 4;
            int grey = (54 * p[0] + 183 * p[1] + 19 * p[2]) / 256;
            uint8_t *q = pixels + 4 * (y * w + x);
            q[0] = q[1] = q[2] = grey > pattern[j % 4][i % 4] * 16 + 8 ? 255 : 0;
            q[3] = 255;
        }
    }
    bool ok = rot_shelf_copy(c->images, c->cpu, thumb, pile, h, w, h, pixels);
    img->ref = thumb->copies[pile].ref;
    return ok;
}

static void plate(rot_canvas *c, rot_shelf_box b, int line) {
    rot_put(c, rot_area(b.x + 4, b.y + 4, b.w, b.h), UMBER_FILL, black, 0);
    rot_put(c, b, UMBER_FILL, white, 0);
    rot_put(c, b, UMBER_BORDER, black, 0)->p[0] = (float)line * c->scale;
}

/* The bar at the top of a window. */
static void stripes(rot_canvas *c, rot_shelf_box w) {
    for (int i = 0; i < 5; i++) {
        rot_put(c, rot_area(w.x + 5, w.y + 5 + i * 3, w.w - 10, 1), UMBER_FILL, black, 0);
    }
}

static void draw(rot_canvas *c) {
    const rot_shelf_layout *l = c->l;
    rot_shelf_box w = l->pile[0];
    for (size_t i = 0; i < l->rows; i++) {
        rot_carry_row(c, i);
        bool active = l->first + i == l->selected;
        plate(c, rot_expand(l->cards[i], active ? 5 : 2), active ? 3 : 2);
        rot_draw_picture(c, l->first + i, l->cards[i], 0, !active);
    }
    rot_carry_none(c);
    for (size_t i = rot_sheets(c, 3); i-- > 1;) {
        rot_shelf_box sheet = l->pile[i < 2 ? i : 2];
        rot_carry_sheet(c, i);
        rot_turn(c, sheet);
        rot_put(c, sheet, UMBER_FILL, white, 0);
        rot_put(c, sheet, UMBER_BORDER, black, 0)->p[0] = 2 * c->scale;
        if (c->m->moves && c->m->moves->trailing) {
            stripes(c, sheet);
        }
    }
    rot_carry_none(c);
    rot_turn(c, w);
    plate(c, w, 2);
    stripes(c, w);
    int tw = c->m->count >= 100 ? 94 : c->m->count >= 10 ? 76 : 64;
    rot_shelf_box title = rot_area(w.x + 83 - tw / 2, w.y + 2, tw, 20);
    rot_put(c, title, UMBER_FILL, white, 0);
    rot_label(c, title, c->title, 20, 400, 0, black);
    rot_draw_picture(c, 0, rot_area(w.x + 2, w.y + 24, 150, 100), 0, true);
    rot_put(c, rot_area(w.x, w.y + 22, w.w, 2), UMBER_FILL, black, 0);
    if (!l->rows) {
        return;
    }
    rot_carry_open(c);
    bool near = c->hover == ROT_SHELF_CLOSE;
    rot_put(c, l->close, UMBER_FILL, near ? black : white, 0);
    rot_put(c, l->close, UMBER_BORDER, black, 0)->p[0] = 2 * c->scale;
    rot_icon(c, ROT_SHELF_CLOSE, l->close.x + 15, l->close.y + 15, near ? white : black);
    rot_carry_bar(c);
    if (l->terms.w) {
        plate(c, l->terms, 2);
        rot_label(c, l->terms, c->m->terms, 18, 400, 0, black);
    }
    if (l->actions) {
        plate(c, l->bar, 2);
    }
    for (size_t i = 0; i < l->actions; i++) {
        rot_shelf_control a = l->controls[i];
        bool on = c->hover == a.action;
        if (on) {
            rot_put(c, a.box, UMBER_FILL, black, 0);
        }
        if (a.box.x > l->bar.x + l->skin->inset) {
            rot_put(c, rot_area(a.box.x, a.box.y, 2, a.box.h), UMBER_FILL, black, 0);
        }
        a.box.y += c->m->pressed == a.action ? 2 : 0;
        rot_worded(c, a.box, a.icon, a.label, face, on ? white : black);
    }
}

static void caption(rot_canvas *c, float progress) {
    rot_shelf_box b = c->l->hint;
    int step = (int)(progress * 4);
    uint32_t start = c->count;
    plate(c, b, 2);
    rot_label(c, b, c->hint, 20, 400, 0, black);
    if (!step) {
        return;
    }
    umber_frame f = {.commands = c->commands + start, .count = c->count - start};
    int w = (int)roundf((float)(b.w + 4) * c->scale), h = (int)roundf((float)(b.h + 4) * c->scale);
    uint8_t *pixels = calloc((size_t)w * (size_t)h, 4);
    if (!pixels) {
        return;
    }
    for (uint32_t i = start; i < c->count; i++) {
        c->commands[i].x -= (float)b.x * c->scale;
        c->commands[i].y -= (float)b.y * c->scale;
    }
    c->count = start;
    if (umber_cpu_draw(c->cpu, &f, pixels, w, h)) {
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                uint8_t *p = pixels + 4 * (y * w + x);
                p[0] = p[1] = p[2] = p[0] > 127 ? 255 : 0;
                p[3] = p[3] > 127 && pattern[(y * (b.h + 4) / h) % 4][(x * (b.w + 4) / w) % 4] >= step * 4 ? 255 : 0;
            }
        }
        uint32_t id = ROT_SHELF_REFS + (uint32_t)step;
        if (umber_cpu_set_image(c->cpu, id, w, h, pixels)) {
            rot_put(c, rot_area(b.x, b.y, b.w + 4, b.h + 4), UMBER_IMAGE, white, 0)->ref = id;
        }
    }
    free(pixels);
}

static void button(rot_canvas *c, rot_shelf_box b, rot_shelf_action action, const char *text) {
    rot_put(c, b, UMBER_FILL, white, 10);
    rot_put(c, b, UMBER_BORDER, black, 10)->p[0] = 3 * c->scale;
    rot_put(c, rot_expand(b, -5), UMBER_BORDER, black, 6)->p[0] = roundf(1.5f * c->scale);
    rot_worded(c, b, action, text, face, black);
}

static void sample(rot_canvas *c, rot_shelf_box b) {
    b.w -= 2;
    b.h -= 2;
    rot_put(c, rot_area(b.x + 2, b.y + 2, b.w, b.h), UMBER_FILL, black, 0);
    rot_put(c, b, UMBER_FILL, white, 0);
    rot_put(c, b, UMBER_BORDER, black, 0)->p[0] = c->scale;
    rot_put(c, rot_area(b.x, b.y + 6, b.w, 1), UMBER_FILL, black, 0);
    for (int y = b.y + 9; y < b.y + b.h - 2; y += 4) {
        for (int x = b.x + 3 + (y - b.y) / 4 % 2 * 2; x < b.x + b.w - 3; x += 4) {
            rot_put(c, rot_area(x, y, 2, 2), UMBER_FILL, black, 0);
        }
    }
}

const rot_skin rot_bits = {
    .name = "one-bit",
    .card = {.paper = 0xffffff, .field = 0xffffff, .line = 2, .drop = 4, .text = 18, .weight = 400},
    .sample = sample,
    .faces = {{.data = fonts_Jersey15_Regular_ttf, .size = sizeof fonts_Jersey15_Regular_ttf, .weight = 400}},
    .fonts = 1,
    .stepped = true,
    .coarse = true,
    .margin = 9,
    .closed = 196,
    .open = 780,
    .start = 170,
    .gap = 18,
    .card_width = 150,
    .center = 102,
    .middle = 85,
    .tail = 14,
    .bar = 202,
    .bar_height = 36,
    .widths = {88, 126, 140, 80, 104},
    .layout = layout,
    .draw = draw,
    .button = button,
    .caption = caption,
};
