#include "shelf_layout.h"

#include <math.h>
#include <string.h>

#include "shelf_settings.h"
#include "shelf_skin.h"
#include "shelf_socket.h"

static int minimum(int a, int b) {
    return a < b ? a : b;
}

rot_shelf_box rot_area(int x, int y, int w, int h) {
    return (rot_shelf_box){.x = x, .y = y, .w = w, .h = h};
}

rot_shelf_box rot_place(const rot_shelf_layout *l, int x, int y, int w, int h) {
    return rot_area(l->left ? x : l->width - x - w, l->top ? y : l->height - y - h, w, h);
}

void rot_shelf_tick(rot_shelf_hint *h, bool open, bool held, int64_t now) {
    if (!open) {
        *h = (rot_shelf_hint){0};
        return;
    }
    if (!h->due && !h->remaining) {
        h->due = now + 4000;
    }
    if (held && h->departure == 0) {
        if (h->due) {
            h->remaining = h->due - now > 1000 ? h->due - now : 1000;
            h->due = h->next = 0;
        }
        return;
    }
    if (h->remaining) {
        h->due = now + h->remaining;
        h->remaining = 0;
    }
    if (now >= h->due) {
        h->departure = now >= h->due + 384 ? 1 : (float)(now - h->due + 1) / 385;
        h->next = h->departure < 1 ? now + 16 : 0;
    } else {
        h->next = h->due;
    }
}

rot_shelf_action rot_shelf_program_icon(const json_t *program) {
    static const char *const names[] = {"sound", "send", "open", "edit", "search"};
    const char *icon = json_string_value(json_object_get(program, "icon"));
    for (int i = 0; icon && i < 5; i++) {
        if (!strcmp(icon, names[i])) {
            return (rot_shelf_action)(ROT_ICON_SOUND + i);
        }
    }
    return ROT_ICON_PLAIN;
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
    } else if (rot_shelf_is_program(result->action) && !success) {
        result->label = "Did not work";
        result->width = 122;
    } else {
        result->label = NULL;
    }
    result->expires = result->label ? now + 1500 : 0;
}

static size_t follow(const rot_shelf_model *old, size_t i, const rot_item *items, size_t count) {
    for (size_t gone = i; i < old->count; i++) {
        for (size_t j = 0; j < count; j++) {
            const char *id = old->items[i].id;
            const char *replaced = json_string_value(json_object_get(items[j].record, "replaces"));
            if (!strcmp(items[j].id, id) || (i == gone && replaced && !strcmp(replaced, id))) {
                return j;
            }
        }
    }
    return ROT_SHELF_NO_ROW;
}

void rot_shelf_follow(rot_shelf_model *m, const rot_item *items, size_t count) {
    size_t selected = follow(m, m->selected, items, count);
    size_t first = follow(m, m->first, items, count);
    if (selected != ROT_SHELF_NO_ROW && m->selected >= m->first) {
        size_t row = m->selected - m->first;
        first = selected > row ? selected - row : 0;
    } else if (!m->first) {
        first = 0;
    }
    m->items = items;
    m->count = count;
    m->selected = selected;
    m->first = first != ROT_SHELF_NO_ROW ? first : count ? count - 1 : 0;
}

static size_t programs(const rot_shelf_model *m, json_t *shown[ROT_ACTIONS_SHOWN]) {
    return m->shown ? rot_actions_shown(m->programs, m->shown->actions_enabled, shown) : 0;
}

/* Room for words that a program chose. East Asian characters take the place of two. */
static int program_width(const json_t *program) {
    int n = 0;
    for (const char *p = json_string_value(json_object_get(program, "name")); *p; p++) {
        n += (*p & 0xc0) == 0x80 ? 0 : (unsigned char)*p > 0xe0 ? 2 : 1;
    }
    return 42 + 8 * n;
}

/* The rows of buttons grow by as much, whether a picture is open or not. */
static int programs_width(const rot_skin *skin, const rot_shelf_model *m) {
    json_t *shown[ROT_ACTIONS_SHOWN];
    int width = 0;
    for (size_t i = programs(m, shown); i-- > 0;) {
        width += skin->bar_height ? program_width(shown[i]) : 50;
    }
    return width;
}

static int add_button(rot_shelf_layout *l, const rot_shelf_model *m, rot_shelf_control c) {
    const rot_shelf_result *r = m->result;
    if (r && r->label && r->action == c.action && !strcmp(r->id, m->items[l->selected].id)) {
        c.label = r->label;
        if (r->width) {
            c.box.w = r->width;
        }
    }
    l->controls[l->actions++] = c;
    return c.box.w;
}

static void actions(rot_shelf_layout *l, const rot_shelf_model *m) {
    const rot_skin *skin = l->skin;
    const rot_item *item = &m->items[l->selected];
    const rot_shelf_control buttons[] = {
        {.action = ROT_SHELF_START_SCROLL, .label = "Scroll", .box.w = 68},
        {.action = ROT_SHELF_TEXT, .label = m->text, .box.w = 108},
        {.action = ROT_SHELF_COPY, .label = "Copy picture", .box.w = 122},
        {.action = ROT_SHELF_SAVE, .label = "Save", .box.w = 62},
        {.action = ROT_SHELF_REMOVE, .label = "Remove", .box.w = 84},
    };
    int total = 0;
    for (size_t i = rot_item_can_scroll(item) ? 0 : 1; i < sizeof buttons / sizeof *buttons; i++) {
        rot_shelf_control c = buttons[i];
        c.icon = c.action;
        c.box.w = skin->widths[i] ? skin->widths[i] : c.box.w;
        total += c.label ? add_button(l, m, c) : 0;
        json_t *shown[ROT_ACTIONS_SHOWN];
        size_t count = c.action == ROT_SHELF_TEXT ? programs(m, shown) : 0;
        for (size_t k = 0; k < count; k++) {
            total += add_button(l, m,
                                (rot_shelf_control){.action = (rot_shelf_action)(ROT_SHELF_PROGRAM + k),
                                                    .icon = rot_shelf_program_icon(shown[k]),
                                                    .label = json_string_value(json_object_get(shown[k], "name")),
                                                    .box.w = program_width(shown[k])});
        }
    }
    if (!skin->bar_height) {
        return;
    }
    rot_shelf_box card = l->cards[l->selected - l->first];
    int pad = skin->inset, width = minimum(total + 2 * pad, l->width - skin->bar - 14);
    l->bar = rot_place(l, skin->bar, 0, width, skin->bar_height);
    l->bar.y = card.y + (card.h - l->bar.h) / 2;
    if (m->terms && *m->terms) {
        int dy = l->top ? l->bar.h + 4 : -34;
        l->terms = rot_area(l->bar.x, l->bar.y + dy, width, 30);
    }
    /* The first action is the one nearest to the picture, whichever side that is. */
    int from = pad, used = 0;
    for (size_t i = 0; i < l->actions; i++) {
        rot_shelf_box *b = &l->controls[i].box;
        used += b->w;
        int end = pad + (width - 2 * pad) * used / total;
        *b = rot_area(l->bar.x + (l->left ? from : width - end), l->bar.y + pad, end - from, l->bar.h - 2 * pad);
        from = end;
    }
}

static rot_shelf_box shape(const rot_item *item, int max_width, int max_height) {
    double w = json_number_value(json_object_get(item->record, "width"));
    double h = json_number_value(json_object_get(item->record, "height"));
    double ratio = w > 0 && h > 0 ? w / h : 1;
    int ch = ratio >= 1 ? 100 : ratio < 0.625 ? 160 : (int)(100 / ratio);
    ch = minimum(ch, max_height);
    int cw = ratio < 0.5 ? 80 : ratio >= 1.6 ? max_width : minimum(max_width, (int)(ratio * ch + 0.5));
    return rot_area(0, 0, cw, ch);
}

rot_shelf_box rot_shelf_outer(const rot_shelf_layout *l, rot_shelf_box b) {
    int x = (int)floorf((float)b.x * l->size), y = (int)floorf((float)b.y * l->size);
    return rot_area(l->origin_x + x, l->origin_y + y, (int)ceilf((float)(b.x + b.w) * l->size) - x,
                    (int)ceilf((float)(b.y + b.h) * l->size) - y);
}

/* How far the rows reach at most, wherever the list is scrolled to. */
static int tallest(const rot_shelf_model *m, const rot_skin *s, int height) {
    int available = height - s->start - s->tail, used = s->start, most = 0;
    for (size_t first = 0, end = 0; first < m->count; first++) {
        for (; end < m->count && end - first < ROT_SHELF_ROWS; end++) {
            int h = shape(&m->items[end], s->card_width, available).h;
            if (used + h + s->tail > height) {
                break;
            }
            used += h + s->gap;
        }
        most = used > most ? used : most;
        used -= shape(&m->items[first], s->card_width, available).h + s->gap;
    }
    return most;
}

/* The surface keeps whole pixels at every size, so the corner stays the origin in both units. */
static int whole(int units, float size) {
    return size == 1 ? units : (units + 19) / 20 * 20;
}

static float choose_size(const char *name, const rot_skin *s, int *width, int *height) {
    float size = !name ? 1 : !strcmp(name, "small") ? .8f : !strcmp(name, "large") ? 1.25f : 1;
    int w = (int)((float)*width / size) / 20 * 20, h = (int)((float)*height / size) / 20 * 20;
    /* A pile that cannot open cannot offer its settings either. */
    if (size == 1 || w < 500 || h < s->start + 100 + s->tail) {
        return 1;
    }
    *width = w;
    *height = h;
    return size;
}

void rot_shelf_arrange(rot_shelf_layout *l, const rot_shelf_model *m, int width, int height, const char *corner) {
    const rot_skin *s = m->skin ? m->skin : &rot_spines;
    *l = (rot_shelf_layout){.skin = s, .left = strstr(corner, "-left") != NULL, .top = !strncmp(corner, "top-", 4)};
    int full_width = width, full_height = height;
    l->size = choose_size(m->size, s, &width, &height);
    size_t first = m->first < m->count ? m->first : 0;
    int used = s->start;
    int available = height - s->start - s->tail;
    while (m->expanded && !m->alone && !m->stop && width >= 500 && available >= 100 && l->rows < ROT_SHELF_ROWS &&
           l->rows < m->count) {
        bool backfill = first + l->rows == m->count;
        size_t i = backfill ? first - 1 : first + l->rows;
        rot_shelf_box b = shape(&m->items[i], s->card_width, available);
        if (used + b.h + s->tail > height) {
            break;
        }
        first -= backfill;
        used += b.h + s->gap;
        l->rows++;
    }
    l->width = l->rows ? s->open + programs_width(s, m) : s->closed;
    l->height = l->rows ? tallest(m, s, height) - s->gap + s->tail : 176;
    l->height = l->rows && m->standing > l->height ? m->standing : l->height;
    l->width = minimum(width, whole(l->width, l->size));
    l->height = minimum(height, whole(l->height, l->size));
    l->surface_width = (int)roundf((float)l->width * l->size);
    l->surface_height = (int)roundf((float)l->height * l->size);
    if (m->settings) {
        rot_shelf_box room = rot_settings_room(m->settings, m);
        int across = minimum(full_width, room.w) - l->surface_width;
        int down = minimum(full_height, room.h) - l->surface_height;
        across = across > 0 ? across : 0;
        down = down > 0 ? down : 0;
        l->surface_width += across;
        l->surface_height += down;
        l->origin_x = l->left ? 0 : across;
        l->origin_y = l->top ? 0 : down;
    }
    l->first = first;
    bool open = !m->settings && m->selected >= first && m->selected - first < l->rows;
    l->selected = open ? m->selected : ROT_SHELF_NO_ROW;
    int y = s->start;
    for (size_t i = 0; i < l->rows; i++) {
        rot_shelf_box b = shape(&m->items[first + i], s->card_width, available);
        /* All end on the side of the actions. */
        l->cards[i] = rot_place(l, s->center + s->card_width / 2 - b.w, y, b.w, b.h);
        y += b.h + s->gap;
    }
    if (l->selected != ROT_SHELF_NO_ROW) {
        actions(l, m);
    }
    s->layout(l, m);
    if (m->alone) {
        memset(l->pile, 0, sizeof l->pile);
        l->badge = l->close = (rot_shelf_box){0};
    }
    if (m->stop && !m->alone && m->count) {
        rot_shelf_box face = l->pile[s->sheet ? 1 : 0];
        int w = minimum(124, l->width - 8), h = s->button_height ? s->button_height : 38;
        l->stop = rot_area(face.x + (face.w - w) / 2, face.y + (face.h - h) / 2, w, h);
        rot_shelf_box n = l->badge;
        if (l->stop.x < n.x + n.w && n.x < l->stop.x + w && l->stop.y < n.y + n.h && n.y < l->stop.y + h) {
            l->stop.y = l->top ? n.y + n.h + 2 : n.y - h - 2;
        }
    }
    if (!l->rows) {
        l->settings = (rot_shelf_box){0};
    } else if (!l->settings.w) {
        l->settings = l->close;
        l->settings.x += l->left ? l->close.w : -l->close.w;
    }
    l->leaving = m->departure > 0;
    if (m->settings) {
        rot_settings_arrange(m->settings, l, m);
    }
    if (!l->rows || m->departure >= 1) {
        l->hint = (rot_shelf_box){0};
    }
}

static rot_shelf_box around(rot_shelf_box a, rot_shelf_box b) {
    if (!a.w || !b.w) {
        return a.w ? a : b;
    }
    int x = minimum(a.x, b.x), y = minimum(a.y, b.y);
    int right = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w;
    int bottom = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
    return rot_area(x, y, right - x, bottom - y);
}

size_t rot_shelf_touched(const rot_shelf_layout *l, rot_shelf_box *out) {
    rot_shelf_box pile = around(l->badge, l->stop), beside = around(l->close, l->settings);
    for (int i = 0; i < 3; i++) {
        pile = around(pile, l->pile[i]);
    }
    rot_shelf_box column = pile;
    for (size_t i = 0; i < l->rows; i++) {
        column = around(column, l->cards[i]);
    }
    if (beside.w) {
        beside = around(beside, pile);
    }
    if (l->hint.w && !l->leaving) {
        beside = around(beside, l->hint);
    }
    rot_shelf_box row = {0};
    if (l->selected != ROT_SHELF_NO_ROW) {
        row = around(l->cards[l->selected - l->first], l->bar);
    }
    rot_shelf_box areas[] = {column, beside, row, l->terms};
    size_t n = 0;
    for (size_t i = 0; i < sizeof areas / sizeof *areas; i++) {
        if (areas[i].w) {
            out[n++] = rot_shelf_outer(l, areas[i]);
        }
    }
    if (l->panel.w) {
        out[n++] = l->panel;
    }
    return n;
}

bool rot_shelf_inside(rot_shelf_box b, int x, int y) {
    return x >= b.x && y >= b.y && x < b.x + b.w && y < b.y + b.h;
}

rot_shelf_action rot_shelf_hit(const rot_shelf_layout *l, int x, int y, size_t *index) {
    if (rot_shelf_inside(l->panel, x, y)) {
        return ROT_SHELF_PANEL;
    }
    x = (int)floorf((float)(x - l->origin_x) / l->size);
    y = (int)floorf((float)(y - l->origin_y) / l->size);
    for (size_t i = 0; l->stop.w && i < 3; i++) {
        if (rot_shelf_inside(l->pile[i], x, y)) {
            return ROT_SHELF_STOP;
        }
    }
    if (rot_shelf_inside(l->stop, x, y)) {
        return ROT_SHELF_STOP;
    }
    if (rot_shelf_inside(l->close, x, y)) {
        return ROT_SHELF_CLOSE;
    }
    if (rot_shelf_inside(l->settings, x, y)) {
        return ROT_SHELF_SETTINGS;
    }
    for (size_t i = 0; i < l->rows; i++) {
        if (rot_shelf_inside(l->cards[i], x, y)) {
            *index = l->first + i;
            return ROT_SHELF_CARD;
        }
    }
    for (size_t i = 0; i < 3; i++) {
        if (rot_shelf_inside(l->pile[i], x, y)) {
            return ROT_SHELF_PILE;
        }
    }
    if (rot_shelf_inside(l->badge, x, y) || (!l->leaving && rot_shelf_inside(l->hint, x, y))) {
        return ROT_SHELF_PILE;
    }
    for (size_t i = 0; i < l->actions; i++) {
        if (rot_shelf_inside(l->controls[i].box, x, y)) {
            return l->controls[i].action;
        }
    }
    return ROT_SHELF_NONE;
}

enum { BUTTON_W = 112, BUTTON_H = 58 };

static bool beside(rot_rect region, rot_rect output, rot_rect *out) {
    enum { W = BUTTON_W, H = BUTTON_H };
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

bool rot_shelf_button_position(rot_rect region, rot_rect output, const char *place, bool over, rot_rect *out) {
    if (output.width < BUTTON_W || output.height < BUTTON_H) {
        return false;
    }
    rot_spot at;
    bool fixed = rot_parse_spot(place, &at);
    if (fixed) {
        *out = (rot_rect){.x = output.x + (int32_t)roundf(at.across * (float)(output.width - BUTTON_W)),
                          .y = output.y + (int32_t)roundf(at.down * (float)(output.height - BUTTON_H)),
                          .width = BUTTON_W,
                          .height = BUTTON_H};
        if (!rot_shelf_intersects(*out, region)) {
            return true;
        }
    }
    rot_rect inside = *out;
    if (beside(region, output, out)) {
        return true;
    }
    if (over && !fixed) {
        int64_t right = (int64_t)region.x + region.width, bottom = (int64_t)region.y + region.height;
        int64_t end = (int64_t)output.x + output.width, foot = (int64_t)output.y + output.height;
        inside = (rot_rect){.x = (int32_t)((right < end ? right : end) - BUTTON_W),
                            .y = (int32_t)((bottom < foot ? bottom : foot) - BUTTON_H),
                            .width = BUTTON_W,
                            .height = BUTTON_H};
    }
    *out = inside;
    return over && inside.x >= output.x && inside.y >= output.y;
}
