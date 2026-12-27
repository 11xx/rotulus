#include "shelf_draw.h"

#include "shelf_button.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct canvas {
    float scale;
    ush_layer_cpu_target *target;
    umber_command commands[128];
    uint32_t count;
} canvas;

static const uint32_t blue = 0xffff840aU;

static umber_command *box(canvas *c, rot_shelf_box b, uint16_t kind, uint32_t colour, float radius) {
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

static void label(canvas *c, rot_shelf_box b, const char *text, float px, int weight) {
    float size = roundf(px * c->scale);
    uint32_t n = (uint32_t)strlen(text);
    umber_extent e = umber_measure(ush_layer_cpu_target_measure_core(c->target), text, n, size, weight, 0, 0, NULL, 0);
    umber_command *cmd = box(c, b, UMBER_TEXT, 0xfff5f3f2U, 0);
    cmd->x += roundf((cmd->w - e.width) / 2);
    cmd->p[0] = size;
    cmd->p[1] = (float)weight;
    cmd->text = text;
    cmd->length = n;
}

static void shadow(canvas *c, rot_shelf_box b, float radius) {
    b.y += 3;
    box(c, b, UMBER_SHADOW, 0x79000000U, radius)->p[0] = 10 * c->scale;
}

static void pill(canvas *c, rot_shelf_box b) {
    float radius = (float)b.h / 2;
    shadow(c, b, radius);
    box(c, b, UMBER_FILL, 0xde1d1916U, radius);
    box(c, b, UMBER_BORDER, 0x40ffffffU, radius)->p[0] = c->scale;
}

static void card(canvas *c, rot_shelf_images *images, const rot_item *item, rot_shelf_box b, float angle, bool active) {
    uint32_t ref = rot_shelf_image(images, c->target, item);
    umber_command *turn = box(c, b, UMBER_TURN, 0, 0);
    turn->p[0] = angle;
    turn->ref = 3;
    shadow(c, b, 8);
    umber_command *img = box(c, b, ref ? UMBER_IMAGE : UMBER_FILL, ref ? UINT32_MAX : 0xff433a32U, 8);
    if (ref) {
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
    box(c, b, UMBER_BORDER, active ? blue : 0x42ffffffU, 8)->p[0] = (active ? 3 : 1) * c->scale;
}

static size_t boxes(const rot_shelf_layout *l, ush_layer_rect *rects) {
    static_assert(ROT_SHELF_ROWS + 8 <= USH_LAYER_MAX_INPUT_RECTS, "shelf input");
    rot_shelf_box areas[ROT_SHELF_ROWS + 8] = {l->pile[0], l->pile[1], l->pile[2], l->badge,
                                               l->hint,    l->close,   l->bar,     l->terms};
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
    size_t count = boxes(layout, rects);
    uint32_t width, height;
    ush_layer_surface_logical_size(button->target.surface, &width, &height);
    rot_rect bounds = {.x = button->left, .y = button->top, .width = width, .height = height};
    for (size_t i = 0; i < count; i++) {
        ush_layer_rect r = rects[i];
        rot_rect control = {
            .x = pile->left + r.x,
            .y = pile->top + r.y,
            .width = (uint32_t)r.width,
            .height = (uint32_t)r.height,
        };
        if (rot_shelf_intersects(control, bounds)) {
            return true;
        }
    }
    return false;
}

bool rot_shelf_overlap(const rot_shelf_bus *bus, const rot_shelf_view *view, const rot_shelf_layout *layout) {
    ush_layer_rect rects[USH_LAYER_MAX_INPUT_RECTS];
    size_t count = boxes(layout, rects);
    for (size_t i = 0; i < count; i++) {
        ush_layer_rect b = rects[i];
        int pad = 20;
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
    canvas c = {.scale = ush_layer_surface_scale(surface), .target = v->target.cpu};
    char count[32], hint[80];
    int n = snprintf(count, sizeof count, "%zu", m->count);
    if (n <= 0 || (size_t)n >= sizeof count) {
        return false;
    }
    rot_shelf_image(images, c.target, m->items);
    static const float angles[] = {-2, 5, -9};
    for (size_t i = m->count < 3 ? m->count : 3; i-- > 0;) {
        card(&c, images, &m->items[i], l->pile[i], angles[i], false);
    }
    box(&c, l->badge, UMBER_FILL, blue, 16);
    label(&c, l->badge, count, 15, 700);
    if (l->rows) {
        n = snprintf(hint, sizeof hint, "Drag the pile to take all %s", count);
        if (n <= 0 || (size_t)n >= sizeof hint) {
            return false;
        }
        pill(&c, l->hint);
        label(&c, l->hint, m->count == 1 ? "Drag to take this picture" : hint, 13, 500);
        pill(&c, l->close);
        label(&c, l->close, "×", 18, 600);
        for (size_t i = 0; i < l->rows; i++) {
            size_t idx = l->first + i;
            card(&c, images, &m->items[idx], l->cards[i], i % 2 ? -1 : 2, idx == l->selected);
        }
        if (l->terms.w) {
            pill(&c, l->terms);
            label(&c, l->terms, m->terms, 12, 500);
        }
        pill(&c, l->bar);
        for (size_t i = 0; i < l->actions; i++) {
            rot_shelf_control a = l->controls[i];
            if (hover == a.action) {
                box(&c, a.box, UMBER_FILL, 0x3affffffU, 16);
            }
            label(&c, a.box, a.label, 13, 500);
        }
    }
    ush_layer_rect rects[USH_LAYER_MAX_INPUT_RECTS];
    size_t len = boxes(l, rects);
    umber_frame frame = {.commands = c.commands, .count = c.count};
    if (ush_layer_surface_set_input_region(surface, USH_LAYER_INPUT_RECTS, rects, (uint32_t)len) != USH_OK ||
        ush_layer_cpu_target_draw(c.target, &frame) != USH_OK) {
        return false;
    }
    v->drawn = true;
    v->confirmed = false;
    ush_layer_surface_clear_dirty(surface);
    return true;
}

bool rot_shelf_button_draw(rot_shelf_view *v) {
    ush_layer_surface *surface = v->target.surface;
    if (v->drawn && !ush_layer_surface_is_dirty(surface)) {
        return true;
    }
    canvas c = {.scale = ush_layer_surface_scale(surface), .target = v->target.cpu};
    rot_shelf_box b = {.x = 10, .y = 10, .w = 92, .h = 38};
    pill(&c, b);
    box(&c, (rot_shelf_box){.x = 32, .y = 22, .w = 2, .h = 12}, UMBER_FILL, UINT32_MAX, 1);
    for (int i = 0; i < 5; i++) {
        box(&c, (rot_shelf_box){.x = 28 + i, .y = 29 + i, .w = 2, .h = 2}, UMBER_FILL, UINT32_MAX, 1);
        box(&c, (rot_shelf_box){.x = 36 - i, .y = 29 + i, .w = 2, .h = 2}, UMBER_FILL, UINT32_MAX, 1);
    }
    b.x += 9;
    label(&c, b, "Scroll", 14, 600);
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
