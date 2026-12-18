#include "overlay.h"

#include <stdlib.h>

#include <umber-shell/layer.h>

enum {
    STRIP_COUNT = 4,
    OUTWARD_GAP_PX = 1,
};

struct rot_overlay {
    ush_layer *layer;
    ush_layer_surface *surface;
    ush_layer_strip *strips[STRIP_COUNT];
    ush_layer_strip_spec specs[STRIP_COUNT];
    uint32_t locked_rgba;
    uint32_t lost_rgba;
    bool locked;
};

static void compute_border_specs(rot_rect region, uint32_t bw, uint32_t rgba, ush_layer_strip_spec out[STRIP_COUNT]) {
    /* Place all 4 strips outside the capture region with a 1px gap so fractional
       scaling never bleeds border pixels into captured frames. */
    int32_t pad = (int32_t)bw + OUTWARD_GAP_PX;
    int32_t x0 = region.x - pad;
    int32_t y0 = region.y - pad;
    int32_t full_w = (int32_t)region.width + 2 * pad;
    int32_t side_y = region.y - OUTWARD_GAP_PX;
    int32_t side_h = (int32_t)region.height + 2 * OUTWARD_GAP_PX;

    out[0] = (ush_layer_strip_spec){
        .x = x0,
        .y = y0,
        .width = full_w,
        .height = (int32_t)bw,
        .rgba = rgba,
        .visible = true,
    };
    out[1] = (ush_layer_strip_spec){
        .x = x0,
        .y = region.y + (int32_t)region.height + OUTWARD_GAP_PX,
        .width = full_w,
        .height = (int32_t)bw,
        .rgba = rgba,
        .visible = true,
    };
    out[2] = (ush_layer_strip_spec){
        .x = x0,
        .y = side_y,
        .width = (int32_t)bw,
        .height = side_h,
        .rgba = rgba,
        .visible = true,
    };
    out[3] = (ush_layer_strip_spec){
        .x = region.x + (int32_t)region.width + OUTWARD_GAP_PX,
        .y = side_y,
        .width = (int32_t)bw,
        .height = side_h,
        .rgba = rgba,
        .visible = true,
    };
}

rot_status rot_overlay_open(const char *output_name, rot_rect local_region, uint32_t border_width, uint32_t locked_rgba,
                            uint32_t lost_rgba, rot_overlay **out) {
    if (out == NULL || border_width == 0U || local_region.width == 0U || local_region.height == 0U) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_overlay *ov = calloc(1, sizeof *ov);
    if (ov == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    ov->locked_rgba = locked_rgba;
    ov->lost_rgba = lost_rgba;
    ov->locked = true;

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

    if (ush_layer_surface_open(ov->layer, &cfg, &ov->surface) != USH_OK || ush_layer_roundtrip(ov->layer) != USH_OK) {
        rot_overlay_close(ov);
        return ROT_ERR_WAYLAND;
    }

    compute_border_specs(local_region, border_width, locked_rgba, ov->specs);
    for (size_t i = 0; i < STRIP_COUNT; ++i) {
        if (ush_layer_strip_open(ov->surface, &ov->specs[i], &ov->strips[i]) != USH_OK) {
            rot_overlay_close(ov);
            return ROT_ERR_WAYLAND;
        }
    }
    ush_layer_surface_commit(ov->surface);
    ush_layer_flush(ov->layer);

    *out = ov;
    return ROT_OK;
}

void rot_overlay_set_locked(rot_overlay *ov, bool locked) {
    if (ov == NULL || ov->locked == locked) {
        return;
    }
    ov->locked = locked;
    uint32_t rgba = locked ? ov->locked_rgba : ov->lost_rgba;
    for (size_t i = 0; i < STRIP_COUNT; ++i) {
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
    for (size_t i = 0; i < STRIP_COUNT; ++i) {
        ush_layer_strip_close(ov->strips[i]);
    }
    ush_layer_surface_close(ov->surface);
    if (ov->layer != NULL) {
        ush_layer_flush(ov->layer);
        ush_layer_close(ov->layer);
    }
    free(ov);
}
