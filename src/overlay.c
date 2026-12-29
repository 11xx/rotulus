#include "overlay.h"
#include "motion.h"
#include "overlay_geom.h"
#include "shelf_socket.h"

#include <poll.h>
#include <stdlib.h>
#include <string.h>

#include <umber-shell/layer.h>

enum {
    ROT_OVERLAY_MAX_OUTPUTS = 16,
};

typedef struct rot_overlay_output {
    ush_layer_surface *surface;
    ush_layer_strip *strips[ROT_OVERLAY_STRIP_COUNT];
    ush_layer_strip_spec specs[ROT_OVERLAY_STRIP_COUNT];
    size_t strip_count;
} rot_overlay_output;

struct rot_overlay {
    ush_layer *layer;
    rot_overlay_output outputs[ROT_OVERLAY_MAX_OUTPUTS];
    size_t output_count;
    uint32_t locked_rgba;
    uint32_t lost_rgba;
    bool locked;
    uint32_t shown, from, aim; /* colours of the strips */
    int64_t since; /* when the fade began, or 0 */
    bool still;
    bool read_prepared;
    bool failed;
};

static ush_layer_surface_config make_surface_config(const char *output_name) {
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
    return cfg;
}

static bool find_output_by_name(const ush_layer *layer, const char *name, ush_layer_output_info *out) {
    size_t count = ush_layer_output_count(layer);
    for (size_t i = 0; i < count; ++i) {
        ush_layer_output_info info = {0};
        if (ush_layer_output_info_at(layer, i, &info) && strcmp(info.name, name) == 0) {
            *out = info;
            return true;
        }
    }
    return false;
}

static rot_status open_output_surface(rot_overlay *ov, const char *output_name, const ush_layer_strip_spec *specs,
                                      size_t strip_count) {
    if (ov->output_count >= ROT_OVERLAY_MAX_OUTPUTS) {
        return ROT_ERR_OVERFLOW;
    }
    ush_layer_surface_config cfg = make_surface_config(output_name);
    rot_overlay_output *slot = &ov->outputs[ov->output_count];
    ush_status st = ush_layer_surface_open(ov->layer, &cfg, &slot->surface);
    if (st != USH_OK) {
        return ROT_ERR_WAYLAND;
    }
    slot->strip_count = strip_count;
    for (size_t i = 0; i < strip_count; ++i) {
        slot->specs[i] = specs[i];
    }
    ov->output_count += 1U;
    return ROT_OK;
}

static rot_status configure_and_attach_strips(rot_overlay *ov) {
    if (ov->output_count == 0U) {
        return ROT_OK;
    }
    if (ush_layer_roundtrip(ov->layer) != USH_OK) {
        return ROT_ERR_WAYLAND;
    }
    bool all_configured = true;
    for (size_t i = 0; i < ov->output_count; ++i) {
        if (!ush_layer_surface_is_configured(ov->outputs[i].surface)) {
            all_configured = false;
            break;
        }
    }
    if (!all_configured) {
        if (ush_layer_roundtrip(ov->layer) != USH_OK) {
            return ROT_ERR_WAYLAND;
        }
        for (size_t i = 0; i < ov->output_count; ++i) {
            if (!ush_layer_surface_is_configured(ov->outputs[i].surface)) {
                return ROT_ERR_WAYLAND;
            }
        }
    }
    for (size_t i = 0; i < ov->output_count; ++i) {
        rot_overlay_output *slot = &ov->outputs[i];
        for (size_t j = 0; j < slot->strip_count; ++j) {
            if (ush_layer_strip_open(slot->surface, &slot->specs[j], &slot->strips[j]) != USH_OK) {
                return ROT_ERR_WAYLAND;
            }
        }
        if (ush_layer_surface_commit(slot->surface) != USH_OK) {
            return ROT_ERR_WAYLAND;
        }
        ush_layer_surface_clear_dirty(slot->surface);
    }
    if (ush_layer_flush(ov->layer) == USH_ERR_IO) {
        return ROT_ERR_WAYLAND;
    }
    return ROT_OK;
}

static rot_status open_spanning_outputs(rot_overlay *ov, rot_rect global_region, uint32_t border_width,
                                        uint32_t strip_rgba) {
    rot_overlay_rect global_rects[ROT_OVERLAY_STRIP_COUNT];
    if (!rot_overlay_compute_rects(global_region, border_width, global_rects)) {
        return ROT_ERR_INVALID_ARG;
    }
    size_t count = ush_layer_output_count(ov->layer);
    for (size_t i = 0; i < count; ++i) {
        ush_layer_output_info info = {0};
        if (!ush_layer_output_info_at(ov->layer, i, &info) || info.logical_w == 0U || info.logical_h == 0U) {
            continue;
        }
        ush_layer_strip_spec specs[ROT_OVERLAY_STRIP_COUNT];
        size_t n = 0U;
        for (size_t j = 0; j < ROT_OVERLAY_STRIP_COUNT; ++j) {
            rot_overlay_rect local = {0};
            if (!rot_overlay_clip_rect(global_rects[j], info.logical_x, info.logical_y, info.logical_w, info.logical_h,
                                       &local)) {
                continue;
            }
            specs[n] = (ush_layer_strip_spec){
                .x = local.x,
                .y = local.y,
                .width = local.width,
                .height = local.height,
                .rgba = strip_rgba,
                .visible = true,
            };
            n += 1U;
        }
        if (n == 0U) {
            continue;
        }
        const char *target = (info.name[0] != '\0') ? info.name : NULL;
        rot_status st = open_output_surface(ov, target, specs, n);
        if (st != ROT_OK) {
            return st;
        }
    }
    return ROT_OK;
}

static rot_status open_single_unclipped(rot_overlay *ov, const char *output_name, rot_rect local_region,
                                        uint32_t border_width, uint32_t strip_rgba) {
    rot_overlay_rect rects[ROT_OVERLAY_STRIP_COUNT];
    if (!rot_overlay_compute_rects(local_region, border_width, rects)) {
        return ROT_ERR_INVALID_ARG;
    }
    ush_layer_strip_spec specs[ROT_OVERLAY_STRIP_COUNT];
    for (size_t i = 0; i < ROT_OVERLAY_STRIP_COUNT; ++i) {
        specs[i] = (ush_layer_strip_spec){
            .x = rects[i].x,
            .y = rects[i].y,
            .width = rects[i].width,
            .height = rects[i].height,
            .rgba = strip_rgba,
            .visible = true,
        };
    }
    return open_output_surface(ov, output_name, specs, ROT_OVERLAY_STRIP_COUNT);
}

static rot_status init_overlay_layer(rot_overlay *ov) {
    if (ush_layer_open(NULL, &ov->layer) != USH_OK || ush_layer_roundtrip(ov->layer) != USH_OK) {
        return ROT_ERR_WAYLAND;
    }
    if (!ush_layer_has_shell(ov->layer) || !ush_layer_has_subcompositor(ov->layer) || !ush_layer_has_shm(ov->layer)) {
        return ROT_ERR_UNSUPPORTED;
    }
    return ROT_OK;
}

rot_status rot_overlay_open(const char *output_name, rot_rect local_region, uint32_t border_width, uint32_t locked_rgba,
                            uint32_t lost_rgba, bool still, rot_overlay **out) {
    if (out == NULL || border_width == 0U || local_region.width == 0U || local_region.height == 0U) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_overlay_rect check_rects[ROT_OVERLAY_STRIP_COUNT];
    if (!rot_overlay_compute_rects(local_region, border_width, check_rects)) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_overlay *ov = calloc(1, sizeof *ov);
    if (ov == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    ov->locked_rgba = locked_rgba;
    ov->lost_rgba = lost_rgba;
    ov->locked = true;
    ov->still = still;
    ov->aim = rot_overlay_strip_rgba(locked_rgba);
    ov->from = ov->shown = still ? ov->aim : ov->aim & 0xFFFFFFU;
    ov->since = still ? 0 : rot_shelf_now();

    rot_status st = init_overlay_layer(ov);
    if (st != ROT_OK) {
        rot_overlay_close(ov);
        return st;
    }

    uint32_t strip_rgba = ov->shown;
    size_t out_count = ush_layer_output_count(ov->layer);
    if (output_name != NULL && output_name[0] != '\0') {
        ush_layer_output_info primary = {0};
        if (find_output_by_name(ov->layer, output_name, &primary) && primary.logical_w > 0U && primary.logical_h > 0U) {
            int64_t gx = (int64_t)primary.logical_x + (int64_t)local_region.x;
            int64_t gy = (int64_t)primary.logical_y + (int64_t)local_region.y;
            if (!rot_overlay_fits_i32(gx) || !rot_overlay_fits_i32(gy)) {
                rot_overlay_close(ov);
                return ROT_ERR_OVERFLOW;
            }
            rot_rect global_region = {
                .x = (int32_t)gx,
                .y = (int32_t)gy,
                .width = local_region.width,
                .height = local_region.height,
            };
            st = open_spanning_outputs(ov, global_region, border_width, strip_rgba);
        } else if (out_count == 1U) {
            st = open_single_unclipped(ov, NULL, local_region, border_width, strip_rgba);
        } else {
            st = open_single_unclipped(ov, output_name, local_region, border_width, strip_rgba);
        }
    } else if (out_count > 0U) {
        st = open_spanning_outputs(ov, local_region, border_width, strip_rgba);
    } else {
        st = open_single_unclipped(ov, NULL, local_region, border_width, strip_rgba);
    }

    if (st == ROT_OK) {
        st = configure_and_attach_strips(ov);
    }
    if (st != ROT_OK) {
        rot_overlay_close(ov);
        return st;
    }
    *out = ov;
    return ROT_OK;
}

rot_status rot_overlay_open_region(rot_rect global_region, uint32_t border_width, uint32_t locked_rgba,
                                   uint32_t lost_rgba, bool still, rot_overlay **out) {
    return rot_overlay_open(NULL, global_region, border_width, locked_rgba, lost_rgba, still, out);
}

/* The compositor stretches one pixel over each strip, so a step sends four pixels. */
static void paint(rot_overlay *ov, uint32_t rgba) {
    ov->shown = rgba;
    for (size_t i = 0; i < ov->output_count; ++i) {
        rot_overlay_output *slot = &ov->outputs[i];
        for (size_t j = 0; j < slot->strip_count; ++j) {
            slot->specs[j].rgba = rgba;
            if (ush_layer_strip_update(slot->strips[j], &slot->specs[j]) != USH_OK) {
                ov->failed = true;
                return;
            }
        }
        if (ush_layer_surface_commit(slot->surface) != USH_OK) {
            ov->failed = true;
            return;
        }
        ush_layer_surface_clear_dirty(slot->surface);
    }
    ush_status fst = ush_layer_flush(ov->layer);
    if (fst != USH_OK && fst != USH_ERR_BUSY) {
        ov->failed = true;
    }
}

enum { FADE_MS = 160, FADE_STEP_MS = 12 };

static void fade(rot_overlay *ov) {
    if (ov->since == 0) {
        return;
    }
    float part = fminf(1, (float)(rot_shelf_now() - ov->since) / (float)FADE_MS);
    uint32_t rgba = rot_mix(ov->from, ov->aim, part * (2 - part));
    if (rgba != ov->shown) {
        paint(ov, rgba);
    }
    if (part >= 1) {
        ov->since = 0;
    }
}

void rot_overlay_set_locked(rot_overlay *ov, bool locked) {
    if (ov == NULL || ov->failed || ov->locked == locked || ov->output_count == 0U) {
        return;
    }
    ov->locked = locked;
    ov->aim = rot_overlay_strip_rgba(locked ? ov->locked_rgba : ov->lost_rgba);
    if (ov->still) {
        paint(ov, ov->aim);
        return;
    }
    ov->from = ov->shown;
    ov->since = rot_shelf_now();
}

int rot_overlay_timeout(const rot_overlay *ov) {
    return ov != NULL && ov->since != 0 && !ov->failed ? FADE_STEP_MS : -1;
}

int rot_overlay_prepare_poll(rot_overlay *ov, short *out_events) {
    if (ov == NULL || ov->layer == NULL || ov->failed || ov->output_count == 0U || out_events == NULL ||
        ov->read_prepared) {
        return -1;
    }
    fade(ov);
    if (ov->failed) {
        return -1;
    }
    ush_status pst = USH_OK;
    while ((pst = ush_layer_prepare_read(ov->layer)) == USH_ERR_BUSY) {
        if (ush_layer_dispatch(ov->layer) != USH_OK) {
            ov->failed = true;
            return -1;
        }
    }
    if (pst != USH_OK) {
        ov->failed = true;
        return -1;
    }
    ush_status st = ush_layer_flush(ov->layer);
    if (st != USH_OK && st != USH_ERR_BUSY) {
        ush_layer_cancel_read(ov->layer);
        ov->failed = true;
        return -1;
    }
    int fd = ush_layer_display_fd(ov->layer);
    if (fd < 0) {
        ush_layer_cancel_read(ov->layer);
        ov->failed = true;
        return -1;
    }
    *out_events = (st == USH_ERR_BUSY) ? (short)(POLLIN | POLLOUT) : (short)POLLIN;
    ov->read_prepared = true;
    return fd;
}

void rot_overlay_finish_poll(rot_overlay *ov, short revents) {
    if (ov == NULL || ov->layer == NULL || !ov->read_prepared) {
        return;
    }
    ov->read_prepared = false;
    if ((revents & (POLLERR | POLLNVAL)) != 0) {
        ush_layer_cancel_read(ov->layer);
        ov->failed = true;
        return;
    }
    if ((revents & (POLLIN | POLLHUP)) != 0) {
        if (ush_layer_read_events(ov->layer) != USH_OK || ush_layer_dispatch(ov->layer) != USH_OK ||
            (revents & POLLHUP) != 0) {
            ov->failed = true;
            return;
        }
        if ((revents & POLLOUT) != 0 && ush_layer_flush(ov->layer) == USH_ERR_IO) {
            ov->failed = true;
            return;
        }
    } else {
        ush_layer_cancel_read(ov->layer);
        if ((revents & POLLOUT) != 0 && ush_layer_flush(ov->layer) == USH_ERR_IO) {
            ov->failed = true;
            return;
        }
    }

    bool needs_flush = false;
    for (size_t i = 0; i < ov->output_count; ++i) {
        ush_layer_surface *surf = ov->outputs[i].surface;
        if (ush_layer_surface_is_closed(surf)) {
            ov->failed = true;
            return;
        }
        if (ush_layer_surface_is_dirty(surf)) {
            if (ush_layer_surface_commit(surf) != USH_OK) {
                ov->failed = true;
                return;
            }
            ush_layer_surface_clear_dirty(surf);
            needs_flush = true;
        }
    }
    if (needs_flush && ush_layer_flush(ov->layer) == USH_ERR_IO) {
        ov->failed = true;
    }
}

void rot_overlay_close(rot_overlay *ov) {
    if (ov == NULL) {
        return;
    }
    if (ov->read_prepared && ov->layer != NULL) {
        ush_layer_cancel_read(ov->layer);
        ov->read_prepared = false;
    }
    for (size_t i = 0; i < ov->output_count; ++i) {
        rot_overlay_output *slot = &ov->outputs[i];
        for (size_t j = 0; j < slot->strip_count; ++j) {
            ush_layer_strip_close(slot->strips[j]);
        }
        ush_layer_surface_close(slot->surface);
    }
    if (ov->layer != NULL) {
        ush_layer_flush(ov->layer);
        ush_layer_close(ov->layer);
    }
    free(ov);
}
