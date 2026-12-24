#include "overlay.h"
#include "overlay_geom.h"

#include <stdlib.h>

#include <umber-shell/layer.h>

struct rot_overlay {
    ush_layer *layer;
    ush_layer_surface *surface;
    ush_layer_strip *strips[ROT_OVERLAY_STRIP_COUNT];
    ush_layer_strip_spec specs[ROT_OVERLAY_STRIP_COUNT];
    uint32_t locked_rgba;
    uint32_t lost_rgba;
    bool locked;
};

static bool compute_border_specs(rot_rect region, uint32_t bw, uint32_t rgba,
                                 ush_layer_strip_spec out[ROT_OVERLAY_STRIP_COUNT]) {
    rot_overlay_rect rects[ROT_OVERLAY_STRIP_COUNT];
    if (!rot_overlay_compute_rects(region, bw, rects)) {
        return false;
    }
    for (size_t i = 0; i < ROT_OVERLAY_STRIP_COUNT; ++i) {
        out[i] = (ush_layer_strip_spec){
            .x = rects[i].x,
            .y = rects[i].y,
            .width = rects[i].width,
            .height = rects[i].height,
            .rgba = rot_overlay_strip_rgba(rgba),
            .visible = true,
        };
    }
    return true;
}

rot_status rot_overlay_open(const char *output_name, rot_rect local_region, uint32_t border_width, uint32_t locked_rgba,
                            uint32_t lost_rgba, rot_overlay **out) {
    if (out == NULL || border_width == 0U || local_region.width == 0U || local_region.height == 0U) {
        return ROT_ERR_INVALID_ARG;
    }
    ush_layer_strip_spec initial_specs[ROT_OVERLAY_STRIP_COUNT];
    if (!compute_border_specs(local_region, border_width, locked_rgba, initial_specs)) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_overlay *ov = calloc(1, sizeof *ov);
    if (ov == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    ov->locked_rgba = locked_rgba;
    ov->lost_rgba = lost_rgba;
    ov->locked = true;
    for (size_t i = 0; i < ROT_OVERLAY_STRIP_COUNT; ++i) {
        ov->specs[i] = initial_specs[i];
    }

    if (ush_layer_open(NULL, &ov->layer) != USH_OK || ush_layer_roundtrip(ov->layer) != USH_OK) {
        rot_overlay_close(ov);
        return ROT_ERR_WAYLAND;
    }
    if (!ush_layer_has_shell(ov->layer) || !ush_layer_has_subcompositor(ov->layer) || !ush_layer_has_shm(ov->layer)) {
        rot_overlay_close(ov);
        return ROT_ERR_UNSUPPORTED;
    }

    ush_layer_surface_config cfg = ush_layer_surface_config_default();
    cfg.namespace_name = "rotulus-overlay";
    cfg.output_name = (output_name != NULL && output_name[0] != '\0') ? output_name : NULL;
    cfg.plane = USH_LAYER_OVERLAY;
    cfg.anchor = USH_LAYER_ANCHOR_TOP | USH_LAYER_ANCHOR_BOTTOM | USH_LAYER_ANCHOR_LEFT | USH_LAYER_ANCHOR_RIGHT;
    cfg.width = 0U;
    cfg.height = 0U;
    cfg.exclusive_zone = -1;
    cfg.keyboard = USH_LAYER_KEYBOARD_NONE;
    cfg.input_mode = USH_LAYER_INPUT_NONE;

    ush_status st = ush_layer_surface_open(ov->layer, &cfg, &ov->surface);
    /* Fall back only when a single output exists so multi-monitor overlays never land on the wrong display. */
    if (st == USH_ERR_UNAVAILABLE && cfg.output_name != NULL && ush_layer_output_count(ov->layer) == 1U) {
        cfg.output_name = NULL;
        st = ush_layer_surface_open(ov->layer, &cfg, &ov->surface);
    }
    if (st != USH_OK || ush_layer_roundtrip(ov->layer) != USH_OK) {
        rot_overlay_close(ov);
        return ROT_ERR_WAYLAND;
    }
    if (!ush_layer_surface_is_configured(ov->surface)) {
        if (ush_layer_roundtrip(ov->layer) != USH_OK || !ush_layer_surface_is_configured(ov->surface)) {
            rot_overlay_close(ov);
            return ROT_ERR_WAYLAND;
        }
    }

    for (size_t i = 0; i < ROT_OVERLAY_STRIP_COUNT; ++i) {
        if (ush_layer_strip_open(ov->surface, &ov->specs[i], &ov->strips[i]) != USH_OK) {
            rot_overlay_close(ov);
            return ROT_ERR_WAYLAND;
        }
    }
    if (ush_layer_surface_commit(ov->surface) != USH_OK || ush_layer_flush(ov->layer) == USH_ERR_IO) {
        rot_overlay_close(ov);
        return ROT_ERR_WAYLAND;
    }

    *out = ov;
    return ROT_OK;
}

void rot_overlay_set_locked(rot_overlay *ov, bool locked) {
    if (ov == NULL || ov->locked == locked) {
        return;
    }
    ov->locked = locked;
    uint32_t rgba = rot_overlay_strip_rgba(locked ? ov->locked_rgba : ov->lost_rgba);
    for (size_t i = 0; i < ROT_OVERLAY_STRIP_COUNT; ++i) {
        ov->specs[i].rgba = rgba;
        ush_layer_strip_update(ov->strips[i], &ov->specs[i]);
    }
    ush_layer_surface_commit(ov->surface);
    ush_layer_flush(ov->layer);
}

void rot_overlay_poll(rot_overlay *ov) {
    if (ov == NULL || ov->layer == NULL) {
        return;
    }
    ush_layer_flush(ov->layer);
    ush_layer_dispatch(ov->layer);
}

void rot_overlay_close(rot_overlay *ov) {
    if (ov == NULL) {
        return;
    }
    for (size_t i = 0; i < ROT_OVERLAY_STRIP_COUNT; ++i) {
        ush_layer_strip_close(ov->strips[i]);
    }
    ush_layer_surface_close(ov->surface);
    if (ov->layer != NULL) {
        ush_layer_flush(ov->layer);
        ush_layer_close(ov->layer);
    }
    free(ov);
}
