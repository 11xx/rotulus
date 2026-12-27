#include "shelf_layout.h"

#include <string.h>

static int minimum(int a, int b) {
    return a < b ? a : b;
}

static rot_shelf_box place(int x, int y, int w, int h, int width, int height, bool left, bool top) {
    return (rot_shelf_box){.x = left ? x : width - x - w, .y = top ? y : height - y - h, .w = w, .h = h};
}

static void actions(rot_shelf_layout *l, bool left) {
    static const rot_shelf_control buttons[] = {
        {.action = ROT_SHELF_COPY, .label = "Copy picture", .box.w = 115},
        {.action = ROT_SHELF_SAVE, .label = "Save", .box.w = 62},
        {.action = ROT_SHELF_REMOVE, .label = "Remove", .box.w = 80},
    };
    rot_shelf_box card = l->cards[l->selected - l->first];
    int width = 10;
    for (size_t i = 0; i < sizeof buttons / sizeof *buttons; i++) {
        width += buttons[i].box.w;
    }
    int x = left ? 204 : l->width - 204 - width;
    int y = card.y + (card.h - 42) / 2;
    l->bar = (rot_shelf_box){.x = x, .y = y, .w = width, .h = 42};
    x += 5;
    for (size_t i = 0; i < sizeof buttons / sizeof *buttons; i++) {
        rot_shelf_control c = buttons[i];
        c.box.x = x;
        c.box.y = y + 5;
        c.box.h = 32;
        x += c.box.w;
        l->controls[l->actions++] = c;
    }
}

void rot_shelf_arrange(rot_shelf_layout *l, const rot_shelf_model *m, int width, int height, const char *corner) {
    bool top = !strncmp(corner, "top-", 4), left = strstr(corner, "-left") != NULL;
    size_t rows = height >= 290 && m->expanded ? (size_t)(height - 176) / 114 : 0;
    if (rows > ROT_SHELF_ROWS) {
        rows = ROT_SHELF_ROWS;
    }
    if (rows > m->count) {
        rows = m->count;
    }
    width = minimum(width, rows ? 700 : 196);
    height = minimum(height, 176 + 114 * (int)rows);
    *l = (rot_shelf_layout){.width = width, .height = height, .rows = rows};
    l->pile = place(28, 30, 136, 104, width, height, left, top);
    l->badge = place(16, 120, m->count < 100 ? 32 : 58, 32, width, height, left, top);
    if (!rows) {
        return;
    }
    l->first = m->first <= m->count - rows ? m->first : m->count - rows;
    l->selected = m->selected >= l->first && m->selected - l->first < rows ? m->selected : l->first;
    l->close = place(152, 120, 32, 32, width, height, left, top);
    l->hint = place(190, 58, 224, 32, width, height, left, top);
    for (size_t i = 0; i < rows; i++) {
        const rot_item *item = &m->items[l->first + i];
        double w = json_number_value(json_object_get(item->record, "width"));
        double h = json_number_value(json_object_get(item->record, "height"));
        int cw = w >= h * 1.6 ? 160 : w < h * 0.84 ? 84 : (int)(w * 100 / h);
        l->cards[i] = place(112 - cw / 2, 172 + (int)i * 114, cw, 100, width, height, left, top);
    }
    actions(l, left);
}

static bool inside(rot_shelf_box b, int x, int y) {
    return x >= b.x && y >= b.y && x < b.x + b.w && y < b.y + b.h;
}

rot_shelf_action rot_shelf_hit(const rot_shelf_layout *l, int x, int y, size_t *index) {
    if (inside(l->close, x, y)) {
        return ROT_SHELF_CLOSE;
    }
    if (inside(l->pile, x, y) || inside(l->badge, x, y) || inside(l->hint, x, y)) {
        return ROT_SHELF_PILE;
    }
    for (size_t i = 0; i < l->rows; i++) {
        if (inside(l->cards[i], x, y)) {
            *index = l->first + i;
            return ROT_SHELF_CARD;
        }
    }
    for (size_t i = 0; i < l->actions; i++) {
        if (inside(l->controls[i].box, x, y)) {
            return l->controls[i].action;
        }
    }
    return ROT_SHELF_NONE;
}
