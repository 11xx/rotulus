#include "shelf_skin.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "shelf_colour.h"
#include "shelf_fonts.h"

static rot_shelf_box beside(rot_shelf_box b, bool left, int offset, int w) {
    return rot_area(left ? b.x + b.w + offset : b.x - offset - w, b.y, w, b.h);
}

static bool find(const rot_shelf_layout *l, rot_shelf_action action, size_t *out) {
    for (size_t i = 0; i < l->actions; i++) {
        if (l->controls[i].action == action) {
            *out = i;
            return true;
        }
    }
    return false;
}

/* The stripe under the pointer comes first: a wide neighbour would cover the place that a press reaches. */
static size_t focus(const rot_shelf_layout *l, const rot_shelf_model *m) {
    const rot_shelf_result *r = m->result;
    rot_shelf_action report = m->text_reporting ? ROT_SHELF_TEXT : ROT_SHELF_NONE;
    if (r && r->label && !strcmp(r->id, m->items[l->selected].id)) {
        report = r->action;
    }
    size_t i = 0;
    return find(l, m->hover, &i) || find(l, report, &i) ? i : 0;
}

static void accordion(rot_shelf_layout *l, const rot_shelf_model *m) {
    rot_shelf_box b = l->cards[l->selected - l->first];
    int n = (int)l->actions, room = l->left ? l->width - b.x - b.w : b.x;
    int zone = room < 50 * n ? room / n : 50, total = zone * n;
    l->bar = beside(b, l->left, 0, total);
    if (m->terms && *m->terms) {
        /* Clear of the neighbouring cards, whose stripes reach further out. */
        enum { INSET = 12 };
        l->terms = beside(b, l->left, INSET, total - INSET < 170 ? 170 : total - INSET);
        l->terms.y += b.h;
        l->terms.h = 24;
    }
    l->wide = focus(l, m);
    rot_shelf_motion empty = {0};
    rot_shelf_motion *motion = m->motion ? m->motion : &empty;
    bool animated = m->moves && !m->still;
    if (motion->actions != l->actions) {
        /* The stripes come out of the one that a closed picture has. */
        *motion = (rot_shelf_motion){
            .actions = l->actions, .wide = l->wide, .start = m->now - (animated ? 0 : 112), .opening = animated};
        for (int i = 0; i < n; i++) {
            motion->origin[i] = 12 * (i + 1) / n;
        }
    } else if (motion->wide != l->wide) {
        memcpy(motion->origin, motion->edge, sizeof motion->edge);
        motion->wide = l->wide;
        motion->start = m->still ? m->now - 112 : m->now;
    }
    int64_t elapsed = m->now - motion->start;
    motion->next = elapsed < 112 ? m->now + (elapsed > 96 ? 112 - elapsed : 16) : 0;
    motion->opening &= motion->next != 0;
    int x = 0;
    for (size_t i = 0; i < l->actions; i++) {
        int far = (int)(i + 1) * zone;
        int end = i < l->wide ? (int)(i + 1) * 31 : total - (int)(l->actions - i - 1) * 31;
        if (motion->next) {
            end += (motion->origin[i] - end) * (112 - (int)elapsed) / 112;
            /* Even a reversal mid-glide must expose the entire pointed zone. */
            if (!motion->opening && (i < l->wide ? end > far : end < far)) {
                end = far;
            }
        }
        motion->edge[i] = end;
        l->controls[i].box = beside(b, l->left, far - zone, zone);
        l->controls[i].stripe = beside(b, l->left, x, end - x);
        x = end;
    }
}

static void layout(rot_shelf_layout *l, const rot_shelf_model *m) {
    int stripes = 12 * (int)(m->count < 4 ? m->count : 4);
    int w = l->width < 198 ? l->width - 48 : 150;
    int x = l->width < 225 ? l->width - w - 48 : 27;
    l->pile[0] = rot_place(l, x, 24, w, 100);
    l->pile[1] = rot_place(l, x + w, 24, stripes, 100);
    l->badge = rot_place(l, x, 24, m->count < 10 ? 32 : m->count < 100 ? 40 : 58, 34);
    if (!l->actions && m->motion) {
        *m->motion = (rot_shelf_motion){0};
    }
    if (!l->rows) {
        return;
    }
    l->close = rot_place(l, x + w + stripes, 64, 30, 30);
    l->settings = rot_place(l, x + w + stripes, 94, 30, 30);
    l->hint = rot_place(l, x + w + stripes, 24, 152, 30);
    for (size_t i = 0; i < l->rows; i++) {
        /* The stripe stands on the side of the actions, where all pictures end. */
        rot_shelf_box *b = &l->cards[i];
        b->x = l->left ? x + w - b->w : l->width - x - w;
        if (l->first + i != l->selected) {
            b->w += 12;
            b->x -= l->left ? 0 : 12;
        }
    }
    if (l->actions) {
        accordion(l, m);
    }
}

static void stroke(rot_canvas *c, int x, int y, int w, int h, int angle, uint32_t ink) {
    rot_shelf_box box = rot_area(x - w / 2, y - h / 2, w, h);
    if (angle) {
        umber_command *turn = rot_put(c, box, UMBER_TURN, 0, 0);
        turn->p[0] = (float)angle;
        turn->ref = 1;
    }
    rot_put(c, box, UMBER_FILL, ink, 1);
}

static void program_icon(rot_canvas *c, rot_shelf_action action, int x, int y, uint32_t ink) {
    switch (action) {
    case ROT_ICON_SOUND:
        stroke(c, x - 5, y, 4, 6, 0, ink);
        stroke(c, x - 2, y - 4, 7, 2, -45, ink);
        stroke(c, x - 2, y + 4, 7, 2, 45, ink);
        stroke(c, x + 1, y, 2, 14, 0, ink);
        stroke(c, x + 4, y, 2, 4, 0, ink);
        stroke(c, x + 7, y, 2, 10, 0, ink);
        break;
    case ROT_ICON_SEND:
        stroke(c, x, y, 12, 2, 0, ink);
        stroke(c, x + 3, y - 2, 8, 2, 45, ink);
        stroke(c, x + 3, y + 2, 8, 2, -45, ink);
        break;
    case ROT_ICON_OPEN:
        stroke(c, x, y, 14, 2, -45, ink);
        stroke(c, x + 1, y - 5, 8, 2, 0, ink);
        stroke(c, x + 5, y - 1, 2, 8, 0, ink);
        break;
    case ROT_ICON_EDIT:
        stroke(c, x + 1, y - 2, 12, 4, -45, ink);
        stroke(c, x, y + 6, 14, 2, 0, ink);
        break;
    case ROT_ICON_SEARCH:
        rot_put(c, rot_area(x - 6, y - 6, 10, 10), UMBER_BORDER, ink, 5)->p[0] = 2 * c->scale;
        stroke(c, x + 4, y + 4, 7, 2, 45, ink);
        break;
    default:
        for (int i = 0; i < 4; i++) {
            stroke(c, x + (i % 2 ? 4 : -3), y + (i > 1 ? 4 : -3), 5, 5, 0, ink);
        }
    }
}

/* Seven rows of seven large pixels, the first pixel in the highest bit. */
static const uint8_t *coarse_icon(rot_shelf_action action) {
    static const uint8_t scroll[] = {0x08, 0x08, 0x08, 0x49, 0x2a, 0x1c, 0x08};
    static const uint8_t text[] = {0x7f, 0x49, 0x08, 0x08, 0x08, 0x08, 0x1c};
    static const uint8_t copy[] = {0x7c, 0x44, 0x5f, 0x51, 0x71, 0x11, 0x1f};
    static const uint8_t save[] = {0x08, 0x08, 0x2a, 0x1c, 0x08, 0x41, 0x7f};
    static const uint8_t cross[] = {0x41, 0x22, 0x14, 0x08, 0x14, 0x22, 0x41};
    static const uint8_t plain[] = {0x63, 0x63, 0x00, 0x00, 0x00, 0x63, 0x63};
    static const uint8_t sound[] = {0x08, 0x1a, 0x79, 0x79, 0x79, 0x1a, 0x08};
    static const uint8_t send[] = {0x08, 0x04, 0x02, 0x7f, 0x02, 0x04, 0x08};
    static const uint8_t out[] = {0x1f, 0x03, 0x05, 0x09, 0x10, 0x20, 0x40};
    static const uint8_t edit[] = {0x02, 0x07, 0x0e, 0x1c, 0x38, 0x70, 0x60};
    static const uint8_t stop[] = {0x00, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x00};
    static const uint8_t search[] = {0x38, 0x44, 0x44, 0x44, 0x38, 0x06, 0x03};
    switch (action) {
    case ROT_SHELF_START_SCROLL:
        return scroll;
    case ROT_SHELF_TEXT:
        return text;
    case ROT_SHELF_COPY:
        return copy;
    case ROT_SHELF_SAVE:
        return save;
    case ROT_SHELF_STOP:
        return stop;
    case ROT_ICON_PLAIN:
        return plain;
    case ROT_ICON_SOUND:
        return sound;
    case ROT_ICON_SEND:
        return send;
    case ROT_ICON_OPEN:
        return out;
    case ROT_ICON_EDIT:
        return edit;
    case ROT_ICON_SEARCH:
        return search;
    default:
        return cross;
    }
}

/* Neighbouring pixels of a row are one command. */
static void draw_coarse(rot_canvas *c, const uint8_t *rows, int x, int y, uint32_t ink) {
    for (int row = 0; row < 7; row++) {
        for (int from = 0, to; from < 7; from = to + 1) {
            for (to = from; to < 7 && rows[row] >> (6 - to) & 1; to++) {
            }
            if (to > from) {
                rot_put(c, rot_area(x - 7 + 2 * from, y - 7 + 2 * row, 2 * (to - from), 2), UMBER_FILL, ink, 0);
            }
        }
    }
}

void rot_icon(rot_canvas *c, rot_shelf_action action, int x, int y, uint32_t ink) {
    if (c->l->skin->coarse) {
        draw_coarse(c, coarse_icon(action), x, y, ink);
    } else if (action == ROT_SHELF_COPY) {
        rot_put(c, rot_area(x - 3, y - 3, 10, 10), UMBER_BORDER, ink, 1)->p[0] = 2 * c->scale;
        stroke(c, x - 2, y - 6, 10, 2, 0, ink);
        stroke(c, x - 6, y - 2, 2, 10, 0, ink);
    } else if (action == ROT_SHELF_TEXT) {
        stroke(c, x, y, 2, 12, 0, ink);
        stroke(c, x, y - 5, 12, 2, 0, ink);
        stroke(c, x, y + 5, 6, 2, 0, ink);
        for (int i = -5; i <= 5; i += 10) {
            stroke(c, x + i, y - 4, 2, 4, 0, ink);
        }
    } else if (action == ROT_SHELF_START_SCROLL || action == ROT_SHELF_SAVE) {
        bool save = action == ROT_SHELF_SAVE;
        stroke(c, x, y - 1, 2, save ? 8 : 12, 0, ink);
        for (int i = -1; i <= 1; i += 2) {
            stroke(c, x + 2 * i, y + (save ? 1 : 3), 8, 2, -45 * i, ink);
        }
        if (save) {
            stroke(c, x, y + 6, 14, 2, 0, ink);
        }
    } else if (action == ROT_SHELF_STOP) {
        rot_put(c, rot_area(x - 5, y - 5, 10, 10), UMBER_FILL, ink, 2);
    } else if (action >= ROT_ICON_PLAIN) {
        program_icon(c, action, x, y, ink);
    } else {
        stroke(c, x, y, 14, 2, 45, ink);
        stroke(c, x, y, 14, 2, -45, ink);
    }
}

static void stripes(rot_canvas *c, uint32_t colour) {
    const rot_shelf_layout *l = c->l;
    for (size_t i = 0; i < l->actions; i++) {
        rot_shelf_control a = l->controls[i];
        rot_shelf_box b = a.stripe;
        uint32_t shade = rot_stripe_shade(colour, i);
        uint32_t ink = rot_paint(rot_stripe_ink(shade));
        rot_put(c, b, UMBER_FILL, rot_paint(shade), 0);
        b.y += c->m->pressed == a.action ? 2 : 0;
        if (i == l->wide) {
            rot_icon(c, a.icon, b.x + 19, b.y + 21, ink);
            rot_label(c, rot_area(b.x + 8, b.y + b.h - 40, b.w - 16, 32), a.label, 21, 600, 0, ink);
            umber_command *word = &c->commands[c->count - 1];
            word->x = fminf(word->x, roundf((float)(b.x + 14) * c->scale));
        } else {
            rot_icon(c, a.icon, b.x + b.w / 2, b.y + b.h - 24, ink);
        }
    }
}

static uint32_t dye(rot_canvas *c, size_t i, uint32_t newer) {
    uint32_t rgb = c->m->colour_rgba;
    if (rgb) {
        rgb = rot_derived(rgb >> 8, i);
    } else {
        const rot_shelf_thumb *thumb = rot_shelf_image(c->images, c->cpu, &c->m->items[i]);
        rgb = thumb ? thumb->colour : ROT_SLATE;
    }
    return i ? rot_distinct(rgb, newer) : rgb;
}

static void lit(rot_canvas *c, rot_shelf_box b, rot_shelf_action action) {
    float glow = rot_glow(c, action);
    if (glow > 0) {
        rot_put(c, b, UMBER_FILL, rot_mix(0xffffffU, 0x38ffffffU, glow), 0);
    }
}

static void rows(rot_canvas *c, const uint32_t *colours) {
    const rot_shelf_layout *l = c->l;
    uint32_t rgb = colours[3];
    for (size_t i = 0; i < l->rows; i++) {
        size_t index = l->first + i;
        rgb = index < 4 ? colours[index] : dye(c, index, rgb);
        rot_carry_row(c, i);
        rot_shelf_box b = l->cards[i];
        if (index == l->selected) {
            stripes(c, rgb);
        } else {
            b.w -= 12;
            b.x += l->left ? 0 : 12;
            rot_put(c, beside(b, l->left, 0, 12), UMBER_FILL, rot_paint(rgb), 0);
        }
        rot_draw_picture(c, index, b, 0, false);
        rot_sheen(c, index, b, 0);
    }
    rot_carry_none(c);
}

static void draw(rot_canvas *c) {
    const rot_shelf_layout *l = c->l;
    uint32_t colours[ROT_TRAIL + 1] = {0};
    uint32_t rgb = 0;
    size_t count = rot_sheets(c, 4);
    for (size_t i = 0; i < count; i++) {
        rgb = dye(c, i, rgb);
        colours[i] = rgb;
    }
    rows(c, colours);
    /* A picture that is behind the others has a spine as thick as all in front of it, so that no gap shows. */
    for (size_t i = count; i-- > 0;) {
        rot_carry_sheet(c, i);
        if (i && c->m->moves && c->m->moves->trailing) {
            rot_draw_picture(c, i, l->pile[0], 0, false);
        } else {
            rot_carry_none(c);
        }
        rot_shelf_box spine = beside(l->pile[0], l->left, 0, 12 * (i < 3 ? (int)i + 1 : 4));
        rot_turn(c, spine);
        rot_put(c, spine, UMBER_FILL, rot_paint(colours[i]), 0);
    }
    rot_carry_newest(c);
    rot_draw_picture(c, 0, l->pile[0], 0, false);
    rot_carry_none(c);
    rot_turn(c, l->badge);
    rot_put(c, l->badge, UMBER_FILL, rot_paint(ROT_COAL), 0);
    rot_label(c, l->badge, c->number, 27, 700, 0, UINT32_MAX);
    if (!l->rows) {
        return;
    }
    rot_carry_open(c);
    rot_put(c, l->close, UMBER_FILL, rot_paint(ROT_COAL), 0);
    lit(c, l->close, ROT_SHELF_CLOSE);
    rot_icon(c, ROT_SHELF_CLOSE, l->close.x + 15, l->close.y + 15, UINT32_MAX);
    if (l->terms.w) {
        rot_carry_bar(c);
        rot_put(c, l->terms, UMBER_FILL, rot_paint(ROT_COAL), 0);
        rot_label(c, l->terms, c->m->terms, 16, 600, 0, UINT32_MAX);
        rot_carry_none(c);
    }
}

static void caption(rot_canvas *c, float progress) {
    rot_shelf_box b = c->l->hint;
    int folded = (int)roundf((float)b.w * progress);
    int left = b.x + (c->l->left ? 0 : folded);
    c->clip[0] = (int)roundf((float)left * c->scale);
    c->clip[2] = (int)roundf((float)(left + b.w - folded) * c->scale) - c->clip[0];
    c->clip[3] = (int)roundf((float)c->l->height * c->scale);
    snprintf(c->hint, sizeof c->hint, c->m->count == 1 ? "Drag to take this picture" : "Drag to take all %s",
             c->number);
    rot_put(c, b, UMBER_FILL, rot_paint(ROT_COAL), 0)->clip = 1;
    rot_label(c, b, c->hint, 18, 600, 0, UINT32_MAX);
    c->commands[c->count - 1].clip = 1;
}

static void button(rot_canvas *c, rot_shelf_box b, rot_shelf_action action, const char *text) {
    uint32_t ink = rot_paint(rot_stripe_ink(c->colour));
    rot_put(c, b, UMBER_FILL, rot_paint(c->colour), 0);
    lit(c, b, action);
    rot_worded(c, b, action, text, (rot_type){.px = 21, .weight = 600}, ink);
}

static void sample(rot_canvas *c, rot_shelf_box b) {
    static const uint32_t dyes[] = {0xb1392b, 0xef895c, 0x7fb03f, 0x2f7fae};
    for (int i = 0; i < 4; i++) {
        rot_put(c, rot_area(b.x + 5 * i, b.y, 5, b.h), UMBER_FILL, rot_paint(dyes[i]), 0);
    }
    rot_put(c, rot_area(b.x + 20, b.y, b.w - 20, b.h), UMBER_FILL, UINT32_MAX, 0);
    rot_put(c, rot_area(b.x + b.w - 11, b.y + b.h - 11, 11, 11), UMBER_FILL, rot_paint(ROT_COAL), 0);
    rot_put(c, b, UMBER_BORDER, 0x40000000U, 0)->p[0] = c->scale;
}

const rot_skin rot_spines = {
    .name = "spines",
    .dyed = true,
    .card = {.paper = ROT_COAL,
             .ink = 0xffffff,
             .quiet = 0xa9b1bd,
             .field = 0x2d323b,
             .warning = 0xffb27a,
             .text = 18,
             .weight = 600},
    .sample = sample,
    .faces = {{.data = fonts_BarlowCondensed_SemiBold_ttf,
               .size = sizeof fonts_BarlowCondensed_SemiBold_ttf,
               .weight = 600},
              {.data = fonts_BarlowCondensed_Bold_ttf, .size = sizeof fonts_BarlowCondensed_Bold_ttf, .weight = 700}},
    .fonts = 2,
    .button_height = 34,
    .closed = 225,
    .open = 440,
    .start = 150,
    .gap = 18,
    .card_width = 150,
    .center = 102,
    .middle = 74,
    .tail = 26,
    .layout = layout,
    .draw = draw,
    .button = button,
    .caption = caption,
};
