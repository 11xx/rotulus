#define _GNU_SOURCE
#include "selector.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <linux/input-event-codes.h>
#include <wayland-client.h>

#include "cli_capture.h"
#include "cli_signals.h"
#include "cursor-shape-v1-client-protocol.h"
#include "layer_clear.h"
#include "motion.h"
#include "presentation-time-client-protocol.h"
#include "shelf_socket.h"

typedef struct point {
    int64_t x, y;
} point;

typedef enum phase {
    HOVER,
    DRAG,
    SELECTED,
    CANCELLED,
} phase;

enum {
    STRIPS = 4,
    LABEL_WIDTH = 240,
    LABEL_HEIGHT = 32,
    DIM = 0x68, /* of 255 */
};

/* All that decides what one output shows, in its own logical coordinates. An empty hole dims everything. */
typedef struct picture {
    int32_t width, height;
    int32_t left, top, right, bottom;
    bool labelled;
    point pointer;
    uint32_t region_width, region_height;
    uint32_t scale;
    uint32_t dim;
} picture;

/* The compositor stretches one pixel over each strip, so a move sends geometry and no pixels. */
typedef struct view {
    ush_layer_strip *strips[STRIPS];
    ush_layer_strip_spec specs[STRIPS];
    ush_layer_surface *label;
    ush_layer_cpu_target *text;
    picture shown;
    float dim, edges[4]; /* on their way to the opacity and the hole */
    int64_t stepped;
    bool moving;
} view;

struct rot_selector {
    ush_layer *layer;
    struct wp_presentation *presentation;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    uint32_t enter_serial;
    struct wp_cursor_shape_manager_v1 *shapes;
    struct wp_cursor_shape_device_v1 *cursor;
    rot_layer_target *targets;
    view *views;
    ush_layer_output_info *outputs;
    size_t count;
    rot_rect *boxes;
    size_t box_count;
    phase state;
    bool move;
    bool still; /* the person wants no movement */
    point anchor, tip;
    rot_rect region;
    ush_font_set fonts;
    rot_select_hook hook;
    size_t hovered; /* The output under the pointer, or count before it enters one. */
    size_t pressed; /* The output where the drag began. */
};

static bool read_boxes(rot_selector *s, const char *path) {
    FILE *file = !strcmp(path, "-") ? stdin : fopen(path, "r");
    if (!file) {
        return false;
    }
    char *line = NULL;
    size_t cap = 0, capacity = 0;
    bool ok = false;
    while (getline(&line, &cap, file) >= 0) {
        char *begin = line + strspn(line, " \t");
        if (*begin == '\n' || !*begin) {
            continue;
        }
        char *size = begin + strcspn(begin, " \t");
        size += strspn(size, " \t");
        size[strcspn(size, " \t\r\n")] = 0;
        if (s->box_count == capacity) {
            capacity = capacity ? capacity * 2 : 16;
            rot_rect *boxes = reallocarray(s->boxes, capacity, sizeof *boxes);
            if (!boxes) {
                goto done;
            }
            s->boxes = boxes;
        }
        if (!rot_cli_parse_geometry(begin, &s->boxes[s->box_count])) {
            goto done;
        }
        s->box_count++;
    }
    ok = feof(file) && !ferror(file) && s->box_count;
done:
    if (file != stdin) {
        fclose(file);
    }
    free(line);
    return ok;
}

static rot_rect selection(const rot_selector *s) {
    point a = s->anchor, b = s->tip;
    if (s->state == HOVER || (s->box_count && a.x == b.x && a.y == b.y)) {
        for (size_t i = 0; i < s->box_count; i++) {
            rot_rect r = s->boxes[i];
            if (b.x >= r.x && b.x - r.x < r.width && b.y >= r.y && b.y - r.y < r.height) {
                return r;
            }
        }
        return (rot_rect){0};
    }
    int64_t x = a.x < b.x ? a.x : b.x;
    int64_t y = a.y < b.y ? a.y : b.y;
    int64_t w = llabs(a.x - b.x) + 1, h = llabs(a.y - b.y) + 1;
    if (x < INT32_MIN || x > INT32_MAX || y < INT32_MIN || y > INT32_MAX || w > UINT32_MAX || h > UINT32_MAX) {
        return (rot_rect){0};
    }
    return (rot_rect){.x = (int32_t)x, .y = (int32_t)y, .width = (uint32_t)w, .height = (uint32_t)h};
}

static bool find_output(const ush_layer *layer, const char *name, ush_layer_output_info *out) {
    for (size_t i = 0; ush_layer_output_info_at(layer, i, out); i++) {
        if (!strcmp(out->name, name)) {
            return true;
        }
    }
    return false;
}

static int64_t follow_axis(int64_t v, int32_t was, uint32_t was_size, int32_t is, uint32_t size) {
    int64_t local = v - was;
    if (local >= 0 && local < was_size && local >= size) {
        local = (int64_t)size - 1;
    }
    return is + local;
}

static point follow(point p, const ush_layer_output_info *was, const ush_layer_output_info *is) {
    return (point){
        .x = follow_axis(p.x, was->logical_x, was->logical_w, is->logical_x, is->logical_w),
        .y = follow_axis(p.y, was->logical_y, was->logical_h, is->logical_y, is->logical_h),
    };
}

/* An output can move or change its size at any time. Both ends of the drag keep their places on their outputs, as the
 * layers that show them do. */
static void follow_outputs(rot_selector *s) {
    bool changed = false;
    for (size_t i = 0; i < s->count; i++) {
        ush_layer_output_info *was = &s->outputs[i], is;
        if (!find_output(s->layer, was->name, &is) || !is.logical_w || !is.logical_h ||
            (is.logical_x == was->logical_x && is.logical_y == was->logical_y && is.logical_w == was->logical_w &&
             is.logical_h == was->logical_h)) {
            continue;
        }
        if (i == s->pressed) {
            s->anchor = follow(s->anchor, was, &is);
        }
        if (i == s->hovered) {
            s->tip = follow(s->tip, was, &is);
        }
        *was = is;
        changed = true;
    }
    if (changed) {
        s->region = selection(s);
    }
}

static void on_pointer(void *data, const ush_layer_pointer_event *ev) {
    rot_selector *s = data;
    if (s->state == SELECTED || s->state == CANCELLED || ev->kind == USH_LAYER_POINTER_LEAVE ||
        ev->kind == USH_LAYER_POINTER_AXIS) {
        return;
    }
    if (ev->kind == USH_LAYER_POINTER_ENTER && s->cursor) {
        s->enter_serial = ev->serial;
        wp_cursor_shape_device_v1_set_shape(s->cursor, ev->serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CROSSHAIR);
    }
    follow_outputs(s);
    /* A button repeats the place of the last motion, which the output may have left since. */
    for (size_t i = 0; i < s->count && ev->kind != USH_LAYER_POINTER_BUTTON; i++) {
        if (ev->surface != s->targets[i].surface) {
            continue;
        }
        /* An implicit grab reports motion outside the original surface in its local coordinates. */
        point p = {
            .x = s->outputs[i].logical_x + (int64_t)floor(ev->x),
            .y = s->outputs[i].logical_y + (int64_t)floor(ev->y),
        };
        if (s->state == DRAG && s->move) {
            s->anchor.x += p.x - s->tip.x;
            s->anchor.y += p.y - s->tip.y;
        }
        s->tip = p;
        s->hovered = i;
        break;
    }
    if (ev->kind == USH_LAYER_POINTER_BUTTON && ev->button == BTN_RIGHT && ev->pressed) {
        s->state = CANCELLED;
        return;
    }
    bool left = ev->kind == USH_LAYER_POINTER_BUTTON && ev->button == BTN_LEFT;
    if (left && ev->pressed) {
        s->state = DRAG;
        s->anchor = s->tip;
        s->pressed = s->hovered;
    }
    s->region = selection(s);
    if (left && !ev->pressed && s->state == DRAG) {
        s->state = s->region.width ? SELECTED : HOVER;
    }
}

static void on_key(void *data, const ush_layer_key_event *ev) {
    rot_selector *s = data;
    if (ev->kind == USH_LAYER_KEY_KEY && ev->key == USH_KEY_ESCAPE && ev->pressed && s->state != SELECTED) {
        s->state = CANCELLED;
    } else if (ev->kind == USH_LAYER_KEY_KEY && ev->key == USH_KEY_SPACE) {
        s->move = ev->pressed;
    }
}

static int32_t clamp(int64_t value, int32_t limit) {
    return value < 0 ? 0 : value > limit ? limit : (int32_t)value;
}

static picture compose(const rot_selector *s, size_t i) {
    const ush_layer_output_info *o = &s->outputs[i];
    uint32_t w, h;
    ush_layer_surface_logical_size(s->targets[i].surface, &w, &h);
    rot_rect r = s->region;
    int64_t x = (int64_t)r.x - o->logical_x, y = (int64_t)r.y - o->logical_y;
    picture p = {
        .width = (int32_t)w,
        .height = (int32_t)h,
        .left = clamp(x, (int32_t)w),
        .top = clamp(y, (int32_t)h),
        .right = clamp(x + r.width, (int32_t)w),
        .bottom = clamp(y + r.height, (int32_t)h),
        .scale = ush_layer_surface_scale_num(s->targets[i].surface),
    };
    if (p.left >= p.right || p.top >= p.bottom) {
        p.left = p.top = p.right = p.bottom = 0;
        return p;
    }
    point tip = {.x = s->tip.x - o->logical_x, .y = s->tip.y - o->logical_y};
    if (tip.x >= 0 && tip.x < p.width && tip.y >= 0 && tip.y < p.height) {
        p.labelled = true;
        p.pointer = tip;
        p.region_width = r.width;
        p.region_height = r.height;
    }
    return p;
}

/* The screen darkens softly, and between boxes the hole glides. A drag follows the hand without delay. */
static void step(const rot_selector *s, view *v, picture *p) {
    int64_t now = rot_shelf_now();
    float ms = s->still ? 1e6f : v->moving ? fminf(50, (float)(now - v->stepped)) : 8;
    float aims[4] = {(float)p->left, (float)p->top, (float)p->right, (float)p->bottom};
    bool glide = s->box_count && s->state == HOVER && p->right && v->shown.right;
    v->stepped = now;
    v->dim = rot_approach(v->dim, DIM, 1, ms, 32);
    v->moving = v->dim != (float)DIM;
    for (int i = 0; i < 4; i++) {
        v->edges[i] = glide ? rot_approach(v->edges[i], aims[i], .5f, ms, 26) : aims[i];
        v->moving |= v->edges[i] != aims[i];
    }
    p->dim = (uint32_t)lroundf(v->dim);
    p->left = (int32_t)lroundf(v->edges[0]);
    p->top = (int32_t)lroundf(v->edges[1]);
    p->right = (int32_t)lroundf(v->edges[2]);
    p->bottom = (int32_t)lroundf(v->edges[3]);
}

static bool same_picture(const picture *a, const picture *b) {
    return a->width == b->width && a->height == b->height && a->left == b->left && a->top == b->top &&
           a->right == b->right && a->bottom == b->bottom && a->labelled == b->labelled &&
           a->pointer.x == b->pointer.x && a->pointer.y == b->pointer.y && a->region_width == b->region_width &&
           a->region_height == b->region_height && a->scale == b->scale && a->dim == b->dim;
}

/* An empty strip stays mapped as one clear pixel. Unmapping it makes Hyprland move the pointer focus and
 * show its own cursor, which a capture would include. */
static ush_layer_strip_spec strip(int32_t x, int32_t y, int32_t right, int32_t bottom, uint32_t dim) {
    if (x >= right || y >= bottom) {
        return (ush_layer_strip_spec){.width = 1, .height = 1, .visible = true};
    }
    return (ush_layer_strip_spec){
        .x = x,
        .y = y,
        .width = right - x,
        .height = bottom - y,
        .rgba = dim << 24,
        .visible = true,
    };
}

static bool place_strips(view *v, ush_layer_surface *surface, const ush_layer_strip_spec specs[STRIPS]) {
    for (size_t i = 0; i < STRIPS; i++) {
        const ush_layer_strip_spec *a = &specs[i], *b = &v->specs[i];
        if (!v->strips[i]) {
            if (ush_layer_strip_open(surface, a, &v->strips[i]) != USH_OK) {
                return false;
            }
        } else if ((a->x != b->x || a->y != b->y || a->width != b->width || a->height != b->height ||
                    a->rgba != b->rgba) &&
                   ush_layer_strip_update(v->strips[i], a) != USH_OK) {
            return false;
        }
        v->specs[i] = *a;
    }
    return true;
}

/* A face costs more to set up than all else here, so the one that draws the text also measures it. */
static bool measure(const view *v, const char *text, float size, float *width, float *line) {
    umber_text_caret_rect end = {0};
    uint32_t n = (uint32_t)strlen(text);
    if (!umber_cpu_text_caret(ush_layer_cpu_target_cpu(v->text), text, n, size, 400, 0, n, &end)) {
        return false;
    }
    *width = floorf(end.x);
    *line = umber_measure(ush_layer_cpu_target_measure_core(v->text), "", 0, size, 400, 0, 0, NULL, 0).line;
    return true;
}

static float text_size(const view *v) {
    return roundf(14 * ush_layer_surface_scale(v->label));
}

/* Draw every character a size can have where nobody sees it, so that the first label waits for no hinter. */
static bool warm(const view *v) {
    static const char text[] = "0123456789 x";
    umber_command cmd = {
        .kind = UMBER_TEXT,
        .w = LABEL_WIDTH,
        .h = LABEL_HEIGHT,
        .colour = UINT32_MAX,
        .p = {text_size(v), 400},
        .length = sizeof text - 1,
        .text = text,
    };
    uint8_t *pixels = calloc((size_t)LABEL_WIDTH * LABEL_HEIGHT, 4);
    bool ok = pixels && umber_cpu_draw(ush_layer_cpu_target_cpu(v->text), &(umber_frame){.commands = &cmd, .count = 1},
                                       pixels, LABEL_WIDTH, LABEL_HEIGHT);
    free(pixels);
    return ok;
}

/* Output I gets its label once, when the pointer enters it. */
static bool open_label(rot_selector *s, size_t i) {
    view *v = &s->views[i];
    if (v->text) {
        return true;
    }
    if (!s->fonts.count && !rot_layer_font(&s->fonts)) {
        return false;
    }
    ush_layer_cpu_config cpu = {.transparent = true, .faces = s->fonts.faces, .face_count = 1};
    return ush_layer_child_open(s->targets[i].surface, 0, 0, LABEL_WIDTH, LABEL_HEIGHT, &v->label) == USH_OK &&
           ush_layer_surface_set_input_region(v->label, USH_LAYER_INPUT_NONE, NULL, 0) == USH_OK &&
           ush_layer_surface_open_cpu_target(v->label, &cpu, &v->text) == USH_OK && warm(v);
}

static bool draw_label(rot_selector *s, size_t i, const picture *p) {
    view *v = &s->views[i];
    if (!p->labelled) {
        return !v->shown.labelled || ush_layer_cpu_target_draw(v->text, &(umber_frame){0}) == USH_OK;
    }
    char text[32];
    int n = snprintf(text, sizeof text, "%u x %u", p->region_width, p->region_height);
    float w, h;
    if (n <= 0 || (size_t)n >= sizeof text || !open_label(s, i) || !measure(v, text, text_size(v), &w, &h)) {
        return false;
    }
    float scale = ush_layer_surface_scale(v->label);
    w += 16 * scale;
    h += 8 * scale;
    float x = fmaxf(0, fminf((float)p->width * scale - w, (float)(p->pointer.x + 12) * scale));
    float y = (float)(p->pointer.y + 16) * scale;
    if (y + h > (float)p->height * scale) {
        y = fmaxf(0, (float)(p->pointer.y - 16) * scale - h);
    }
    /* The box moves inside its surface near an edge, because a compositor may clip a child to its parent. */
    int32_t left = clamp((int64_t)floorf(x / scale), p->width > LABEL_WIDTH ? p->width - LABEL_WIDTH : 0);
    int32_t top = clamp((int64_t)floorf(y / scale), p->height > LABEL_HEIGHT ? p->height - LABEL_HEIGHT : 0);
    x = roundf(x - (float)left * scale);
    y = roundf(y - (float)top * scale);
    umber_command cmds[] = {
        {.kind = UMBER_FILL, .x = x, .y = y, .w = w, .h = h, .colour = 0xF026201CU},
        {
            .kind = UMBER_TEXT,
            .x = x + 8 * scale,
            .y = y + 4 * scale,
            .w = w,
            .h = h,
            .colour = UINT32_MAX,
            .p = {text_size(v), 400},
            .length = (uint32_t)n,
            .text = text,
        },
    };
    return ush_layer_surface_request_geometry(v->label, left, top, LABEL_WIDTH, LABEL_HEIGHT) == USH_OK &&
           ush_layer_cpu_target_draw(v->text, &(umber_frame){.commands = cmds, .count = 2}) == USH_OK;
}

/* The strips and their parent share one flush after the label, whose own draw flushes. */
static bool draw(rot_selector *s, size_t i, const picture *p) {
    view *v = &s->views[i];
    ush_layer_surface *surface = s->targets[i].surface;
    const ush_layer_strip_spec specs[STRIPS] = {
        strip(0, 0, p->width, p->top, p->dim),
        strip(0, p->bottom, p->width, p->height, p->dim),
        strip(0, p->top, p->left, p->bottom, p->dim),
        strip(p->right, p->top, p->width, p->bottom, p->dim),
    };
    if (!draw_label(s, i, p) || !place_strips(v, surface, specs) ||
        ush_layer_surface_request_frame(surface) != USH_OK || ush_layer_surface_commit(surface) != USH_OK) {
        return false;
    }
    v->shown = *p;
    return ush_layer_flush(s->layer) != USH_ERR_IO;
}

static bool hide(rot_selector *s, size_t i) {
    ush_layer_strip_spec specs[STRIPS];
    for (size_t j = 0; j < STRIPS; j++) {
        specs[j] = strip(0, 0, 0, 0, 0);
    }
    return draw_label(s, i, &(picture){0}) && place_strips(&s->views[i], s->targets[i].surface, specs);
}

/* One frame per callback: while one is owed, the pointer moves on and only its latest position is drawn. */
static bool draw_changes(rot_selector *s) {
    follow_outputs(s);
    for (size_t i = 0; i < s->count; i++) {
        ush_layer_surface *surface = s->targets[i].surface;
        if (ush_layer_surface_is_closed(surface)) {
            return false;
        }
        if (ush_layer_surface_frame_pending(surface)) {
            continue;
        }
        view *v = &s->views[i];
        picture p = compose(s, i);
        step(s, v, &p);
        /* A step can be too small to see, and the frame it asks for brings the next one. */
        if ((v->moving || !same_picture(&p, &v->shown)) && !draw(s, i, &p)) {
            return false;
        }
    }
    return true;
}

static void on_global(void *data, struct wl_registry *registry, uint32_t name, const char *iface, uint32_t version) {
    (void)version;
    rot_selector *s = data;
    if (!strcmp(iface, wp_presentation_interface.name)) {
        s->presentation = wl_registry_bind(registry, name, &wp_presentation_interface, 1);
    } else if (!strcmp(iface, wl_seat_interface.name) && !s->seat) {
        s->seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
    } else if (!strcmp(iface, wp_cursor_shape_manager_v1_interface.name)) {
        s->shapes = wl_registry_bind(registry, name, &wp_cursor_shape_manager_v1_interface, 1);
    }
}

static void on_remove(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data;
    (void)registry;
    (void)name;
}

static bool connect_layer(rot_selector *s) {
    static const struct wl_registry_listener globals = {
        .global = on_global,
        .global_remove = on_remove,
    };
    if (ush_layer_open(NULL, &s->layer) != USH_OK) {
        return false;
    }
    struct wl_registry *reg = wl_display_get_registry(ush_layer_wl_display(s->layer));
    if (!reg) {
        return false;
    }
    bool ok = wl_registry_add_listener(reg, &globals, s) == 0 && ush_layer_roundtrip(s->layer) == USH_OK;
    wl_registry_destroy(reg);
    return ok && ush_layer_has_shell(s->layer) && ush_layer_has_subcompositor(s->layer) && s->presentation;
}

static bool open_outputs(rot_selector *s) {
    size_t count = ush_layer_output_count(s->layer);
    s->targets = calloc(count, sizeof *s->targets);
    s->outputs = calloc(count, sizeof *s->outputs);
    s->views = calloc(count, sizeof *s->views);
    if (!count || !s->targets || !s->outputs || !s->views) {
        return false;
    }
    s->count = s->hovered = s->pressed = count;
    if (s->shapes && s->seat && ush_layer_has_cursor_shape(s->layer)) {
        s->pointer = wl_seat_get_pointer(s->seat);
        if (s->pointer) {
            s->cursor = wp_cursor_shape_manager_v1_get_pointer(s->shapes, s->pointer);
        }
    }
    ush_layer_set_pointer_callback(s->layer, on_pointer, s);
    ush_layer_set_keyboard_callback(s->layer, on_key, s);
    for (size_t i = 0; i < count; i++) {
        ush_layer_output_info *o = &s->outputs[i];
        if (!ush_layer_output_info_at(s->layer, i, o) || (!o->name[0] && count > 1)) {
            return false;
        }
        ush_layer_surface_config config = {
            .namespace_name = "rotulus-select",
            .output_name = o->name[0] ? o->name : NULL,
            .plane = USH_LAYER_OVERLAY,
            .anchor = USH_LAYER_ANCHOR_TOP | USH_LAYER_ANCHOR_BOTTOM | USH_LAYER_ANCHOR_LEFT | USH_LAYER_ANCHOR_RIGHT,
            .exclusive_zone = -1,
            .keyboard = USH_LAYER_KEYBOARD_EXCLUSIVE,
            .input_mode = USH_LAYER_INPUT_FULL,
        };
        if (ush_layer_surface_open(s->layer, &config, &s->targets[i].surface) != USH_OK) {
            return false;
        }
    }
    if (ush_layer_roundtrip(s->layer) != USH_OK) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        if (!ush_layer_surface_is_configured(s->targets[i].surface)) {
            return false;
        }
    }
    return true;
}

void rot_selector_close(rot_selector *s) {
    if (!s) {
        return;
    }
    for (size_t i = 0; i < s->count; i++) {
        for (size_t j = 0; j < STRIPS; j++) {
            ush_layer_strip_close(s->views[i].strips[j]);
        }
        ush_layer_cpu_target_close(s->views[i].text);
        ush_layer_surface_close(s->targets[i].surface);
    }
    if (s->cursor) {
        wp_cursor_shape_device_v1_destroy(s->cursor);
    }
    if (s->pointer) {
        wl_pointer_destroy(s->pointer);
    }
    if (s->shapes) {
        wp_cursor_shape_manager_v1_destroy(s->shapes);
    }
    if (s->seat) {
        wl_seat_destroy(s->seat);
    }
    if (s->presentation) {
        wp_presentation_destroy(s->presentation);
    }
    ush_layer_close(s->layer);
    ush_font_set_deinit(&s->fonts);
    free(s->targets);
    free(s->outputs);
    free(s->views);
    free(s->boxes);
    free(s);
}

static bool select_and_clear(rot_selector *s) {
    if (!open_outputs(s)) {
        return false;
    }
    while (s->state == HOVER || s->state == DRAG) {
        if (s->state == DRAG && s->hook.pressed) {
            s->hook.pressed(s->hook.data);
            s->hook.pressed = NULL;
        }
        if (!draw_changes(s) || (s->hovered < s->count && !open_label(s, s->hovered))) {
            return false;
        }
        if (rot_sig_cancel_requested() || rot_sig_finish_requested()) {
            s->state = CANCELLED;
        } else if (!rot_layer_wait(s->layer, rot_sig_fd(), -1) && !rot_sig_cancel_requested() &&
                   !rot_sig_finish_requested()) {
            return false;
        }
    }
    if (s->cursor && s->enter_serial) {
        wl_pointer_set_cursor(s->pointer, s->enter_serial, NULL, 0, 0);
    }
    for (size_t i = 0; i < s->count; i++) {
        const ush_layer_output_info *o = &s->outputs[i];
        rot_rect r = s->region;
        s->targets[i].captured =
            s->state != SELECTED ||
            ((int64_t)r.x < (int64_t)o->logical_x + o->logical_w && (int64_t)r.x + r.width > o->logical_x &&
             (int64_t)r.y < (int64_t)o->logical_y + o->logical_h && (int64_t)r.y + r.height > o->logical_y);
        if (!hide(s, i)) {
            return false;
        }
    }
    bool cleared = rot_layer_clear_presented(s->layer, s->presentation, s->targets, s->count,
                                             s->state == SELECTED ? rot_sig_fd() : -1);
    follow_outputs(s);
    return cleared && s->state == SELECTED && s->region.width;
}

int rot_select_region(const rot_cli_opts *opts, const rot_config *cfg, char *geometry, size_t cap, rot_rect *out,
                      rot_selector **selector, const rot_select_hook *hook) {
    rot_selector *s = calloc(1, sizeof *s);
    if (!s) {
        return 2;
    }
    if (hook) {
        s->hook = *hook;
    }
    s->still = !cfg->motion;
    if (cfg->select_slurp || !connect_layer(s)) {
        rot_selector_close(s);
        rot_slurp_status st = rot_cli_resolve_slurp(opts->recent_capture, opts->boxes, geometry, cap, out);
        if (st != ROT_SLURP_OK) {
            return rot_report_slurp_failure(st);
        }
        *selector = NULL;
        return 0;
    }
    if (opts->boxes && !read_boxes(s, opts->boxes)) {
        fprintf(stderr, "rotulus: could not read selection boxes\n");
        rot_selector_close(s);
        return rot_sig_cancel_requested() ? 130 : 2;
    }
    if (!select_and_clear(s) || rot_sig_cancel_requested() || rot_sig_finish_requested()) {
        bool cancelled = s->state == CANCELLED || rot_sig_cancel_requested() || rot_sig_finish_requested();
        fprintf(stderr, "rotulus: region selection %s\n", cancelled ? "cancelled" : "failed");
        rot_selector_close(s);
        return cancelled ? 130 : 2;
    }
    rot_rect r = s->region;
    int n = snprintf(geometry, cap, "%d,%d %ux%u", r.x, r.y, r.width, r.height);
    if (n <= 0 || (size_t)n >= cap) {
        rot_selector_close(s);
        return 2;
    }
    *selector = s;
    *out = r;
    return 0;
}
