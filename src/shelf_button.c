#include "shelf_button.h"

#include <math.h>
#include <string.h>

#include "cli_opts.h"
#include "shelf_draw.h"
#include "shelf_layout.h"
#include "shelf_moves.h"

void rot_shelf_button_update(rot_shelf_button *button, const rot_item *item, bool snip) {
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

bool rot_shelf_button_show(rot_shelf_button *button, rot_shelf_layer *layer, const ush_layer_output_info *output,
                           const rot_shelf_bus *bus) {
    rot_shelf_view *v = &button->view;
    for (size_t i = 0; i < ROT_SHELF_CLIENTS; i++) {
        rot_shelf_message m = bus->peers[i].request;
        if (m.op == ROT_SHELF_SCROLL && same_region(m.region, button->region)) {
            button->expires = 0;
        }
    }
    if (rot_shelf_now() >= button->expires) {
        button->expires = 0;
        return false;
    }
    rot_rect bounds = {
        .x = output->logical_x,
        .y = output->logical_y,
        .width = output->logical_w,
        .height = output->logical_h,
    };
    rot_rect position;
    if (!rot_shelf_button_position(button->region, bounds, &position)) {
        button->expires = 0;
        return false;
    }
    if (rot_shelf_covered(bus, position)) {
        return false;
    }
    int x = position.x - bounds.x, y = position.y - bounds.y;
    /* Each button has one fixed location. A moving surface can cross an unrelated crop. */
    if (v->target.surface && (v->skin != layer->skin || strcmp(v->output.name, output->name) || v->left != x ||
                              v->top != y || ush_layer_surface_is_closed(v->target.surface))) {
        if (v->drawn && !ush_layer_surface_is_closed(v->target.surface)) {
            rot_shelf_clear(layer, &v, 1, bus); /* waits only for a capture that asks for a clean screen */
        }
        rot_shelf_view_close(v);
    }
    if (!v->target.surface) {
        ush_layer_rect rect = {.x = x, .y = y, .width = (int)position.width, .height = (int)position.height};
        if (!rot_shelf_view_open(layer, v, output, rect, "rotulus-scroll-button")) {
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
