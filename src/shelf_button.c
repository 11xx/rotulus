#include "shelf_button.h"

#include <limits.h>
#include <math.h>
#include <string.h>

#include "cli_opts.h"
#include "shelf_draw.h"
#include "shelf_layout.h"
#include "shelf_moves.h"

void rot_shelf_button_update(rot_shelf_button *button, const rot_item *item, bool snip) {
    if (button->role != ROT_BUTTON_SCROLL) {
        return;
    }
    if (!item || strcmp(button->id, item->id)) {
        button->expires = button->colour_due = 0;
        button->colour = 0;
        rot_ground_reset(&button->ground);
        button->pressed = false;
    }
    if (snip && item && rot_item_can_scroll(item) &&
        rot_cli_parse_geometry(rot_item_string(item, "geometry"), &button->region)) {
        memcpy(button->id, item->id, sizeof item->id);
        button->expires = rot_shelf_now() + 5000;
    }
}

static bool same_region(rot_rect a, rot_rect b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

void rot_shelf_button_follow(rot_shelf_button *b, rot_shelf_run run, uint32_t colour_rgba) {
    if (run.on && (b->role == ROT_BUTTON_SCROLL || !same_region(b->region, run.region))) {
        if (!same_region(b->region, run.region)) {
            rot_ground_reset(&b->ground);
        }
        b->role = ROT_BUTTON_STOP;
        b->region = run.region;
        b->over_region = run.beneath;
        b->expires = INT64_MAX;
        b->colour = colour_rgba | 255;
        b->colour_due = 0;
        b->pressed = false;
        b->changed = true;
    } else if (!run.on && b->role != ROT_BUTTON_SCROLL) {
        b->role = ROT_BUTTON_SCROLL;
        b->expires = 0;
        b->colour = 0;
        b->over_region = b->pressed = false;
    }
}

bool rot_shelf_output_of(ush_layer *host, rot_rect r, const char *names, ush_layer_output_info *out) {
    uint64_t best = 0;
    bool found = false;
    for (size_t i = 0; i < ush_layer_output_count(host); i++) {
        ush_layer_output_info o;
        if (!ush_layer_output_info_at(host, i, &o) || o.logical_w < 196 || o.logical_h < 176 || o.logical_w > INT_MAX ||
            o.logical_h > INT_MAX) {
            continue;
        }
        int64_t x = (int64_t)r.x - o.logical_x, y = (int64_t)r.y - o.logical_y;
        int64_t w = (x + r.width < o.logical_w ? x + r.width : o.logical_w) - (x > 0 ? x : 0);
        int64_t h = (y + r.height < o.logical_h ? y + r.height : o.logical_h) - (y > 0 ? y : 0);
        uint64_t area = w > 0 && h > 0 ? (uint64_t)w * (uint64_t)h : 0;
        size_t len = strlen(o.name);
        if (len && !strncmp(names, o.name, len) && names[len] == '@' && !area) {
            area = 1;
        }
        if (!found || area > best) {
            best = area;
            *out = o;
            found = true;
        }
    }
    return found;
}

static rot_rect bounds_of(const ush_layer_output_info *o) {
    return (rot_rect){.x = o->logical_x, .y = o->logical_y, .width = o->logical_w, .height = o->logical_h};
}

/* On the output of the region if there is room, and else on another one. */
static bool choose(const rot_shelf_button *b, ush_layer *host, const char *place, ush_layer_output_info *output,
                   rot_rect *position) {
    if (rot_shelf_output_of(host, b->region, "", output) &&
        rot_shelf_button_position(b->region, bounds_of(output), place, b->over_region, position)) {
        return true;
    }
    for (size_t i = 0; i < ush_layer_output_count(host); i++) {
        if (ush_layer_output_info_at(host, i, output) &&
            rot_shelf_button_position(b->region, bounds_of(output), place, false, position)) {
            return true;
        }
    }
    return false;
}

bool rot_shelf_button_show(rot_shelf_button *button, rot_shelf_layer *layer, const rot_shelf_bus *bus,
                           const char *place) {
    rot_shelf_view *v = &button->view;
    if (rot_shelf_now() >= button->expires) {
        button->expires = 0;
        return false;
    }
    ush_layer_output_info output;
    rot_rect position;
    if (!choose(button, layer->host, place, &output, &position)) {
        return false;
    }
    if (rot_shelf_covered(bus, position)) {
        return false;
    }
    int x = position.x - output.logical_x, y = position.y - output.logical_y;
    /* Each button has one fixed location. A moving surface can cross an unrelated crop. */
    if (v->target.surface && (v->skin != layer->skin || strcmp(v->output.name, output.name) || v->left != x ||
                              v->top != y || ush_layer_surface_is_closed(v->target.surface))) {
        if (v->drawn && !ush_layer_surface_is_closed(v->target.surface)) {
            rot_shelf_clear(layer, &v, 1, bus); /* waits only for a capture that asks for a clean screen */
        }
        rot_shelf_view_close(v);
    }
    if (!v->target.surface) {
        ush_layer_rect rect = {.x = x, .y = y, .width = (int)position.width, .height = (int)position.height};
        if (!rot_shelf_view_open(layer, v, &output, rect, "rotulus-scroll-button")) {
            rot_shelf_view_close(v);
            button->expires = 0;
            return false;
        }
    }
    return true;
}

void rot_shelf_button_move(rot_shelf_button *b, bool still, int64_t now) {
    enum { GOING_MS = 170 };
    if (!b->view.drawn) {
        b->over = false;
        b->show = b->glow = 0;
        b->last = 0;
    } else if (!rot_shelf_used(&b->view) && b->last && now < b->next) {
        return;
    }
    bool going = !still && now >= b->expires - GOING_MS;
    float show = b->show, glow = b->glow, ms = still ? 1e6f : b->last ? fminf(50, (float)(now - b->last)) : 12;
    b->show = rot_approach(show, !going, .02f, ms, 42);
    b->glow = rot_approach(glow, b->over, .02f, ms, b->over ? 22 : 55);
    b->changed |= b->show != show || b->glow != glow;
    bool moving = b->show != (float)!going || b->glow != (float)b->over;
    b->last = moving ? now : 0;
    b->next = moving ? now + 16 : still || going ? 0 : b->expires - GOING_MS;
}
