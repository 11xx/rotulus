#include "shelf_draw.h"

#include "shelf_button.h"
#include "shelf_skin.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

umber_command *rot_put(rot_canvas *c, rot_shelf_box b, uint16_t kind, uint32_t colour, float radius) {
    assert(c->count < sizeof c->commands / sizeof *c->commands);
    umber_command *cmd = &c->commands[c->count++];
    float r = radius * c->scale;
    *cmd = (umber_command){
        .kind = kind,
        .x = (float)b.x * c->scale,
        .y = (float)b.y * c->scale,
        .w = (float)b.w * c->scale,
        .h = (float)b.h * c->scale,
        .colour = colour,
        .radii = {r, r, r, r},
    };
    return cmd;
}

rot_shelf_box rot_expand(rot_shelf_box b, int d) {
    return rot_area(b.x - d, b.y - d, b.w + 2 * d, b.h + 2 * d);
}

const rot_skin *rot_skin_find(const char *name) {
    static const rot_skin *const skins[] = {&rot_spines, &rot_bits, &rot_roll};
    for (size_t i = 0; i < sizeof skins / sizeof *skins; i++) {
        if (!strcmp(name, skins[i]->name)) {
            return skins[i];
        }
    }
    return NULL;
}

void rot_label(rot_canvas *c, rot_shelf_box b, const char *text, int px, int weight, uint32_t family, uint32_t colour) {
    uint32_t n = (uint32_t)strlen(text);
    umber_command *cmd = rot_put(c, b, UMBER_TEXT, colour, 0);
    float size = roundf((float)px * c->scale);
    umber_extent e;
    do {
        e = umber_measure(c->core, text, n, size, weight, family, 0, NULL, 0);
        if (e.width <= cmd->w - 4 * c->scale || size <= 1) {
            break;
        }
        size = fmaxf(1, floorf(size * (cmd->w - 4 * c->scale) / e.width));
    } while (true);
    cmd->x = roundf(cmd->x + (cmd->w - e.width) / 2);
    cmd->p[0] = size;
    cmd->p[1] = (float)weight;
    cmd->ref = family;
    cmd->text = text;
    cmd->length = n;
}

void rot_draw_picture(rot_canvas *c, size_t i, rot_shelf_box b, int radius, bool mono) {
    rot_shelf_images *images = c->images;
    uint32_t ref = rot_shelf_image(images, c->target, &c->m->items[i]);
    umber_command *img =
        rot_put(c, b, ref ? UMBER_IMAGE : UMBER_FILL, ref || mono ? UINT32_MAX : 0xff433a32U, (float)radius);
    if (ref) {
        if (mono && rot_shelf_dither(c, ref, b, img)) {
            return;
        }
        img->ref = ref;
        rot_image src = images->slots[ref - 1].image;
        float ratio = ((float)b.w * (float)src.height) / ((float)b.h * (float)src.width);
        float u = fmaxf(0, (1 - ratio) / 2);
        float v = fmaxf(0, (1 - 1 / ratio) / 2);
        img->p[0] = u;
        img->p[1] = v;
        img->p[2] = 1 - u;
        img->p[3] = 1 - v;
    }
}

void rot_arrow(rot_canvas *c, uint32_t colour) {
    rot_put(c, (rot_shelf_box){.x = 32, .y = 22, .w = 2, .h = 12}, UMBER_FILL, colour, 1);
    for (int i = 0; i < 5; i++) {
        rot_put(c, (rot_shelf_box){.x = 28 + i, .y = 29 + i, .w = 2, .h = 2}, UMBER_FILL, colour, 1);
        rot_put(c, (rot_shelf_box){.x = 36 - i, .y = 29 + i, .w = 2, .h = 2}, UMBER_FILL, colour, 1);
    }
}

static size_t boxes(const rot_shelf_layout *l, bool input, ush_layer_rect *rects) {
    static_assert(ROT_SHELF_ROWS + 8 <= USH_LAYER_MAX_INPUT_RECTS, "shelf input");
    rot_shelf_box areas[ROT_SHELF_ROWS + 8] = {l->pile[0], l->pile[1], l->pile[2], l->badge,
                                               l->hint,    l->close,   l->bar,     l->terms};
    if (input && l->leaving) {
        areas[4].w = 0;
    }
    size_t n = 0;
    memcpy(areas + 8, l->cards, l->rows * sizeof *l->cards);
    for (size_t i = 0; i < 8 + l->rows; i++) {
        rot_shelf_box b = areas[i];
        if (b.w) {
            rects[n++] = (ush_layer_rect){.x = b.x, .y = b.y, .width = b.w, .height = b.h};
        }
    }
    return n;
}

bool rot_shelf_obstructs(const rot_shelf_view *pile, const rot_shelf_layout *layout, const rot_shelf_view *button) {
    ush_layer_rect rects[USH_LAYER_MAX_INPUT_RECTS];
    size_t count = boxes(layout, false, rects);
    uint32_t width, height;
    ush_layer_surface_logical_size(button->target.surface, &width, &height);
    rot_rect bounds = {.x = button->left, .y = button->top, .width = width, .height = height};
    for (size_t i = 0; i < count; i++) {
        ush_layer_rect r = rects[i];
        int pad = layout->skin->margin;
        rot_rect control = {
            .x = pile->left + r.x - pad,
            .y = pile->top + r.y - pad,
            .width = (uint32_t)(r.width + 2 * pad),
            .height = (uint32_t)(r.height + 2 * pad),
        };
        if (rot_shelf_intersects(control, bounds)) {
            return true;
        }
    }
    return false;
}

bool rot_shelf_overlap(const rot_shelf_bus *bus, const rot_shelf_view *view, const rot_shelf_layout *layout) {
    ush_layer_rect rects[USH_LAYER_MAX_INPUT_RECTS];
    size_t count = boxes(layout, false, rects);
    for (size_t i = 0; i < count; i++) {
        ush_layer_rect b = rects[i];
        int pad = layout->skin->margin;
        int x = b.x < pad ? 0 : b.x - pad, y = b.y < pad ? 0 : b.y - pad;
        int right = b.x + b.width + pad, bottom = b.y + b.height + pad;
        rot_rect area = {
            .x = view->output.logical_x + view->left + x,
            .y = view->output.logical_y + view->top + y,
            .width = (uint32_t)((right < layout->width ? right : layout->width) - x),
            .height = (uint32_t)((bottom < layout->height ? bottom : layout->height) - y),
        };
        if (rot_shelf_covered(bus, area)) {
            return true;
        }
    }
    return false;
}

bool rot_shelf_draw(rot_shelf_view *v, const rot_shelf_layout *l, const rot_shelf_model *m, rot_shelf_images *images,
                    rot_shelf_action hover) {
    ush_layer_surface *surface = v->target.surface;
    rot_canvas c = {.scale = ush_layer_surface_scale(surface),
                    .core = ush_layer_cpu_target_measure_core(v->target.cpu),
                    .target = v->target.cpu,
                    .l = l,
                    .m = m,
                    .images = images,
                    .hover = hover};
    snprintf(c.number, sizeof c.number, "%zu", m->count);
    snprintf(c.title, sizeof c.title, "%s shot%s", c.number, m->count == 1 ? "" : "s");
    snprintf(c.hint, sizeof c.hint, m->count == 1 ? "Drag to take this picture" : "Drag the pile to take all %s",
             c.number);
    l->skin->draw(&c);
    if (l->hint.w) {
        l->skin->caption(&c, m->departure);
    }
    ush_layer_rect rects[USH_LAYER_MAX_INPUT_RECTS];
    size_t len = boxes(l, true, rects);
    umber_frame frame = {.commands = c.commands, .count = c.count, .clips = c.clip, .clip_count = 1};
    if (ush_layer_surface_set_input_region(surface, USH_LAYER_INPUT_RECTS, rects, (uint32_t)len) != USH_OK ||
        ush_layer_cpu_target_draw(c.target, &frame) != USH_OK) {
        return false;
    }
    v->drawn = true;
    v->confirmed = false;
    ush_layer_surface_clear_dirty(surface);
    return true;
}

rot_shelf_box rot_button_box(const rot_skin *skin) {
    int h = skin->button_height ? skin->button_height : 38;
    return rot_area(10, 29 - h / 2, 92, h);
}

bool rot_shelf_button_draw(rot_shelf_view *v, uint32_t colour) {
    ush_layer_surface *surface = v->target.surface;
    if (v->drawn && !ush_layer_surface_is_dirty(surface)) {
        return true;
    }
    rot_canvas c = {.scale = ush_layer_surface_scale(surface),
                    .core = ush_layer_cpu_target_measure_core(v->target.cpu),
                    .target = v->target.cpu};
    c.colour = colour;
    rot_shelf_box b = rot_button_box(v->skin);
    v->skin->button(&c, b);
    ush_layer_rect rect = {.x = b.x, .y = b.y, .width = b.w, .height = b.h};
    umber_frame frame = {.commands = c.commands, .count = c.count};
    if (ush_layer_surface_set_input_region(surface, USH_LAYER_INPUT_RECTS, &rect, 1) != USH_OK ||
        ush_layer_cpu_target_draw(c.target, &frame) != USH_OK) {
        return false;
    }
    v->drawn = true;
    v->confirmed = false;
    ush_layer_surface_clear_dirty(surface);
    return true;
}
