#include "shelf_draw.h"

#include "shelf_button.h"
#include "shelf_settings.h"
#include "shelf_skin.h"

#include <umber-shell/controls.h>

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t rot_faded(const rot_canvas *c, uint32_t colour) {
    if (c->gone <= 0) {
        return colour;
    }
    return (colour & 0xffffffU) | (uint32_t)((float)(colour >> 24) * (1 - c->gone) + .5f) << 24;
}

float rot_glow(const rot_canvas *c, rot_shelf_action action) {
    if (!action) {
        return 0;
    }
    return c->m->moves && !c->l->skin->stepped ? c->m->moves->glow[action] : c->hover == action;
}

void rot_carry(rot_canvas *c, float dx, float dy, float show) {
    const rot_shelf_moves *v = c->m ? c->m->moves : NULL;
    float whole = v ? v->whole : 1;
    dx += (c->l->left ? -36 : 36) * (1 - whole);
    bool slides = v && !c->aside;
    c->shift_x = roundf(dx * c->scale + (slides ? v->slide_x * c->surface : 0));
    c->shift_y = roundf(dy * c->scale + (slides ? v->slide_y * c->surface : 0));
    c->gone = 1 - show * whole;
    if (c->l->skin->stepped) {
        c->gone = c->gone > .65f;
    }
}

void rot_carry_none(rot_canvas *c) {
    rot_carry(c, 0, 0, 1);
}

void rot_carry_open(rot_canvas *c) {
    rot_carry(c, 0, 0, c->m->moves ? c->m->moves->open : 1);
}

void rot_carry_newest(rot_canvas *c) {
    float land = c->m->moves ? c->m->moves->land : 1;
    rot_carry(c, 0, (c->l->top ? 26 : -26) * (1 - land), land);
}

size_t rot_sheets(const rot_canvas *c, size_t rest) {
    size_t most = c->m->moves && c->m->moves->trailing ? ROT_TRAIL + 1 : rest;
    return c->m->count < most ? c->m->count : most;
}

void rot_carry_sheet(rot_canvas *c, size_t i) {
    if (!i) {
        rot_carry_newest(c);
        return;
    }
    rot_carry_none(c);
    const rot_shelf_moves *v = c->m->moves;
    if (v && v->trailing && i <= ROT_TRAIL) {
        c->shift_x = roundf(c->shift_x + v->trail[i - 1][0] * c->surface);
        c->shift_y = roundf(c->shift_y + v->trail[i - 1][1] * c->surface);
    }
}

void rot_turn(rot_canvas *c, rot_shelf_box b) {
    const rot_shelf_moves *v = c->m->moves;
    if (v && v->turning) {
        c->shift_x = roundf(c->shift_x + rot_shelf_turn(v, c->l, b, 0) * c->scale);
        c->shift_y = roundf(c->shift_y + rot_shelf_turn(v, c->l, b, 1) * c->scale);
    }
}

void rot_carry_row(rot_canvas *c, size_t row) {
    const rot_shelf_moves *v = c->m->moves;
    rot_carry(c, 0, v ? rot_shelf_card_drift(v, c->l, row) : 0, v ? v->cards[row].show : 1);
}

void rot_carry_bar(rot_canvas *c) {
    const rot_shelf_moves *v = c->m->moves;
    float bar = v ? v->bar : 1;
    rot_carry(c, (c->l->left ? -10 : 10) * (1 - bar), v ? rot_shelf_bar_drift(v, c->l) : 0, bar);
}

void rot_sheen(rot_canvas *c, size_t index, rot_shelf_box b, float radius) {
    enum { SLICES = 10 };
    const rot_shelf_model *m = c->m;
    if (!m->reading || strcmp(m->reading, m->items[index].id)) {
        return;
    }
    uint64_t elapsed = (uint64_t)(m->now - m->reading_since);
    uint32_t edge[SLICES + 1];
    for (int i = 0; i <= SLICES; i++) {
        float x = (float)(b.w * i / SLICES);
        edge[i] = (uint32_t)(110 * ush_waiting_light(elapsed, m->still, x, 0, 3 * (float)b.w)) << 24 | 0xffffffU;
    }
    for (int i = 0; i < SLICES; i++) {
        int x = b.w * i / SLICES, end = b.w * (i + 1) / SLICES;
        umber_command *k = rot_gradient(c, rot_area(b.x + x, b.y, end - x, b.h), 0, edge[i], edge[i + 1]);
        k->p[0] = 0;
        float r = radius * c->scale;
        k->radii[0] = k->radii[3] = i ? 0 : r;
        k->radii[1] = k->radii[2] = i < SLICES - 1 ? 0 : r;
    }
}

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
        .colour = rot_faded(c, colour),
        .radii = {r, r, r, r},
    };
    if (c->snap) {
        float right = roundf(cmd->x + cmd->w), bottom = roundf(cmd->y + cmd->h);
        cmd->x = roundf(cmd->x);
        cmd->y = roundf(cmd->y);
        cmd->w = b.w ? fmaxf(1, right - cmd->x) : 0;
        cmd->h = b.h ? fmaxf(1, bottom - cmd->y) : 0;
    }
    cmd->x += c->shift_x;
    cmd->y += c->shift_y;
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

void rot_worded(rot_canvas *c, rot_shelf_box b, rot_shelf_action icon, const char *text, rot_type type, uint32_t ink) {
    float size = roundf((float)type.px * c->scale);
    umber_extent e = umber_measure(c->core, text, (uint32_t)strlen(text), size, type.weight, type.family, 0, NULL, 0);
    bool fits = icon && e.width <= (float)(b.w - 34) * c->scale;
    rot_label(c, rot_area(b.x + (fits ? 19 : 2), b.y, b.w - (fits ? 19 : 4), b.h), text, type.px, type.weight,
              type.family, ink);
    if (fits) {
        rot_icon(c, icon, (int)((c->commands[c->count - 1].x - c->shift_x) / c->scale) - 12, b.y + b.h / 2, ink);
    }
}

void rot_pane(rot_canvas *c, rot_shelf_box b, float radius, uint32_t material) {
    assert(c->pane_count < sizeof c->panes / sizeof *c->panes);
    if (c->gone > .6f) {
        return; /* Glass of the compositor is there or it is not. */
    }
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
    k->colour2 = rot_faded(c, far);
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
    k->colour2 = rot_faded(c, to);
    k->p[0] = 90;
    return k;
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
    /* The drag tip and the label of a running scroll are never there together. */
    rot_shelf_box areas[ROT_SHELF_BOXES] = {l->pile[0], l->pile[1], l->pile[2], l->badge, l->stop.w ? l->stop : l->hint,
                                            corner(l),  l->bar,     l->terms};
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
    if (l->sample.w) {
        out[n++] = l->sample;
    }
    return n;
}

int rot_shelf_reach(const rot_shelf_layout *l) {
    return (int)ceilf((float)l->skin->margin * (l->size > 1 ? l->size : 1));
}

static size_t boxes(const rot_shelf_layout *l, bool input, ush_layer_rect *rects) {
    static_assert((int)ROT_SHELF_TOUCHED <= (int)USH_LAYER_MAX_INPUT_RECTS, "shelf input");
    rot_shelf_box areas[ROT_SHELF_BOXES];
    size_t n = input ? rot_shelf_touched(l, areas) : rot_shelf_boxes(l, areas);
    for (size_t i = 0; i < n; i++) {
        rot_shelf_box b = areas[i];
        rects[i] = (ush_layer_rect){.x = b.x, .y = b.y, .width = b.w, .height = b.h};
    }
    return n;
}

bool rot_shelf_obstructs(const rot_shelf_view *pile, const rot_shelf_layout *layout, const rot_shelf_view *button) {
    if (strcmp(pile->output.name, button->output.name) != 0) {
        return false;
    }
    ush_layer_rect rects[ROT_SHELF_BOXES];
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

bool rot_shelf_passes(const rot_shelf_bus *bus, const rot_shelf_view *view, const rot_shelf_layout *layout) {
    rot_shelf_box t = layout->travel;
    rot_rect area = {.x = view->output.logical_x + view->left + t.x,
                     .y = view->output.logical_y + view->top + t.y,
                     .width = (uint32_t)t.w,
                     .height = (uint32_t)t.h};
    return t.w && rot_shelf_covered(bus, area);
}

bool rot_shelf_overlap(const rot_shelf_bus *bus, const rot_shelf_view *view, const rot_shelf_layout *layout) {
    ush_layer_rect rects[ROT_SHELF_BOXES];
    size_t count = boxes(layout, false, rects);
    float scale = ush_layer_surface_scale(view->target.surface);
    /* At a fractional scale the pile and an area beside it can share a pixel. */
    int pad = rot_shelf_reach(layout) + (scale > floorf(scale));
    if (rot_shelf_passes(bus, view, layout)) {
        return true;
    }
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

static umber_frame framed(const rot_canvas *c) {
    if (c->material.transmission > 0 && !umber_cpu_has_backdrop(c->cpu)) {
        umber_cpu_set_backdrop(c->cpu, &(umber_cpu_backdrop){0});
    }
    return (umber_frame){.commands = c->commands,
                         .count = c->count,
                         .clips = c->clip,
                         .clip_count = 3,
                         .materials = &c->material,
                         .material_count = 1,
                         .placements = &c->lens,
                         .placement_count = 1};
}

static bool commit(rot_shelf_view *v, const rot_canvas *c, const ush_layer_rect *input, size_t count) {
    ush_layer_surface *surface = v->target.surface;
    ush_glass glass = {.materials = c->glass, .material_count = 2, .shapes = c->panes, .shape_count = c->pane_count};
    ush_status shown = ush_layer_surface_set_glass(surface, c->pane_count ? &glass : NULL);
    umber_frame frame = framed(c);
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

static rot_canvas pile_canvas(const rot_shelf_view *v, const rot_shelf_layout *l, const rot_shelf_model *m,
                              rot_shelf_images *images, const rot_shelf_ground *ground) {
    rot_canvas c = canvas(v);
    c.scale *= l->size;
    c.snap = l->size != 1;
    c.l = l;
    c.m = m;
    c.images = images;
    c.ground = ground;
    rot_carry_none(&c);
    snprintf(c.number, sizeof c.number, "%zu", m->count);
    snprintf(c.title, sizeof c.title, "%s shot%s", c.number, m->count == 1 ? "" : "s");
    return c;
}

void rot_shelf_warm(rot_shelf_view *v, const rot_shelf_model *m, rot_shelf_images *images,
                    const rot_shelf_ground *ground) {
    /* With all pictures that can follow a pile, in the place they have at rest. */
    rot_shelf_moves moves = {.whole = 1, .land = 1, .trailing = true};
    rot_shelf_model model = {.skin = m->skin,
                             .items = m->items,
                             .count = m->count,
                             .selected = ROT_SHELF_NO_ROW,
                             .size = m->size,
                             .shown = m->shown,
                             .colour_rgba = m->colour_rgba,
                             .now = m->now,
                             .moves = &moves};
    rot_shelf_layout l;
    rot_shelf_arrange(&l, &model, (int)v->output.logical_w, (int)v->output.logical_h, "0% 0%");
    rot_canvas c = pile_canvas(v, &l, &model, images, ground);
    l.skin->draw(&c);
    umber_frame frame = framed(&c);
    umber_cpu_target aside = {.width = (int)ceilf((float)l.surface_width * c.surface),
                              .height = (int)ceilf((float)l.surface_height * c.surface),
                              .format = UMBER_CPU_FORMAT_ARGB8888};
    aside.stride = (size_t)aside.width * 4;
    aside.pixels = calloc((size_t)aside.height, aside.stride);
    if (aside.pixels) {
        umber_cpu_draw_target(c.cpu, &frame, &aside);
    }
    free(aside.pixels);
    ush_layer_cpu_target_draw(v->target.cpu, &(umber_frame){0});
}

bool rot_shelf_draw(rot_shelf_view *v, const rot_shelf_layout *l, const rot_shelf_model *m, rot_shelf_images *images,
                    rot_shelf_action hover, const rot_shelf_ground *ground) {
    rot_canvas c = pile_canvas(v, l, m, images, ground);
    c.hover = hover;
    snprintf(c.hint, sizeof c.hint, m->count == 1 ? "Drag to take this picture" : "Drag the pile to take all %s",
             c.number);
    if (!m->alone || l->skin->card.glass) {
        l->skin->draw(&c);
    }
    if (l->stop.w) {
        /* Glass would show the page there instead of the pile. */
        bool glass = c.has_glass;
        c.has_glass = false;
        c.colour = m->shown->overlay_color_rgba >> 8;
        rot_carry_none(&c);
        rot_turn(&c, l->stop);
        l->skin->button(&c, l->stop, m->stopping ? ROT_SHELF_NONE : ROT_SHELF_STOP, m->stop);
        c.has_glass = glass;
    }
    rot_carry_open(&c);
    if (l->hint.w) {
        l->skin->caption(&c, m->departure);
    }
    rot_settings_draw(&c);
    ush_layer_rect rects[ROT_SHELF_BOXES];
    size_t len = boxes(l, true, rects);
    return commit(v, &c, rects, len);
}

rot_shelf_box rot_button_box(const rot_skin *skin) {
    int h = skin->button_height ? skin->button_height : 38;
    return rot_area(10, 29 - h / 2, 92, h);
}

const rot_shelf_layout rot_button_alone = {
    .size = 1, .width = 112, .height = 58, .surface_width = 112, .surface_height = 58, .left = true, .top = true};

bool rot_shelf_button_draw(rot_shelf_button *button) {
    rot_shelf_view *v = &button->view;
    if (!rot_shelf_stale(v) && !button->changed) {
        return true;
    }
    button->changed = false;
    rot_canvas c = canvas(v);
    rot_shelf_moves moves = {.whole = 1};
    static const char *const words[] = {
        [ROT_BUTTON_SCROLL] = "Scroll", [ROT_BUTTON_STOP] = "Stop", [ROT_BUTTON_SAVING] = "Saving"};
    rot_shelf_action action = button->role == ROT_BUTTON_SCROLL ? ROT_SHELF_START_SCROLL
                              : button->role == ROT_BUTTON_STOP ? ROT_SHELF_STOP
                                                                : ROT_SHELF_NONE;
    moves.glow[action] = button->glow;
    rot_shelf_model model = {.moves = &moves};
    c.m = &model;
    c.hover = button->over ? action : ROT_SHELF_NONE;
    rot_shelf_layout alone = rot_button_alone;
    alone.skin = v->skin;
    c.l = &alone;
    c.colour = button->colour >> 8;
    c.ground = &button->ground;
    rot_carry(&c, 0, 6 * (1 - button->show), button->show);
    rot_shelf_box b = rot_button_box(v->skin);
    v->skin->button(&c, b, action, words[button->role]);
    ush_layer_rect rect = {.x = b.x, .y = b.y, .width = b.w, .height = b.h};
    return commit(v, &c, &rect, 1);
}
