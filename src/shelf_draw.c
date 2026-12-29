#include "shelf_draw.h"

#include "shelf_button.h"
#include "shelf_settings.h"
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
    if (c->snap) {
        float right = roundf(cmd->x + cmd->w), bottom = roundf(cmd->y + cmd->h);
        cmd->x = roundf(cmd->x);
        cmd->y = roundf(cmd->y);
        cmd->w = b.w ? fmaxf(1, right - cmd->x) : 0;
        cmd->h = b.h ? fmaxf(1, bottom - cmd->y) : 0;
    }
    return cmd;
}

rot_shelf_box rot_expand(rot_shelf_box b, int d) {
    return rot_area(b.x - d, b.y - d, b.w + 2 * d, b.h + 2 * d);
}

const rot_skin *rot_skin_at(size_t index) {
    static const rot_skin *const skins[] = {&rot_spines, &rot_pills, &rot_bits, &rot_roll, &rot_liquid, &rot_water};
    static_assert(sizeof skins / sizeof *skins <= ROT_LOOKS, "names of the looks");
    return index < sizeof skins / sizeof *skins ? skins[index] : NULL;
}

const rot_skin *rot_skin_find(const char *name) {
    const rot_skin *skin;
    for (size_t i = 0; (skin = rot_skin_at(i)); i++) {
        if (!strcmp(name, skin->name)) {
            return skin;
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
    const rot_shelf_thumb *thumb = rot_shelf_image(c->images, c->cpu, &c->m->items[i]);
    umber_command *img =
        rot_put(c, b, thumb ? UMBER_IMAGE : UMBER_FILL, thumb || mono ? UINT32_MAX : 0xff433a32U, (float)radius);
    if (thumb) {
        if (mono && rot_shelf_dither(c, i, b, img)) {
            return;
        }
        img->ref = thumb->ref;
        rot_image src = thumb->image;
        float ratio = ((float)b.w * (float)src.height) / ((float)b.h * (float)src.width);
        float u = fmaxf(0, (1 - ratio) / 2);
        float v = fmaxf(0, (1 - 1 / ratio) / 2);
        img->p[0] = u;
        img->p[1] = v;
        img->p[2] = 1 - u;
        img->p[3] = 1 - v;
    }
}

void rot_worded(rot_canvas *c, rot_shelf_box b, rot_shelf_action icon, const char *text, int px, uint32_t ink) {
    float size = roundf((float)px * c->scale);
    umber_extent e = umber_measure(c->core, text, (uint32_t)strlen(text), size, 600, 0, 0, NULL, 0);
    bool fits = icon && e.width <= (float)(b.w - 34) * c->scale;
    rot_label(c, rot_area(b.x + (fits ? 19 : 2), b.y, b.w - (fits ? 19 : 4), b.h), text, px, 600, 0, ink);
    if (fits) {
        rot_icon(c, icon, (int)(c->commands[c->count - 1].x / c->scale) - 12, b.y + b.h / 2, ink);
    }
}

void rot_pane(rot_canvas *c, rot_shelf_box b, float radius, uint32_t material) {
    assert(c->pane_count < sizeof c->panes / sizeof *c->panes);
    float r = radius * c->scale / c->surface;
    const umber_command *hole = rot_put(c, b, UMBER_PUNCH, 0, radius);
    c->panes[c->pane_count++] = (ush_glass_shape){
        .x = hole->x / c->surface,
        .y = hole->y / c->surface,
        .width = hole->w / c->surface,
        .height = hole->h / c->surface,
        .radii = {r, r, r, r},
        .material = material,
    };
}

void rot_rim(rot_canvas *c, rot_shelf_box b, float radius, uint32_t lit, uint32_t far, float width) {
    umber_command *k = rot_put(c, b, UMBER_BORDER, lit, radius);
    k->colour2 = far;
    k->p[0] = width * c->scale;
    k->p[1] = 60;
    k->p[2] = UMBER_BORDER_SPECULAR;
    k->p[3] = .55f;
}

void rot_shadow(rot_canvas *c, rot_shelf_box b, float radius, int dy, int blur, uint32_t colour) {
    b.y += dy;
    rot_put(c, b, UMBER_SHADOW, colour, radius)->p[0] = (float)blur * c->scale;
}

umber_command *rot_gradient(rot_canvas *c, rot_shelf_box b, float radius, uint32_t from, uint32_t to) {
    umber_command *k = rot_put(c, b, UMBER_GRADIENT, from, radius);
    k->colour2 = to;
    k->p[0] = 90;
    return k;
}

void rot_arrow(rot_canvas *c, uint32_t colour) {
    rot_put(c, (rot_shelf_box){.x = 32, .y = 22, .w = 2, .h = 12}, UMBER_FILL, colour, 1);
    for (int i = 0; i < 5; i++) {
        rot_put(c, (rot_shelf_box){.x = 28 + i, .y = 29 + i, .w = 2, .h = 2}, UMBER_FILL, colour, 1);
        rot_put(c, (rot_shelf_box){.x = 36 - i, .y = 29 + i, .w = 2, .h = 2}, UMBER_FILL, colour, 1);
    }
}

/* An open card takes the place of the actions, and Settings always sits beside Close. */
static rot_shelf_box corner(const rot_shelf_layout *l) {
    rot_shelf_box a = l->close, b = l->settings;
    if (!b.w) {
        return a;
    }
    int x = a.x < b.x ? a.x : b.x, y = a.y < b.y ? a.y : b.y;
    int right = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w;
    int bottom = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
    return rot_area(x, y, right - x, bottom - y);
}

size_t rot_shelf_boxes(const rot_shelf_layout *l, rot_shelf_box *out) {
    rot_shelf_box areas[ROT_SHELF_BOXES] = {l->pile[0], l->pile[1], l->pile[2], l->badge,
                                            l->hint,    corner(l),  l->bar,     l->terms};
    size_t n = 0;
    memcpy(areas + 8, l->cards, l->rows * sizeof *l->cards);
    for (size_t i = 0; i < 8 + l->rows; i++) {
        if (areas[i].w) {
            out[n++] = rot_shelf_outer(l, areas[i]);
        }
    }
    if (l->panel.w) {
        out[n++] = l->panel;
    }
    return n;
}

int rot_shelf_reach(const rot_shelf_layout *l) {
    return (int)ceilf((float)l->skin->margin * (l->size > 1 ? l->size : 1));
}

static size_t boxes(const rot_shelf_layout *l, bool input, ush_layer_rect *rects) {
    static_assert((int)ROT_SHELF_BOXES <= (int)USH_LAYER_MAX_INPUT_RECTS, "shelf input");
    rot_shelf_box areas[ROT_SHELF_BOXES];
    rot_shelf_layout drawn = *l;
    if (input && l->leaving) {
        drawn.hint.w = 0;
    }
    size_t n = rot_shelf_boxes(&drawn, areas);
    for (size_t i = 0; i < n; i++) {
        rot_shelf_box b = areas[i];
        rects[i] = (ush_layer_rect){.x = b.x, .y = b.y, .width = b.w, .height = b.h};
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
        int pad = rot_shelf_reach(layout);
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
    float scale = ush_layer_surface_scale(view->target.surface);
    /* At a fractional scale the pile and an area beside it can share a pixel. */
    int pad = rot_shelf_reach(layout) + (scale > floorf(scale));
    for (size_t i = 0; i < count; i++) {
        ush_layer_rect b = rects[i];
        int x = b.x < pad ? 0 : b.x - pad, y = b.y < pad ? 0 : b.y - pad;
        int right = b.x + b.width + pad, bottom = b.y + b.height + pad;
        rot_rect area = {
            .x = view->output.logical_x + view->left + x,
            .y = view->output.logical_y + view->top + y,
            .width = (uint32_t)((right < layout->surface_width ? right : layout->surface_width) - x),
            .height = (uint32_t)((bottom < layout->surface_height ? bottom : layout->surface_height) - y),
        };
        if (rot_shelf_covered(bus, area)) {
            return true;
        }
    }
    return false;
}

static rot_canvas canvas(const rot_shelf_view *v) {
    float scale = ush_layer_surface_scale(v->target.surface);
    return (rot_canvas){.scale = scale,
                        .surface = scale,
                        .core = ush_layer_cpu_target_measure_core(v->target.cpu),
                        .target = v->target.cpu,
                        .cpu = ush_layer_cpu_target_cpu(v->target.cpu),
                        .has_glass = ush_layer_has_glass(v->host)};
}

static bool commit(rot_shelf_view *v, const rot_canvas *c, const ush_layer_rect *input, size_t count) {
    ush_layer_surface *surface = v->target.surface;
    if (c->material.transmission > 0 && !umber_cpu_has_backdrop(c->cpu)) {
        umber_cpu_set_backdrop(c->cpu, &(umber_cpu_backdrop){0});
    }
    ush_glass glass = {.materials = c->glass, .material_count = 2, .shapes = c->panes, .shape_count = c->pane_count};
    ush_status shown = ush_layer_surface_set_glass(surface, c->pane_count ? &glass : NULL);
    umber_frame frame = {.commands = c->commands,
                         .count = c->count,
                         .clips = c->clip,
                         .clip_count = 2,
                         .materials = &c->material,
                         .material_count = 1,
                         .placements = &c->lens,
                         .placement_count = 1};
    ush_layer_cpu_stats before, after;
    ush_layer_cpu_target_stats(c->target, &before);
    if (shown != USH_OK ||
        ush_layer_surface_set_input_region(surface, USH_LAYER_INPUT_RECTS, input, (uint32_t)count) != USH_OK ||
        ush_layer_surface_request_frame(surface) != USH_OK || ush_layer_cpu_target_draw(c->target, &frame) != USH_OK) {
        return false;
    }
    ush_layer_cpu_target_stats(c->target, &after);
    v->followed = after.frames_drawn != before.frames_drawn;
    if (!v->followed) {
        ush_layer_surface_cancel_frame(surface);
    }
    v->shown = rot_shelf_now();
    v->has_glass = c->has_glass;
    v->drawn = true;
    v->confirmed = false;
    ush_layer_surface_clear_dirty(surface);
    return true;
}

int rot_shelf_wait(const rot_shelf_view *v) {
    int64_t left = v->shown + 50 - rot_shelf_now();
    return left > 0 && ush_layer_surface_frame_pending(v->target.surface) ? (int)left : 0;
}

bool rot_shelf_used(rot_shelf_view *v) {
    bool used = v->followed && !ush_layer_surface_frame_pending(v->target.surface);
    v->followed &= !used;
    return used;
}

bool rot_shelf_stale(const rot_shelf_view *v) {
    return !v->drawn || ush_layer_surface_is_dirty(v->target.surface) || v->has_glass != ush_layer_has_glass(v->host);
}

bool rot_shelf_draw(rot_shelf_view *v, const rot_shelf_layout *l, const rot_shelf_model *m, rot_shelf_images *images,
                    rot_shelf_action hover, const rot_shelf_ground *ground) {
    rot_canvas c = canvas(v);
    c.scale *= l->size;
    c.snap = l->size != 1;
    c.l = l;
    c.m = m;
    c.images = images;
    c.hover = hover;
    c.ground = ground;
    snprintf(c.number, sizeof c.number, "%zu", m->count);
    snprintf(c.title, sizeof c.title, "%s shot%s", c.number, m->count == 1 ? "" : "s");
    snprintf(c.hint, sizeof c.hint, m->count == 1 ? "Drag to take this picture" : "Drag the pile to take all %s",
             c.number);
    if (!m->alone || l->skin->card.glass) {
        l->skin->draw(&c);
    }
    if (l->hint.w) {
        l->skin->caption(&c, m->departure);
    }
    rot_settings_draw(&c);
    ush_layer_rect rects[USH_LAYER_MAX_INPUT_RECTS];
    size_t len = boxes(l, true, rects);
    return commit(v, &c, rects, len);
}

rot_shelf_box rot_button_box(const rot_skin *skin) {
    int h = skin->button_height ? skin->button_height : 38;
    return rot_area(10, 29 - h / 2, 92, h);
}

const rot_shelf_layout rot_button_alone = {
    .size = 1, .width = 112, .height = 58, .surface_width = 112, .surface_height = 58, .left = true, .top = true};

bool rot_shelf_button_draw(rot_shelf_view *v, uint32_t colour, const rot_shelf_ground *ground) {
    if (!rot_shelf_stale(v)) {
        return true;
    }
    rot_canvas c = canvas(v);
    c.l = &rot_button_alone;
    c.colour = colour;
    c.ground = ground;
    rot_shelf_box b = rot_button_box(v->skin);
    v->skin->button(&c, b);
    ush_layer_rect rect = {.x = b.x, .y = b.y, .width = b.w, .height = b.h};
    return commit(v, &c, &rect, 1);
}
