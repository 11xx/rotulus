#define _GNU_SOURCE
#include "selector.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <linux/input-event-codes.h>
#include <umber-shell/plat.h>
#include <wayland-client.h>

#include "cli_capture.h"
#include "cli_signals.h"
#include "cursor-shape-v1-client-protocol.h"
#include "layer_clear.h"
#include "presentation-time-client-protocol.h"

typedef struct point {
    int64_t x, y;
} point;

typedef enum phase {
    HOVER,
    DRAG,
    SELECTED,
    CANCELLED,
} phase;

struct rot_selector {
    ush_layer *layer;
    struct wp_presentation *presentation;
    struct wl_seat *seat;
    struct wl_pointer *pointer;
    uint32_t enter_serial;
    struct wp_cursor_shape_manager_v1 *shapes;
    struct wp_cursor_shape_device_v1 *cursor;
    rot_layer_target *targets;
    ush_layer_output_info *outputs;
    size_t count;
    rot_rect *boxes;
    size_t box_count;
    phase state;
    bool move;
    point anchor, tip;
    rot_rect region;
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
    for (size_t i = 0; i < s->count; i++) {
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
    }
    s->region = selection(s);
    if (left && !ev->pressed && s->state == DRAG) {
        s->state = s->region.width ? SELECTED : HOVER;
    }
    for (size_t i = 0; i < s->count; i++) {
        ush_layer_surface_mark_dirty(s->targets[i].surface);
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

static umber_command dim(float x, float y, float w, float h) {
    return (umber_command){.kind = UMBER_FILL, .x = x, .y = y, .w = w, .h = h, .colour = 0x68000000U};
}

static float edge(int64_t value, float scale, float limit) {
    return fminf(limit, fmaxf(0, roundf((float)value * scale)));
}

static bool draw(const rot_selector *s, size_t i) {
    const rot_layer_target *t = &s->targets[i];
    const ush_layer_output_info *o = &s->outputs[i];
    uint32_t pw, ph;
    ush_layer_surface_pixel_size(t->surface, &pw, &ph);
    float w = (float)pw, h = (float)ph, scale = ush_layer_surface_scale(t->surface);
    rot_rect r = s->region;
    int64_t x = (int64_t)r.x - o->logical_x, y = (int64_t)r.y - o->logical_y;
    float l = edge(x, scale, w), top = edge(y, scale, h);
    float right = edge(x + r.width, scale, w), bottom = edge(y + r.height, scale, h);
    if (l >= right || top >= bottom) {
        return ush_layer_cpu_target_draw(t->cpu, &(umber_frame){.clear = 0x68000000U}) == USH_OK;
    }
    umber_command cmds[6] = {
        dim(0, 0, w, top),
        dim(0, bottom, w, h - bottom),
        dim(0, top, l, bottom - top),
        dim(right, top, w - right, bottom - top),
    };
    umber_frame frame = {.commands = cmds, .count = 4};
    char label[32];
    int64_t px = s->tip.x - o->logical_x, py = s->tip.y - o->logical_y;
    if (px >= 0 && px < o->logical_w && py >= 0 && py < o->logical_h) {
        int n = snprintf(label, sizeof label, "%u x %u", r.width, r.height);
        if (n <= 0 || (size_t)n >= sizeof label) {
            return false;
        }
        float size = roundf(14 * scale);
        umber_extent ext =
            umber_measure(ush_layer_cpu_target_measure_core(t->cpu), label, (uint32_t)n, size, 400, 0, 0, NULL, 0);
        float bw = ext.width + 16 * scale, bh = ext.line + 8 * scale;
        float bx = fmaxf(0, fminf(w - bw, ((float)px + 12) * scale));
        float by = ((float)py + 16) * scale;
        if (by + bh > h) {
            by = fmaxf(0, ((float)py - 16) * scale - bh);
        }
        cmds[4] = (umber_command){
            .kind = UMBER_FILL,
            .x = bx,
            .y = by,
            .w = bw,
            .h = bh,
            .colour = 0xF026201CU,
        };
        cmds[5] = (umber_command){
            .kind = UMBER_TEXT,
            .x = bx + 8 * scale,
            .y = by + 4 * scale,
            .w = bw,
            .h = bh,
            .colour = UINT32_MAX,
            .p = {size, 400},
            .length = (uint32_t)n,
            .text = label,
        };
        frame.count = 6;
    }
    return ush_layer_cpu_target_draw(t->cpu, &frame) == USH_OK;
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
    return ok && ush_layer_has_shell(s->layer) && s->presentation;
}

static bool open_outputs(rot_selector *s) {
    size_t count = ush_layer_output_count(s->layer);
    s->targets = calloc(count, sizeof *s->targets);
    s->outputs = calloc(count, sizeof *s->outputs);
    if (!count || !s->targets || !s->outputs) {
        return false;
    }
    s->count = count;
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
    ush_font_set fonts = {0};
    ush_font_discover_config local = {.skip_fontconfig = true};
    if (ush_fonts_discover(&local, &fonts) != USH_OK || !fonts.count) {
        ush_font_set_deinit(&fonts);
        if (ush_fonts_discover(NULL, &fonts) != USH_OK || !fonts.count) {
            ush_font_set_deinit(&fonts);
            return false;
        }
    }
    ush_layer_cpu_config cpu = {.transparent = true, .faces = fonts.faces, .face_count = 1};
    bool ok = true;
    for (size_t i = 0; i < count; i++) {
        rot_layer_target *t = &s->targets[i];
        if (!ush_layer_surface_is_configured(t->surface) ||
            ush_layer_surface_open_cpu_target(t->surface, &cpu, &t->cpu) != USH_OK) {
            ok = false;
            break;
        }
        ush_layer_surface_mark_dirty(t->surface);
    }
    ush_font_set_deinit(&fonts);
    return ok;
}

void rot_selector_close(rot_selector *s) {
    if (!s) {
        return;
    }
    for (size_t i = 0; i < s->count; i++) {
        ush_layer_cpu_target_close(s->targets[i].cpu);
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
    free(s->targets);
    free(s->outputs);
    free(s->boxes);
    free(s);
}

static bool select_and_clear(rot_selector *s) {
    if (!open_outputs(s)) {
        return false;
    }
    while (s->state == HOVER || s->state == DRAG) {
        for (size_t i = 0; i < s->count; i++) {
            ush_layer_surface *surface = s->targets[i].surface;
            if (ush_layer_surface_is_closed(surface)) {
                return false;
            }
            if (ush_layer_surface_is_dirty(surface)) {
                if (!draw(s, i)) {
                    return false;
                }
                ush_layer_surface_clear_dirty(surface);
            }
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
    }
    bool cleared = rot_layer_clear_presented(s->layer, s->presentation, s->targets, s->count);
    return cleared && s->state == SELECTED;
}

int rot_select_region(const rot_cli_opts *opts, const rot_config *cfg, char *geometry, size_t cap, rot_rect *out,
                      rot_selector **selector) {
    rot_selector *s = calloc(1, sizeof *s);
    if (!s) {
        return 2;
    }
    if (cfg->select_slurp || !connect_layer(s)) {
        rot_selector_close(s);
        rot_slurp_status st = rot_cli_resolve_slurp(!strcmp(opts->cmd, "snip"), opts->boxes, geometry, cap, out);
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
