#include "shelf_layer.h"

#include <stdio.h>
#include <string.h>

#include <wayland-client.h>

#include "presentation-time-client-protocol.h"
#include "shelf_skin.h"

static void global(void *data, struct wl_registry *registry, uint32_t name, const char *iface, uint32_t version) {
    (void)version;
    rot_shelf_layer *layer = data;
    if (!strcmp(iface, wp_presentation_interface.name)) {
        layer->presentation = wl_registry_bind(registry, name, &wp_presentation_interface, 1);
    }
}

static void removed(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data;
    (void)registry;
    (void)name;
}

bool rot_shelf_layer_open(rot_shelf_layer *layer) {
    static const struct wl_registry_listener listener = {
        .global = global,
        .global_remove = removed,
    };
    if (ush_layer_open(NULL, &layer->host) != USH_OK) {
        return false;
    }
    struct wl_registry *reg = wl_display_get_registry(ush_layer_wl_display(layer->host));
    if (!reg) {
        return false;
    }
    bool ok = !wl_registry_add_listener(reg, &listener, layer) && ush_layer_roundtrip(layer->host) == USH_OK;
    wl_registry_destroy(reg);
    return ok && layer->presentation && ush_layer_has_shell(layer->host);
}

void rot_shelf_layer_close(rot_shelf_layer *layer) {
    if (layer->presentation) {
        wp_presentation_destroy(layer->presentation);
    }
    ush_layer_close(layer->host);
}

void rot_shelf_view_close(rot_shelf_view *view) {
    ush_layer_cpu_target_close(view->target.cpu);
    ush_layer_surface_close(view->target.surface);
    *view = (rot_shelf_view){0};
}

bool rot_shelf_layer_focus(rot_shelf_layer *layer, char *name, size_t cap) {
    ush_layer_surface_config config = {
        .namespace_name = "rotulus-shelf-place",
        .plane = USH_LAYER_OVERLAY,
        .anchor = USH_LAYER_ANCHOR_TOP | USH_LAYER_ANCHOR_LEFT,
        .width = 1,
        .height = 1,
        .exclusive_zone = -1,
        .keyboard = USH_LAYER_KEYBOARD_NONE,
        .input_mode = USH_LAYER_INPUT_NONE,
    };
    rot_shelf_view probe = {.host = layer->host};
    const char *found = NULL;
    if (ush_layer_surface_open(layer->host, &config, &probe.target.surface) == USH_OK &&
        ush_layer_roundtrip(layer->host) == USH_OK && ush_layer_surface_is_configured(probe.target.surface) &&
        rot_shelf_view_dress(layer, &probe) &&
        ush_layer_cpu_target_draw(probe.target.cpu, &(umber_frame){0}) == USH_OK) {
        int64_t left, end = rot_shelf_now() + 500;
        while (!found && (left = end - rot_shelf_now()) > 0 && rot_layer_wait(layer->host, -1, (int)left)) {
            found = ush_layer_surface_output_name(probe.target.surface);
        }
    }
    int n = found ? snprintf(name, cap, "%s", found) : -1;
    rot_shelf_view_close(&probe);
    return n > 0 && (size_t)n < cap;
}

bool rot_shelf_view_begin(rot_shelf_layer *layer, rot_shelf_view *view, const ush_layer_output_info *output,
                          ush_layer_rect bounds, const char *name) {
    ush_layer_surface_config config = {
        .namespace_name = name,
        .output_name = output->name,
        .plane = USH_LAYER_OVERLAY,
        .anchor = USH_LAYER_ANCHOR_TOP | USH_LAYER_ANCHOR_LEFT,
        .margins = {.left = bounds.x, .top = bounds.y},
        .width = (uint32_t)bounds.width,
        .height = (uint32_t)bounds.height,
        .exclusive_zone = -1,
        .keyboard = USH_LAYER_KEYBOARD_NONE,
        .input_mode = USH_LAYER_INPUT_NONE,
    };
    view->host = layer->host;
    view->order = ++layer->opened;
    view->output = *output;
    view->left = bounds.x;
    view->top = bounds.y;
    return ush_layer_surface_open(layer->host, &config, &view->target.surface) == USH_OK;
}

bool rot_shelf_view_open(rot_shelf_layer *layer, rot_shelf_view *view, const ush_layer_output_info *output,
                         ush_layer_rect bounds, const char *name) {
    return rot_shelf_view_begin(layer, view, output, bounds, name) && ush_layer_roundtrip(layer->host) == USH_OK &&
           ush_layer_surface_is_configured(view->target.surface) && rot_shelf_view_dress(layer, view);
}

bool rot_shelf_view_dress(rot_shelf_layer *layer, rot_shelf_view *view) {
    ush_layer_cpu_target_close(view->target.cpu);
    view->target.cpu = NULL;
    ush_font_set fonts;
    if (!rot_layer_font(&fonts)) {
        return false;
    }
    view->skin = layer->skin;
    int n = layer->skin->fonts;
    umber_face faces[3] = {layer->skin->faces[0], layer->skin->faces[1]};
    faces[n] = fonts.faces[0];
    faces[n].family = n;
    faces[n].group = 0;
    ush_layer_cpu_config cpu = {.transparent = true, .faces = faces, .face_count = n + 1};
    bool ok = ush_layer_surface_open_cpu_target(view->target.surface, &cpu, &view->target.cpu) == USH_OK;
    ush_font_set_deinit(&fonts);
    return ok;
}

static bool needs_feedback(const rot_shelf_bus *bus, const ush_layer_output_info *output) {
    rot_rect bounds = {
        .x = output->logical_x,
        .y = output->logical_y,
        .width = output->logical_w,
        .height = output->logical_h,
    };
    for (size_t i = 0; i < ROT_SHELF_CLIENTS; i++) {
        const rot_shelf_peer *p = &bus->peers[i];
        if (p->pending && (p->request.op == ROT_SHELF_HIDE || rot_shelf_intersects(p->request.region, bounds))) {
            return true;
        }
    }
    return false;
}

bool rot_shelf_clear(rot_shelf_layer *layer, rot_shelf_view **views, size_t count, const rot_shelf_bus *bus) {
    rot_layer_target targets[2];
    size_t n = 0;
    if (count > sizeof targets / sizeof *targets) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        rot_shelf_view *v = views[i];
        bool captured = needs_feedback(bus, &v->output);
        if (v->drawn || (!v->confirmed && captured)) {
            v->target.captured = captured;
            targets[n++] = v->target;
            v->drawn = false;
            v->confirmed = false;
        }
    }
    if (n && !rot_layer_clear_presented(layer->host, layer->presentation, targets, n, -1)) {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        views[i]->confirmed |= views[i]->target.captured;
    }
    return true;
}
