#include "shelf_layout.h"

#include <string.h>

static int minimum(int a, int b) {
    return a < b ? a : b;
}

static rot_shelf_box place(int x, int y, int w, int h, int width, int height, bool left, bool top) {
    return (rot_shelf_box){.x = left ? x : width - x - w, .y = top ? y : height - y - h, .w = w, .h = h};
}

void rot_shelf_finish(rot_shelf_result *result, bool success, int64_t now) {
    result->width = 0;
    if (result->action == ROT_SHELF_COPY) {
        result->label = success ? "Copied" : "Could not copy";
    } else if (result->action == ROT_SHELF_SAVE) {
        result->label = success ? "Saved" : "Could not save";
        result->width = success ? 0 : 120;
    } else if (result->action == ROT_SHELF_REMOVE && !success) {
        result->label = "Could not remove";
        result->width = 138;
    } else {
        result->label = NULL;
    }
    result->expires = result->label ? now + 1500 : 0;
}

static void actions(rot_shelf_layout *l, bool left, bool snip, const rot_shelf_model *m) {
    rot_shelf_control buttons[] = {
        {.action = ROT_SHELF_START_SCROLL, .label = "Scroll", .box.w = 68},
        {.action = ROT_SHELF_COPY, .label = "Copy picture", .box.w = 115},
        {.action = ROT_SHELF_SAVE, .label = "Save", .box.w = 62},
        {.action = ROT_SHELF_REMOVE, .label = "Remove", .box.w = 80},
    };
    rot_shelf_box card = l->cards[l->selected - l->first];
    int width = m->text ? 110 : 10;
    for (size_t i = snip ? 0 : 1; i < sizeof buttons / sizeof *buttons; i++) {
        const rot_shelf_result *r = m->result;
        if (r && r->label && r->action == buttons[i].action && !strcmp(r->id, m->items[l->selected].id)) {
            buttons[i].label = r->label;
            if (r->width) {
                buttons[i].box.w = r->width;
            }
        }
        width += buttons[i].box.w;
    }
    int x = left ? 204 : l->width - 204 - width;
    int y = card.y + (card.h - 42) / 2;
    l->bar = (rot_shelf_box){.x = x, .y = y, .w = width, .h = 42};
    if (m->terms && *m->terms) {
        l->terms = (rot_shelf_box){.x = x, .y = y + 46, .w = width, .h = 30};
    }
    x += 5;
    if (m->text) {
        l->controls[l->actions++] = (rot_shelf_control){
            .action = ROT_SHELF_TEXT,
            .label = m->text,
            .box = {.x = x, .y = y + 5, .w = 100, .h = 32},
        };
        x += 100;
    }
    for (size_t i = snip ? 0 : 1; i < sizeof buttons / sizeof *buttons; i++) {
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
    l->pile[0] = place(28, 30, 136, 104, width, height, left, top);
    if (m->count > 1) {
        l->pile[1] = place(23, 34, 136, 104, width, height, left, top);
    }
    if (m->count > 2) {
        l->pile[2] = place(35, 38, 136, 104, width, height, left, top);
    }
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
    const char *kind = json_string_value(json_object_get(m->items[l->selected].record, "kind"));
    actions(l, left, kind && !strcmp(kind, "snip"), m);
}

static bool inside(rot_shelf_box b, int x, int y) {
    return x >= b.x && y >= b.y && x < b.x + b.w && y < b.y + b.h;
}

rot_shelf_action rot_shelf_hit(const rot_shelf_layout *l, int x, int y, size_t *index) {
    if (inside(l->close, x, y)) {
        return ROT_SHELF_CLOSE;
    }
    for (size_t i = 0; i < 3; i++) {
        if (inside(l->pile[i], x, y)) {
            return ROT_SHELF_PILE;
        }
    }
    if (inside(l->badge, x, y) || inside(l->hint, x, y)) {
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

bool rot_shelf_button_position(rot_rect region, rot_rect output, rot_rect *out) {
    enum { W = 112, H = 58 };
    int64_t left = output.x, top = output.y, right = left + output.width, bottom = top + output.height;
    if (output.width < W || output.height < H) {
        return false;
    }
    int64_t x = (int64_t)region.x + region.width - W;
    int64_t y = (int64_t)region.y + region.height;
    if (x < left) {
        x = left;
    } else if (x > right - W) {
        x = right - W;
    }
    if (y > bottom - H) {
        y = (int64_t)region.y - H;
        if (y < top) {
            y = bottom - H;
            x = (int64_t)region.x + region.width;
            if (x > right - W) {
                x = (int64_t)region.x - W;
            }
        }
    }
    if (x < left || x > right - W || y < top || y > bottom - H || x > INT32_MAX || y > INT32_MAX) {
        return false;
    }
    *out = (rot_rect){.x = (int32_t)x, .y = (int32_t)y, .width = W, .height = H};
    return true;
}
