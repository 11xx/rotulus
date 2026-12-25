#define _GNU_SOURCE

#include "wayland_capture.h"
#include "wayland_capture_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "screen_stream.h"

static void out_geometry(void *data, struct wl_output *output, int32_t x, int32_t y, int32_t pw, int32_t ph,
                         int32_t subpixel, const char *make, const char *model, int32_t transform) {
    (void)output;
    (void)pw;
    (void)ph;
    (void)subpixel;
    (void)make;
    (void)model;
    rot_wl_output *info = data;
    bool changed = false;
    if (!info->has_logical && (info->logical_x != x || info->logical_y != y)) {
        info->logical_x = x;
        info->logical_y = y;
        changed = true;
    }
    if (info->transform != transform) {
        info->transform = transform;
        changed = true;
    }
    if (changed) {
        info->gen += 1U;
    }
}

static void out_mode(void *data, struct wl_output *output, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    (void)output;
    (void)refresh;
    rot_wl_output *info = data;
    if ((flags & WL_OUTPUT_MODE_CURRENT) != 0U && (info->phys_w != w || info->phys_h != h)) {
        info->phys_w = w;
        info->phys_h = h;
        info->gen += 1U;
    }
}

static void out_done(void *data, struct wl_output *output) {
    (void)data;
    (void)output;
}

static void out_scale(void *data, struct wl_output *output, int32_t factor) {
    (void)output;
    rot_wl_output *info = data;
    int32_t s = factor > 0 ? factor : 1;
    if (info->int_scale != s) {
        info->int_scale = s;
        info->gen += 1U;
    }
}

static void out_name(void *data, struct wl_output *output, const char *name) {
    (void)output;
    rot_wl_output *info = data;
    if (name != NULL) {
        snprintf(info->name, sizeof info->name, "%s", name);
    }
}

static void out_desc(void *data, struct wl_output *output, const char *desc) {
    (void)data;
    (void)output;
    (void)desc;
}

static const struct wl_output_listener output_listener = {
    .geometry = out_geometry,
    .mode = out_mode,
    .done = out_done,
    .scale = out_scale,
    .name = out_name,
    .description = out_desc,
};

static void xdg_out_pos(void *data, struct zxdg_output_v1 *xdg, int32_t x, int32_t y) {
    (void)xdg;
    rot_wl_output *info = data;
    if (!info->has_logical || info->logical_x != x || info->logical_y != y) {
        info->logical_x = x;
        info->logical_y = y;
        info->has_logical = true;
        info->gen += 1U;
    }
}

static void xdg_out_size(void *data, struct zxdg_output_v1 *xdg, int32_t w, int32_t h) {
    (void)xdg;
    rot_wl_output *info = data;
    if (!info->has_logical || info->logical_w != w || info->logical_h != h) {
        info->logical_w = w;
        info->logical_h = h;
        info->has_logical = true;
        info->gen += 1U;
    }
}

static void xdg_out_done(void *data, struct zxdg_output_v1 *xdg) {
    (void)data;
    (void)xdg;
}

static void xdg_out_name(void *data, struct zxdg_output_v1 *xdg, const char *name) {
    (void)xdg;
    rot_wl_output *info = data;
    if (name != NULL && info->name[0] == '\0') {
        snprintf(info->name, sizeof info->name, "%s", name);
    }
}

static void xdg_out_desc(void *data, struct zxdg_output_v1 *xdg, const char *desc) {
    (void)data;
    (void)xdg;
    (void)desc;
}

static const struct zxdg_output_v1_listener xdg_output_listener = {
    .logical_position = xdg_out_pos,
    .logical_size = xdg_out_size,
    .done = xdg_out_done,
    .name = xdg_out_name,
    .description = xdg_out_desc,
};

static void bind_output(rot_wl_capture *cap, struct wl_registry *reg, uint32_t name, uint32_t version) {
    size_t idx = cap->output_count;
    for (size_t i = 0; i < cap->output_count; ++i) {
        if (!cap->outputs[i].active) {
            idx = i;
            break;
        }
    }
    if (idx >= ROT_WL_MAX_OUTPUTS) {
        return;
    }
    uint32_t v = version < 4U ? version : 4U;
    rot_wl_output *info = &cap->outputs[idx];
    *info = (rot_wl_output){
        .output = wl_registry_bind(reg, name, &wl_output_interface, v),
        .registry_name = name,
        .int_scale = 1,
        .active = true,
        .gen = 1U,
    };
    wl_output_add_listener(info->output, &output_listener, info);
    if (cap->xdg_output_mgr != NULL) {
        info->xdg_output = zxdg_output_manager_v1_get_xdg_output(cap->xdg_output_mgr, info->output);
        zxdg_output_v1_add_listener(info->xdg_output, &xdg_output_listener, info);
    }
    if (idx == cap->output_count) {
        cap->output_count += 1U;
    }
    cap->topology_gen += 1U;
}

static void reg_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
    rot_wl_capture *cap = data;
    if (strcmp(iface, wl_shm_interface.name) == 0) {
        cap->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1U);
    } else if (strcmp(iface, zxdg_output_manager_v1_interface.name) == 0) {
        uint32_t v = version < 3U ? version : 3U;
        cap->xdg_output_mgr = wl_registry_bind(reg, name, &zxdg_output_manager_v1_interface, v);
    } else if (strcmp(iface, ext_image_copy_capture_manager_v1_interface.name) == 0) {
        cap->ext_copy_mgr = wl_registry_bind(reg, name, &ext_image_copy_capture_manager_v1_interface, 1U);
    } else if (strcmp(iface, ext_output_image_capture_source_manager_v1_interface.name) == 0) {
        cap->ext_source_mgr = wl_registry_bind(reg, name, &ext_output_image_capture_source_manager_v1_interface, 1U);
    } else if (strcmp(iface, zwlr_screencopy_manager_v1_interface.name) == 0) {
        uint32_t v = version < 3U ? version : 3U;
        cap->wlr_mgr = wl_registry_bind(reg, name, &zwlr_screencopy_manager_v1_interface, v);
        cap->wlr_version = v;
    } else if (strcmp(iface, wl_output_interface.name) == 0) {
        bind_output(cap, reg, name, version);
    }
}

static void reg_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)reg;
    rot_wl_capture *cap = data;
    for (size_t i = 0; i < cap->output_count; ++i) {
        rot_wl_output *o = &cap->outputs[i];
        if (!o->active || o->registry_name != name) {
            continue;
        }
        if (o->xdg_output != NULL) {
            zxdg_output_v1_destroy(o->xdg_output);
        }
        if (o->output != NULL) {
            wl_output_destroy(o->output);
        }
        *o = (rot_wl_output){0};
        cap->topology_gen += 1U;
        break;
    }
}

static const struct wl_registry_listener registry_listener = {
    .global = reg_global,
    .global_remove = reg_remove,
};

rot_status rot_wl_open(rot_wl_capture **out) {
    if (out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_wl_capture *cap = calloc(1, sizeof *cap);
    if (cap == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    cap->display = wl_display_connect(NULL);
    if (cap->display == NULL) {
        free(cap);
        return ROT_ERR_WAYLAND;
    }
    cap->registry = wl_display_get_registry(cap->display);
    wl_registry_add_listener(cap->registry, &registry_listener, cap);
    if (wl_display_roundtrip(cap->display) < 0) {
        rot_wl_close(cap);
        return ROT_ERR_WAYLAND;
    }
    if (cap->xdg_output_mgr != NULL) {
        for (size_t i = 0; i < cap->output_count; ++i) {
            if (cap->outputs[i].active && cap->outputs[i].xdg_output == NULL) {
                cap->outputs[i].xdg_output =
                    zxdg_output_manager_v1_get_xdg_output(cap->xdg_output_mgr, cap->outputs[i].output);
                zxdg_output_v1_add_listener(cap->outputs[i].xdg_output, &xdg_output_listener, &cap->outputs[i]);
            }
        }
    }
    if (wl_display_roundtrip(cap->display) < 0) {
        rot_wl_close(cap);
        return ROT_ERR_WAYLAND;
    }
    *out = cap;
    return ROT_OK;
}

void rot_wl_close(rot_wl_capture *cap) {
    if (cap == NULL) {
        return;
    }
    for (size_t i = 0; i < cap->output_count; ++i) {
        if (cap->outputs[i].xdg_output != NULL) {
            zxdg_output_v1_destroy(cap->outputs[i].xdg_output);
        }
        if (cap->outputs[i].output != NULL) {
            wl_output_destroy(cap->outputs[i].output);
        }
    }
    if (cap->ext_copy_mgr != NULL) {
        ext_image_copy_capture_manager_v1_destroy(cap->ext_copy_mgr);
    }
    if (cap->ext_source_mgr != NULL) {
        ext_output_image_capture_source_manager_v1_destroy(cap->ext_source_mgr);
    }
    if (cap->wlr_mgr != NULL) {
        zwlr_screencopy_manager_v1_destroy(cap->wlr_mgr);
    }
    if (cap->xdg_output_mgr != NULL) {
        zxdg_output_manager_v1_destroy(cap->xdg_output_mgr);
    }
    if (cap->shm != NULL) {
        wl_shm_destroy(cap->shm);
    }
    if (cap->registry != NULL) {
        wl_registry_destroy(cap->registry);
    }
    if (cap->display != NULL) {
        wl_display_disconnect(cap->display);
    }
    free(cap);
}

rot_wl_caps rot_wl_capabilities(const rot_wl_capture *cap) {
    if (cap == NULL) {
        return (rot_wl_caps){0};
    }
    uint32_t active = 0U;
    for (size_t i = 0; i < cap->output_count; ++i) {
        if (cap->outputs[i].active) {
            active += 1U;
        }
    }
    return (rot_wl_caps){
        .has_ext_image_copy = cap->ext_copy_mgr != NULL && cap->ext_source_mgr != NULL,
        .has_wlr_screencopy = cap->wlr_mgr != NULL,
        .has_xdg_output = cap->xdg_output_mgr != NULL,
        .output_count = active,
    };
}

double rot_wl_output_scale(const rot_wl_output *o) {
    bool swap = (o->transform == 1 || o->transform == 3 || o->transform == 5 || o->transform == 7);
    int32_t upright_w = swap ? o->phys_h : o->phys_w;
    if (o->logical_w > 0 && upright_w > 0) {
        return (double)upright_w / (double)o->logical_w;
    }
    return (double)(o->int_scale > 0 ? o->int_scale : 1);
}

int32_t rot_wl_output_logical_w(const rot_wl_output *o) {
    if (o->logical_w > 0) {
        return o->logical_w;
    }
    bool swap = (o->transform == 1 || o->transform == 3 || o->transform == 5 || o->transform == 7);
    int32_t upright_w = swap ? o->phys_h : o->phys_w;
    return upright_w / (o->int_scale > 0 ? o->int_scale : 1);
}

int32_t rot_wl_output_logical_h(const rot_wl_output *o) {
    if (o->logical_h > 0) {
        return o->logical_h;
    }
    bool swap = (o->transform == 1 || o->transform == 3 || o->transform == 5 || o->transform == 7);
    int32_t upright_h = swap ? o->phys_w : o->phys_h;
    return upright_h / (o->int_scale > 0 ? o->int_scale : 1);
}

bool rot_wl_rects_intersect(rot_rect a, int32_t bx, int32_t by, int32_t bw, int32_t bh) {
    int64_t ax1 = (int64_t)a.x + (int64_t)a.width;
    int64_t ay1 = (int64_t)a.y + (int64_t)a.height;
    int64_t bx1 = (int64_t)bx + (int64_t)bw;
    int64_t by1 = (int64_t)by + (int64_t)bh;
    return (int64_t)a.x < bx1 && ax1 > (int64_t)bx && (int64_t)a.y < by1 && ay1 > (int64_t)by;
}

rot_status rot_wl_pick_outputs(const rot_wl_capture *cap, rot_rect region, size_t *out_indices, size_t max_indices,
                               size_t *out_count, double *out_scale) {
    size_t count = 0U;
    double first_scale = 0.0;
    for (size_t i = 0; i < cap->output_count; ++i) {
        const rot_wl_output *o = &cap->outputs[i];
        if (!o->active) {
            continue;
        }
        int32_t lw = rot_wl_output_logical_w(o);
        int32_t lh = rot_wl_output_logical_h(o);
        if (lw <= 0 || lh <= 0 || !rot_wl_rects_intersect(region, o->logical_x, o->logical_y, lw, lh)) {
            continue;
        }
        double sc = rot_wl_output_scale(o);
        if (count == 0U) {
            first_scale = sc;
        } else if (fabs(sc - first_scale) > 0.01) {
            return ROT_ERR_MIXED_SCALE;
        }
        if (out_indices != NULL && count < max_indices) {
            out_indices[count] = i;
        }
        count += 1U;
    }
    if (count == 0U) {
        return ROT_ERR_INVALID_ARG;
    }
    if (out_count != NULL) {
        *out_count = count;
    }
    if (out_scale != NULL) {
        *out_scale = first_scale;
    }
    return ROT_OK;
}

rot_status rot_wl_resolve_output(const rot_wl_capture *cap, rot_rect region, char *out_name, size_t out_name_cap,
                                 rot_rect *out_local_rect) {
    if (cap == NULL || out_name == NULL || out_name_cap == 0U || out_local_rect == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    size_t indices[ROT_WL_MAX_OUTPUTS];
    size_t count = 0U;
    rot_status st = rot_wl_pick_outputs(cap, region, indices, ROT_WL_MAX_OUTPUTS, &count, NULL);
    if (st != ROT_OK) {
        return st;
    }
    const rot_wl_output *primary = &cap->outputs[indices[0]];
    snprintf(out_name, out_name_cap, "%s", primary->name);
    *out_local_rect = (rot_rect){
        .x = region.x - primary->logical_x,
        .y = region.y - primary->logical_y,
        .width = region.width,
        .height = region.height,
    };
    return ROT_OK;
}

static void copy_frame_to_image(const rot_frame *frame, rot_image *dst) {
    for (uint32_t y = 0; y < frame->height; ++y) {
        const uint8_t *src_row = frame->pixels + (size_t)y * frame->stride;
        uint8_t *dst_row = dst->rgba + (size_t)y * dst->stride;
        if (frame->bgr) {
            for (uint32_t x = 0; x < frame->width; ++x) {
                dst_row[x * 4U + 0U] = src_row[x * 4U + 2U];
                dst_row[x * 4U + 1U] = src_row[x * 4U + 1U];
                dst_row[x * 4U + 2U] = src_row[x * 4U + 0U];
                dst_row[x * 4U + 3U] = 255U;
            }
        } else {
            for (uint32_t x = 0; x < frame->width; ++x) {
                dst_row[x * 4U + 0U] = src_row[x * 4U + 0U];
                dst_row[x * 4U + 1U] = src_row[x * 4U + 1U];
                dst_row[x * 4U + 2U] = src_row[x * 4U + 2U];
                dst_row[x * 4U + 3U] = 255U;
            }
        }
    }
}

rot_status rot_wl_grab(rot_wl_capture *cap, rot_rect region, rot_image *out) {
    if (cap == NULL || out == NULL || region.width == 0U || region.height == 0U) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_screen_stream_config cfg = {
        .region = region,
        .max_fps = 0.0,
    };
    rot_screen_stream *stream = NULL;
    rot_status st = rot_screen_stream_open(cap, &cfg, &stream);
    if (st != ROT_OK) {
        return st;
    }
    rot_frame frame = {0};
    st = rot_screen_stream_next(stream, 2000, &frame);
    if (st == ROT_ERR_EMPTY) {
        st = ROT_ERR_WAYLAND;
    }
    if (st != ROT_OK) {
        rot_screen_stream_close(stream);
        return st;
    }
    rot_image img = {0};
    st = rot_image_alloc(frame.width, frame.height, &img);
    if (st == ROT_OK) {
        copy_frame_to_image(&frame, &img);
        *out = img;
    }
    rot_screen_stream_close(stream);
    return st;
}
