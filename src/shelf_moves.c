#include "shelf_moves.h"

#include <math.h>
#include <string.h>

#include "shelf_settings.h"
#include "shelf_skin.h"

enum { STEP_MS = 40 };
static const float first_ms = 12, longest_ms = 50;

static bool shift(float *value, float aim, float near, float ms, float tau) {
    *value = rot_approach(*value, aim, near, ms, tau);
    return *value != aim;
}

static bool fade(float *value, bool on, float ms, float tau) {
    return shift(value, on ? 1 : 0, .02f, ms, tau);
}

static float rise_of(const rot_shelf_layout *l, rot_shelf_box b) {
    return (float)(l->top ? b.y : l->height - b.y - b.h);
}

static size_t find(const rot_shelf_moves *v, const char *id) {
    size_t i = 0;
    while (i < v->rows && strcmp(v->cards[i].id, id)) {
        i++;
    }
    return i;
}

static bool move_rows(rot_shelf_moves *v, const rot_shelf_layout *l, const rot_shelf_model *m, float ms) {
    rot_shelf_moves was = *v;
    const rot_shelf_result *r = m->result;
    /* The rows that stay show how far the list was moved, and the new ones come along. */
    float along = 0;
    for (size_t i = 0; i < l->rows; i++) {
        size_t old = find(&was, m->items[l->first + i].id);
        if (old < was.rows) {
            along = was.cards[old].rise - rise_of(l, l->cards[i]);
            break;
        }
    }
    bool moving = false;
    float pile = rise_of(l, l->pile[0]);
    v->rows = l->rows;
    for (size_t i = 0; i < l->rows; i++) {
        const char *id = m->items[l->first + i].id;
        size_t old = find(&was, id);
        float aim = rise_of(l, l->cards[i]);
        memmove(v->cards[i].id, id, sizeof v->cards[i].id);
        if (old < was.rows) {
            v->cards[i].rise = was.cards[old].rise;
            v->cards[i].show = was.cards[old].show;
        } else {
            v->cards[i].rise = l->skin->sheet                 ? aim + (was.rows ? along : 0)
                               : !was.rows || !(l->first + i) ? pile
                                                              : aim + along;
            v->cards[i].show = 0;
        }
        bool going = r && r->action == ROT_SHELF_REMOVE && !r->label && !strcmp(r->id, id);
        bool stays = l->skin->sheet || !v->folding;
        moving |= shift(&v->cards[i].rise, stays ? aim : pile, .5f, ms, 42);
        moving |= shift(&v->cards[i].show, !stays ? 0 : going ? .35f : 1, .02f, ms, v->folding ? 45 : 34);
    }
    return moving;
}

static bool move_bar(rot_shelf_moves *v, const rot_shelf_layout *l, const rot_shelf_model *m, float ms) {
    const rot_shelf_result *r = m->result;
    const char *id = l->selected != ROT_SHELF_NO_ROW ? m->items[l->selected].id : "";
    bool moving = false;
    if (!l->actions) {
        v->bar = 0;
        *v->over = 0;
    } else {
        rot_shelf_box row = l->bar.h ? l->bar : l->cards[l->selected - l->first];
        float aim = rise_of(l, row);
        v->bar_rise = *v->over ? v->bar_rise : aim;
        memmove(v->over, id, sizeof v->over);
        moving = fade(&v->bar, true, ms, 34);
        moving |= shift(&v->bar_rise, aim, .5f, ms, 30);
    }
    for (int i = 0; i <= ROT_SHELF_LAST_PROGRAM; i++) {
        bool told = r && r->label && r->action == (rot_shelf_action)i && !strcmp(r->id, id);
        bool on = m->hover == (rot_shelf_action)i || told;
        moving |= fade(&v->glow[i], on, ms, on ? 22 : 55);
    }
    return moving;
}

static void middle_of(const rot_shelf_layout *l, int *x, int *y) {
    int half_x = (int)((float)l->skin->center * l->size), half_y = (int)((float)l->skin->middle * l->size);
    *x = l->left ? l->corner_x + half_x : l->corner_x - half_x;
    *y = l->top ? l->corner_y + half_y : l->corner_y - half_y;
}

/* Each picture goes after the one before it, so a fast pile draws a long trail and a slow one none. */
static bool move_trail(rot_shelf_moves *v, const rot_shelf_layout *l, const rot_shelf_model *m, float ms) {
    if (!m->carried) {
        v->carried = v->trailing = false;
        return false;
    }
    int x, y;
    middle_of(l, &x, &y);
    x += m->desk_x;
    y += m->desk_y;
    if (!v->carried || m->still) {
        memset(v->trail, 0, sizeof v->trail);
        v->trail_x = x;
        v->trail_y = y;
        v->carried = true;
    }
    const float moved[2] = {(float)(v->trail_x - x), (float)(v->trail_y - y)};
    v->trail_x = x;
    v->trail_y = y;
    v->trailing = false;
    for (size_t i = 0; i < ROT_TRAIL; i++) {
        for (int axis = 0; axis < 2; axis++) {
            v->trail[i][axis] += moved[axis];
            shift(&v->trail[i][axis], i ? v->trail[i - 1][axis] : 0, .5f, ms, 24);
            v->trailing |= v->trail[i][axis] != 0;
        }
    }
    return v->trailing;
}

/* A pile that passes the middle of the screen hangs at the other side, and every part of it glides there. */
static bool move_sides(rot_shelf_moves *v, const rot_shelf_layout *l, const rot_shelf_model *m, float ms) {
    if (!v->sided || m->still || (!m->carried && !m->settings)) {
        v->turn[0] = v->turn[1] = 0;
    } else {
        v->turn[0] = l->left != v->left ? 1 - v->turn[0] : v->turn[0];
        v->turn[1] = l->top != v->top ? 1 - v->turn[1] : v->turn[1];
    }
    v->left = l->left;
    v->top = l->top;
    v->sided = true;
    v->turning = shift(&v->turn[0], 0, .01f, ms, 55);
    v->turning |= shift(&v->turn[1], 0, .01f, ms, 55);
    return v->turning;
}

/* A place that was chosen is reached in a glide, and one that is dragged at once. */
static bool move_home(rot_shelf_moves *v, const rot_shelf_layout *l, const rot_shelf_model *m, float ms) {
    if (!m->settings) {
        v->homed = false;
        v->slide_x = v->slide_y = 0;
        return false;
    }
    const rot_shelf_settings *st = m->settings;
    int x, y;
    middle_of(l, &x, &y);
    if (st->carried || st->pressed.kind == ROT_PART_MAP) {
        v->slide_x = v->slide_y = 0;
    } else if (v->homed) {
        v->slide_x += (float)(v->home_x - x);
        v->slide_y += (float)(v->home_y - y);
    }
    v->home_x = x;
    v->home_y = y;
    v->homed = true;
    bool moving = shift(&v->slide_x, 0, .5f, ms, 50);
    return shift(&v->slide_y, 0, .5f, ms, 50) || moving;
}

/* Everything that a movement can pass over, so that a capture there asks the pile to step aside. */
static rot_shelf_box reach(const rot_shelf_moves *v, const rot_shelf_layout *l) {
    rot_shelf_box boxes[ROT_SHELF_BOXES];
    size_t n = rot_shelf_boxes(l, boxes);
    int left = l->surface_width, top = l->surface_height, right = 0, bottom = 0, pad = rot_shelf_reach(l) + 40;
    for (size_t i = 0; i < n; i++) {
        rot_shelf_box b = boxes[i];
        left = b.x < left ? b.x : left;
        top = b.y < top ? b.y : top;
        right = b.x + b.w > right ? b.x + b.w : right;
        bottom = b.y + b.h > bottom ? b.y + b.h : bottom;
    }
    for (size_t i = 0; i < l->rows; i++) {
        int y = l->cards[i].y + (int)rot_shelf_card_drift(v, l, i);
        top = y < top ? y : top;
        bottom = y + l->cards[i].h > bottom ? y + l->cards[i].h : bottom;
    }
    left += (int)fminf(0, v->slide_x);
    right += (int)fmaxf(0, v->slide_x);
    top += (int)fminf(0, v->slide_y);
    bottom += (int)fmaxf(0, v->slide_y);
    const float *last = v->trail[ROT_TRAIL - 1];
    if (v->trailing) {
        left += (int)fminf(0, last[0]);
        right += (int)fmaxf(0, last[0]);
        top += (int)fminf(0, last[1]);
        bottom += (int)fmaxf(0, last[1]);
    }
    if (v->turning) { /* The widest part that changes sides is a pile of spines. */
        pad += (int)(48 * l->size);
    }
    left = left > pad ? left - pad : 0;
    top = top > pad ? top - pad : 0;
    right = right + pad < l->surface_width ? right + pad : l->surface_width;
    bottom = bottom + pad < l->surface_height ? bottom + pad : l->surface_height;
    return rot_area(left, top, right - left, bottom - top);
}

void rot_shelf_move(rot_shelf_moves *v, rot_shelf_layout *l, const rot_shelf_model *m, int64_t now) {
    /* A picture that is being read carries a light, which needs no more than 30 frames a second. */
    bool reading = m->reading && !m->still && now < m->reading_since + 10000;
    bool stepped = l->skin->stepped;
    float ms = m->still ? 1e6f : first_ms;
    if (v->last && !m->still) {
        int64_t gone = now - v->last;
        if (stepped && gone < STEP_MS) {
            /* Rows can still change between two steps. */
            move_rows(v, l, m, 0);
            move_bar(v, l, m, 0);
            move_home(v, l, m, 0);
            move_trail(v, l, m, 0);
            move_sides(v, l, m, 0);
            l->travel = reach(v, l);
            return;
        }
        ms = fminf(longest_ms, (float)gone);
    }
    const char *newest = m->count ? m->items[0].id : "";
    if (*newest && strcmp(newest, v->newest)) {
        v->land = *v->newest || !m->expanded ? 0 : 1;
    }
    memmove(v->newest, newest, *newest ? sizeof v->newest : 1);
    bool moving = fade(&v->whole, !v->leaving, ms, 45);
    moving |= fade(&v->open, l->rows && !v->folding, ms, 45);
    moving |= fade(&v->land, true, ms, 50);
    moving |= fade(&v->panel, m->settings && !v->closing, ms, v->closing ? 28 : 42);
    moving |= m->settings && fade(&v->near, true, ms, 25);
    moving |= m->settings && rot_settings_glide(m->settings, m->shown, ms);
    moving |= move_rows(v, l, m, ms);
    moving |= move_bar(v, l, m, ms);
    moving |= move_home(v, l, m, ms);
    moving |= move_trail(v, l, m, ms);
    moving |= move_sides(v, l, m, ms);
    v->last = moving ? now : 0;
    v->paced = stepped || !moving;
    v->next = moving ? now + (stepped ? STEP_MS : 16) : reading ? now + 33 : 0;
    l->travel = moving ? reach(v, l) : (rot_shelf_box){0};
}

float rot_shelf_card_drift(const rot_shelf_moves *v, const rot_shelf_layout *l, size_t row) {
    float d = v->cards[row].rise - rise_of(l, l->cards[row]);
    return l->top ? d : -d;
}

float rot_shelf_turn(const rot_shelf_moves *v, const rot_shelf_layout *l, rot_shelf_box b, int axis) {
    int middle = axis      ? l->top ? l->skin->middle : l->height - l->skin->middle
                 : l->left ? l->skin->center
                           : l->width - l->skin->center;
    return (float)(axis ? 2 * (middle - b.y) - b.h : 2 * (middle - b.x) - b.w) * v->turn[axis];
}

float rot_shelf_bar_drift(const rot_shelf_moves *v, const rot_shelf_layout *l) {
    if (!l->actions) {
        return 0;
    }
    float d = v->bar_rise - rise_of(l, l->bar.h ? l->bar : l->cards[l->selected - l->first]);
    return l->top ? d : -d;
}
