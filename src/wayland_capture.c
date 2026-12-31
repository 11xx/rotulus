#define _GNU_SOURCE

#include "wayland_capture.h"
#include "wayland_capture_internal.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "screen_stream.h"

static void commit_output_state(rot_wl_output *info) {
    if (!info->pend_dirty) {
        return;
    }
    bool changed = info->logical_x != info->pend_logical_x || info->logical_y != info->pend_logical_y ||
                   info->logical_w != info->pend_logical_w || info->logical_h != info->pend_logical_h ||
                   info->phys_w != info->pend_phys_w || info->phys_h != info->pend_phys_h ||
                   info->transform != info->pend_transform || info->int_scale != info->pend_int_scale ||
                   info->has_logical != info->pend_has_logical;
    info->logical_x = info->pend_logical_x;
    info->logical_y = info->pend_logical_y;
    info->logical_w = info->pend_logical_w;
    info->logical_h = info->pend_logical_h;
    info->phys_w = info->pend_phys_w;
    info->phys_h = info->pend_phys_h;
    info->transform = info->pend_transform;
    info->int_scale = info->pend_int_scale;
    info->has_logical = info->pend_has_logical;
    info->pend_dirty = false;
    if (changed) {
        info->gen += 1U;
    }
}

static void destroy_output_color_query(rot_wl_output *info) {
    if (info->color_info_obj != NULL) {
        wp_image_description_info_v1_destroy(info->color_info_obj);
        info->color_info_obj = NULL;
    }
    if (info->color_desc_obj != NULL) {
        wp_image_description_v1_destroy(info->color_desc_obj);
        info->color_desc_obj = NULL;
    }
}

static void destroy_output_resources(rot_wl_output *o) {
    destroy_output_color_query(o);
    if (o->color_output != NULL) {
        wp_color_management_output_v1_destroy(o->color_output);
        o->color_output = NULL;
    }
    if (o->xdg_output != NULL) {
        zxdg_output_v1_destroy(o->xdg_output);
        o->xdg_output = NULL;
    }
    if (o->output != NULL) {
        if (o->output_version >= 3U) {
            wl_output_release(o->output);
        } else {
            wl_output_destroy(o->output);
        }
        o->output = NULL;
    }
}

static void color_info_done(void *data, struct wp_image_description_info_v1 *obj) {
    rot_wl_output *info = data;
    if (info->color_info_obj == obj) {
        info->color_info_obj = NULL;
    }
    wp_image_description_info_v1_destroy(obj);
    if (info->color.tf != info->pend_color.tf || info->color.primaries != info->pend_color.primaries) {
        info->color = info->pend_color;
        info->gen += 1U;
    }
}

static void color_info_icc_file(void *data, struct wp_image_description_info_v1 *obj, int32_t icc, uint32_t size) {
    (void)data;
    (void)obj;
    (void)size;
    if (icc >= 0) {
        close(icc);
    }
}

static void color_info_primaries(void *data, struct wp_image_description_info_v1 *obj, int32_t rx, int32_t ry,
                                 int32_t gx, int32_t gy, int32_t bx, int32_t by, int32_t wx, int32_t wy) {
    (void)data;
    (void)obj;
    (void)rx;
    (void)ry;
    (void)gx;
    (void)gy;
    (void)bx;
    (void)by;
    (void)wx;
    (void)wy;
}

static void color_info_primaries_named(void *data, struct wp_image_description_info_v1 *obj, uint32_t primaries) {
    (void)obj;
    rot_wl_output *info = data;
    if (primaries == WP_COLOR_MANAGER_V1_PRIMARIES_BT2020) {
        info->pend_color.primaries = ROT_COLOR_PRIM_BT2020;
    } else {
        info->pend_color.primaries = ROT_COLOR_PRIM_BT709;
    }
}

static void color_info_tf_power(void *data, struct wp_image_description_info_v1 *obj, uint32_t eexp) {
    (void)data;
    (void)obj;
    (void)eexp;
}

static void color_info_tf_named(void *data, struct wp_image_description_info_v1 *obj, uint32_t tf) {
    (void)obj;
    rot_wl_output *info = data;
    switch (tf) {
    case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ:
        info->pend_color.tf = ROT_COLOR_TF_PQ;
        break;
    case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_HLG:
        info->pend_color.tf = ROT_COLOR_TF_HLG;
        break;
    case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR:
        info->pend_color.tf = ROT_COLOR_TF_LINEAR;
        break;
    default:
        info->pend_color.tf = ROT_COLOR_TF_SRGB;
        break;
    }
}

static void color_info_luminances(void *data, struct wp_image_description_info_v1 *obj, uint32_t min_lum,
                                  uint32_t max_lum, uint32_t ref_lum) {
    (void)data;
    (void)obj;
    (void)min_lum;
    (void)max_lum;
    (void)ref_lum;
}

static void color_info_target_primaries(void *data, struct wp_image_description_info_v1 *obj, int32_t rx, int32_t ry,
                                        int32_t gx, int32_t gy, int32_t bx, int32_t by, int32_t wx, int32_t wy) {
    (void)data;
    (void)obj;
    (void)rx;
    (void)ry;
    (void)gx;
    (void)gy;
    (void)bx;
    (void)by;
    (void)wx;
    (void)wy;
}

static void color_info_target_lum(void *data, struct wp_image_description_info_v1 *obj, uint32_t min_lum,
                                  uint32_t max_lum) {
    (void)data;
    (void)obj;
    (void)min_lum;
    (void)max_lum;
}

static void color_info_target_cll(void *data, struct wp_image_description_info_v1 *obj, uint32_t max_cll) {
    (void)data;
    (void)obj;
    (void)max_cll;
}

static void color_info_target_fall(void *data, struct wp_image_description_info_v1 *obj, uint32_t max_fall) {
    (void)data;
    (void)obj;
    (void)max_fall;
}

static const struct wp_image_description_info_v1_listener color_info_listener = {
    .done = color_info_done,
    .icc_file = color_info_icc_file,
    .primaries = color_info_primaries,
    .primaries_named = color_info_primaries_named,
    .tf_power = color_info_tf_power,
    .tf_named = color_info_tf_named,
    .luminances = color_info_luminances,
    .target_primaries = color_info_target_primaries,
    .target_luminance = color_info_target_lum,
    .target_max_cll = color_info_target_cll,
    .target_max_fall = color_info_target_fall,
};

static void color_desc_handle_ready(rot_wl_output *info, struct wp_image_description_v1 *desc) {
    if (info->color_desc_obj == desc) {
        info->color_desc_obj = NULL;
    }
    if (info->color_info_obj != NULL) {
        wp_image_description_info_v1_destroy(info->color_info_obj);
        info->color_info_obj = NULL;
    }
    struct wp_image_description_info_v1 *cinfo = wp_image_description_v1_get_information(desc);
    wp_image_description_v1_destroy(desc);
    if (cinfo != NULL) {
        info->color_info_obj = cinfo;
        wp_image_description_info_v1_add_listener(cinfo, &color_info_listener, info);
    }
}

static void color_desc_failed(void *data, struct wp_image_description_v1 *desc, uint32_t cause, const char *msg) {
    (void)cause;
    (void)msg;
    rot_wl_output *info = data;
    if (info->color_desc_obj == desc) {
        info->color_desc_obj = NULL;
    }
    wp_image_description_v1_destroy(desc);
    rot_color_desc sdr = {.tf = ROT_COLOR_TF_SRGB, .primaries = ROT_COLOR_PRIM_BT709};
    if (info->color.tf != sdr.tf || info->color.primaries != sdr.primaries) {
        info->color = sdr;
        info->gen += 1U;
    }
}

static void color_desc_ready(void *data, struct wp_image_description_v1 *desc, uint32_t identity) {
    (void)identity;
    color_desc_handle_ready(data, desc);
}

#ifdef WP_IMAGE_DESCRIPTION_V1_READY2_SINCE_VERSION
static void color_desc_ready2(void *data, struct wp_image_description_v1 *desc, uint32_t id_hi, uint32_t id_lo) {
    (void)id_hi;
    (void)id_lo;
    color_desc_handle_ready(data, desc);
}
#endif

static const struct wp_image_description_v1_listener color_desc_listener = {
    .failed = color_desc_failed,
    .ready = color_desc_ready,
#ifdef WP_IMAGE_DESCRIPTION_V1_READY2_SINCE_VERSION
    .ready2 = color_desc_ready2,
#endif
};

static void query_output_color(rot_wl_output *info) {
    if (info->color_output == NULL) {
        return;
    }
    destroy_output_color_query(info);
    info->pend_color = (rot_color_desc){
        .tf = ROT_COLOR_TF_SRGB,
        .primaries = ROT_COLOR_PRIM_BT709,
    };
    struct wp_image_description_v1 *desc = wp_color_management_output_v1_get_image_description(info->color_output);
    if (desc == NULL) {
        return;
    }
    info->color_desc_obj = desc;
    wp_image_description_v1_add_listener(desc, &color_desc_listener, info);
}

static void color_out_changed(void *data, struct wp_color_management_output_v1 *co) {
    (void)co;
    query_output_color(data);
}

static const struct wp_color_management_output_v1_listener color_out_listener = {
    .image_description_changed = color_out_changed,
};

static void color_mgr_intent(void *data, struct wp_color_manager_v1 *mgr, uint32_t intent) {
    (void)data;
    (void)mgr;
    (void)intent;
}

static void color_mgr_feature(void *data, struct wp_color_manager_v1 *mgr, uint32_t feature) {
    (void)data;
    (void)mgr;
    (void)feature;
}

static void color_mgr_tf(void *data, struct wp_color_manager_v1 *mgr, uint32_t tf) {
    (void)data;
    (void)mgr;
    (void)tf;
}

static void color_mgr_primaries(void *data, struct wp_color_manager_v1 *mgr, uint32_t primaries) {
    (void)data;
    (void)mgr;
    (void)primaries;
}

static void color_mgr_done(void *data, struct wp_color_manager_v1 *mgr) {
    (void)data;
    (void)mgr;
}

static const struct wp_color_manager_v1_listener color_mgr_listener = {
    .supported_intent = color_mgr_intent,
    .supported_feature = color_mgr_feature,
    .supported_tf_named = color_mgr_tf,
    .supported_primaries_named = color_mgr_primaries,
    .done = color_mgr_done,
};

static void attach_output_color(rot_wl_capture *cap, rot_wl_output *info) {
    if (cap->color_mgr == NULL || info->output == NULL || info->color_output != NULL) {
        return;
    }
    info->color_output = wp_color_manager_v1_get_output(cap->color_mgr, info->output);
    if (info->color_output != NULL) {
        wp_color_management_output_v1_add_listener(info->color_output, &color_out_listener, info);
        query_output_color(info);
    }
}

static void out_geometry(void *data, struct wl_output *output, int32_t x, int32_t y, int32_t pw, int32_t ph,
                         int32_t subpixel, const char *make, const char *model, int32_t transform) {
    (void)output;
    (void)pw;
    (void)ph;
    (void)subpixel;
    (void)make;
    (void)model;
    rot_wl_output *info = data;
    if (!info->pend_has_logical) {
        info->pend_logical_x = x;
        info->pend_logical_y = y;
        info->pend_dirty = true;
    }
    if (info->pend_transform != transform) {
        info->pend_transform = transform;
        info->pend_dirty = true;
    }
    if (info->output_version < 2U) {
        commit_output_state(info);
    }
}

static void out_mode(void *data, struct wl_output *output, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    (void)output;
    (void)refresh;
    rot_wl_output *info = data;
    if ((flags & WL_OUTPUT_MODE_CURRENT) != 0U) {
        info->pend_phys_w = w;
        info->pend_phys_h = h;
        info->pend_dirty = true;
        if (info->output_version < 2U) {
            commit_output_state(info);
        }
    }
}

static void out_done(void *data, struct wl_output *output) {
    (void)output;
    commit_output_state(data);
}

static void out_scale(void *data, struct wl_output *output, int32_t factor) {
    (void)output;
    rot_wl_output *info = data;
    info->pend_int_scale = factor > 0 ? factor : 1;
    info->pend_dirty = true;
    if (info->output_version < 2U) {
        commit_output_state(info);
    }
}

static void out_name(void *data, struct wl_output *output, const char *name) {
    (void)output;
    rot_wl_output *info = data;
    if (name != NULL) {
        int n = snprintf(info->name, sizeof info->name, "%s", name);
        if (n < 0) {
            info->name[0] = '\0';
        }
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
    info->pend_logical_x = x;
    info->pend_logical_y = y;
    info->pend_has_logical = true;
    info->pend_dirty = true;
}

static void xdg_out_size(void *data, struct zxdg_output_v1 *xdg, int32_t w, int32_t h) {
    (void)xdg;
    rot_wl_output *info = data;
    info->pend_logical_w = w;
    info->pend_logical_h = h;
    info->pend_has_logical = true;
    info->pend_dirty = true;
}

static void xdg_out_done(void *data, struct zxdg_output_v1 *xdg) {
    (void)xdg;
    rot_wl_output *info = data;
    if (info->xdg_version < 3U || info->output_version < 2U) {
        commit_output_state(info);
    }
}

static void xdg_out_name(void *data, struct zxdg_output_v1 *xdg, const char *name) {
    (void)xdg;
    rot_wl_output *info = data;
    if (name != NULL && info->name[0] == '\0') {
        int n = snprintf(info->name, sizeof info->name, "%s", name);
        if (n < 0) {
            info->name[0] = '\0';
        }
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

static void attach_output_xdg(rot_wl_capture *cap, rot_wl_output *info) {
    if (cap->xdg_output_mgr == NULL || info->output == NULL || info->xdg_output != NULL) {
        return;
    }
    info->xdg_output = zxdg_output_manager_v1_get_xdg_output(cap->xdg_output_mgr, info->output);
    if (info->xdg_output != NULL) {
        info->xdg_version = cap->xdg_output_mgr_version;
        zxdg_output_v1_add_listener(info->xdg_output, &xdg_output_listener, info);
    }
}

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
    struct wl_output *wl_out = wl_registry_bind(reg, name, &wl_output_interface, v);
    if (wl_out == NULL) {
        return;
    }
    rot_wl_output *info = &cap->outputs[idx];
    *info = (rot_wl_output){
        .output = wl_out,
        .registry_name = name,
        .output_version = v,
        .int_scale = 1,
        .pend_int_scale = 1,
        .color = {.tf = ROT_COLOR_TF_SRGB, .primaries = ROT_COLOR_PRIM_BT709},
        .pend_color = {.tf = ROT_COLOR_TF_SRGB, .primaries = ROT_COLOR_PRIM_BT709},
        .active = true,
        .gen = 1U,
    };
    wl_output_add_listener(info->output, &output_listener, info);
    attach_output_xdg(cap, info);
    attach_output_color(cap, info);
    if (idx == cap->output_count) {
        cap->output_count += 1U;
    }
    cap->topology_gen += 1U;
}

static void reg_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
    rot_wl_capture *cap = data;
    if (!strcmp(iface, "zwlr_layer_shell_v1")) {
        cap->has_layer_shell = true;
    } else if (!strcmp(iface, "wp_presentation")) {
        cap->has_presentation = true;
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        if (cap->shm != NULL) {
            wl_shm_destroy(cap->shm);
        }
        cap->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1U);
        cap->shm_name = cap->shm != NULL ? name : 0U;
    } else if (strcmp(iface, zxdg_output_manager_v1_interface.name) == 0) {
        if (cap->xdg_output_mgr != NULL) {
            zxdg_output_manager_v1_destroy(cap->xdg_output_mgr);
        }
        uint32_t v = version < 3U ? version : 3U;
        cap->xdg_output_mgr = wl_registry_bind(reg, name, &zxdg_output_manager_v1_interface, v);
        cap->xdg_output_mgr_name = cap->xdg_output_mgr != NULL ? name : 0U;
        cap->xdg_output_mgr_version = cap->xdg_output_mgr != NULL ? v : 0U;
    } else if (strcmp(iface, ext_image_copy_capture_manager_v1_interface.name) == 0) {
        if (cap->ext_copy_mgr != NULL) {
            ext_image_copy_capture_manager_v1_destroy(cap->ext_copy_mgr);
        }
        cap->ext_copy_mgr = wl_registry_bind(reg, name, &ext_image_copy_capture_manager_v1_interface, 1U);
        cap->ext_copy_mgr_name = cap->ext_copy_mgr != NULL ? name : 0U;
    } else if (strcmp(iface, ext_output_image_capture_source_manager_v1_interface.name) == 0) {
        if (cap->ext_source_mgr != NULL) {
            ext_output_image_capture_source_manager_v1_destroy(cap->ext_source_mgr);
        }
        cap->ext_source_mgr = wl_registry_bind(reg, name, &ext_output_image_capture_source_manager_v1_interface, 1U);
        cap->ext_source_mgr_name = cap->ext_source_mgr != NULL ? name : 0U;
    } else if (strcmp(iface, zwlr_screencopy_manager_v1_interface.name) == 0) {
        if (cap->wlr_mgr != NULL) {
            zwlr_screencopy_manager_v1_destroy(cap->wlr_mgr);
        }
        uint32_t v = version < 3U ? version : 3U;
        cap->wlr_mgr = wl_registry_bind(reg, name, &zwlr_screencopy_manager_v1_interface, v);
        cap->wlr_mgr_name = cap->wlr_mgr != NULL ? name : 0U;
        cap->wlr_version = cap->wlr_mgr != NULL ? v : 0U;
    } else if (strcmp(iface, wp_color_manager_v1_interface.name) == 0) {
        if (cap->color_mgr != NULL) {
            wp_color_manager_v1_destroy(cap->color_mgr);
        }
        uint32_t max_v = (uint32_t)wp_color_manager_v1_interface.version;
        if (max_v > 3U) {
            max_v = 3U;
        }
        uint32_t v = version < max_v ? version : max_v;
        cap->color_mgr = wl_registry_bind(reg, name, &wp_color_manager_v1_interface, v);
        cap->color_mgr_name = cap->color_mgr != NULL ? name : 0U;
        if (cap->color_mgr != NULL) {
            wp_color_manager_v1_add_listener(cap->color_mgr, &color_mgr_listener, cap);
        }
    } else if (strcmp(iface, "ext_workspace_manager_v1") == 0) {
        cap->workspace_mgr_name = name;
    } else if (strcmp(iface, "hyprland_workspace_image_capture_source_manager_v1") == 0) {
        cap->window_source_mgr_name = name;
    } else if (strcmp(iface, wl_output_interface.name) == 0) {
        bind_output(cap, reg, name, version);
    }
}

static void reg_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)reg;
    rot_wl_capture *cap = data;
    if (cap->color_mgr != NULL && cap->color_mgr_name == name) {
        wp_color_manager_v1_destroy(cap->color_mgr);
        cap->color_mgr = NULL;
        cap->color_mgr_name = 0U;
        return;
    }
    if (cap->wlr_mgr != NULL && cap->wlr_mgr_name == name) {
        zwlr_screencopy_manager_v1_destroy(cap->wlr_mgr);
        cap->wlr_mgr = NULL;
        cap->wlr_mgr_name = 0U;
        cap->wlr_version = 0U;
        return;
    }
    if (cap->ext_copy_mgr != NULL && cap->ext_copy_mgr_name == name) {
        ext_image_copy_capture_manager_v1_destroy(cap->ext_copy_mgr);
        cap->ext_copy_mgr = NULL;
        cap->ext_copy_mgr_name = 0U;
        return;
    }
    if (cap->ext_source_mgr != NULL && cap->ext_source_mgr_name == name) {
        ext_output_image_capture_source_manager_v1_destroy(cap->ext_source_mgr);
        cap->ext_source_mgr = NULL;
        cap->ext_source_mgr_name = 0U;
        return;
    }
    if (cap->xdg_output_mgr != NULL && cap->xdg_output_mgr_name == name) {
        zxdg_output_manager_v1_destroy(cap->xdg_output_mgr);
        cap->xdg_output_mgr = NULL;
        cap->xdg_output_mgr_name = 0U;
        return;
    }
    for (size_t i = 0; i < cap->output_count; ++i) {
        rot_wl_output *o = &cap->outputs[i];
        if (!o->active || o->registry_name != name) {
            continue;
        }
        destroy_output_resources(o);
        *o = (rot_wl_output){0};
        cap->topology_gen += 1U;
        break;
    }
}

static const struct wl_registry_listener registry_listener = {
    .global = reg_global,
    .global_remove = reg_remove,
};

static bool any_color_query_pending(const rot_wl_capture *cap) {
    for (size_t i = 0; i < cap->output_count; ++i) {
        if (cap->outputs[i].active &&
            (cap->outputs[i].color_desc_obj != NULL || cap->outputs[i].color_info_obj != NULL)) {
            return true;
        }
    }
    return false;
}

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
    if (cap->registry == NULL) {
        rot_wl_close(cap);
        return ROT_ERR_WAYLAND;
    }
    wl_registry_add_listener(cap->registry, &registry_listener, cap);
    rot_status st = rot_wl_roundtrip(cap->display, -1);
    if (st != ROT_OK) {
        rot_wl_close(cap);
        return st;
    }
    for (size_t i = 0; i < cap->output_count; ++i) {
        if (cap->outputs[i].active) {
            attach_output_xdg(cap, &cap->outputs[i]);
            attach_output_color(cap, &cap->outputs[i]);
        }
    }
    st = rot_wl_roundtrip(cap->display, -1);
    if (st == ROT_OK && any_color_query_pending(cap)) {
        st = rot_wl_roundtrip(cap->display, -1);
    }
    if (st != ROT_OK) {
        rot_wl_close(cap);
        return st;
    }
    for (size_t i = 0; i < cap->output_count; ++i) {
        if (cap->outputs[i].active && cap->outputs[i].pend_dirty) {
            commit_output_state(&cap->outputs[i]);
        }
    }
    *out = cap;
    return ROT_OK;
}

void rot_wl_close(rot_wl_capture *cap) {
    if (cap == NULL) {
        return;
    }
    rot_wl_windows_close(cap->windows);
    for (size_t i = 0; i < cap->output_count; ++i) {
        destroy_output_resources(&cap->outputs[i]);
    }
    if (cap->color_mgr != NULL) {
        wp_color_manager_v1_destroy(cap->color_mgr);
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
        .has_window_source =
            cap->ext_copy_mgr != NULL && cap->workspace_mgr_name != 0U && cap->window_source_mgr_name != 0U,
        .output_count = active,
    };
}

/* Hyprland announces a turn by the logical size alone when nothing else changes, so the shape has the last word. */
static bool output_is_sideways(const rot_wl_output *o) {
    const bool turned = rot_transform_swaps_axes(o->transform);
    if (o->logical_w <= 0 || o->logical_h <= 0) {
        return turned;
    }
    const int64_t upright = llabs((int64_t)o->phys_w * o->logical_h - (int64_t)o->phys_h * o->logical_w);
    const int64_t sideways = llabs((int64_t)o->phys_h * o->logical_h - (int64_t)o->phys_w * o->logical_w);
    return upright == sideways ? turned : sideways < upright;
}

uint32_t rot_wl_output_upright_w(const rot_wl_output *o) {
    int32_t v = output_is_sideways(o) ? o->phys_h : o->phys_w;
    return v > 0 ? (uint32_t)v : 0U;
}

uint32_t rot_wl_output_upright_h(const rot_wl_output *o) {
    int32_t v = output_is_sideways(o) ? o->phys_w : o->phys_h;
    return v > 0 ? (uint32_t)v : 0U;
}

double rot_wl_output_scale(const rot_wl_output *o) {
    uint32_t upright_w = rot_wl_output_upright_w(o);
    if (o->logical_w > 0 && upright_w > 0U) {
        return (double)upright_w / (double)o->logical_w;
    }
    return (double)(o->int_scale > 0 ? o->int_scale : 1);
}

int32_t rot_wl_output_logical_w(const rot_wl_output *o) {
    if (o->logical_w > 0) {
        return o->logical_w;
    }
    int32_t upright_w = (int32_t)rot_wl_output_upright_w(o);
    return upright_w / (o->int_scale > 0 ? o->int_scale : 1);
}

int32_t rot_wl_output_logical_h(const rot_wl_output *o) {
    if (o->logical_h > 0) {
        return o->logical_h;
    }
    int32_t upright_h = (int32_t)rot_wl_output_upright_h(o);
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
                               size_t *out_count, double *out_scale, size_t *out_sharpest) {
    size_t picked[ROT_WL_MAX_OUTPUTS];
    size_t count = 0U;
    double scale = 0.0;
    size_t sharpest = 0U;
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
        if (count >= ROT_WL_MAX_OUTPUTS) {
            return ROT_ERR_OVERFLOW;
        }
        if (count == 0U || sc > scale + ROT_SAME_SCALE) {
            scale = sc;
            sharpest = count;
        }
        picked[count] = i;
        count += 1U;
    }
    if (count == 0U) {
        return ROT_ERR_INVALID_ARG;
    }
    if (out_indices != NULL && count > max_indices) {
        return ROT_ERR_OVERFLOW;
    }
    if (out_indices != NULL) {
        memcpy(out_indices, picked, count * sizeof picked[0]);
    }
    if (out_count != NULL) {
        *out_count = count;
    }
    if (out_scale != NULL) {
        *out_scale = scale;
    }
    if (out_sharpest != NULL) {
        *out_sharpest = sharpest;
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
    rot_status st = rot_wl_pick_outputs(cap, region, indices, ROT_WL_MAX_OUTPUTS, &count, NULL, NULL);
    if (st != ROT_OK) {
        return st;
    }
    const rot_wl_output *primary = &cap->outputs[indices[0]];
    int64_t lx = (int64_t)region.x - (int64_t)primary->logical_x;
    int64_t ly = (int64_t)region.y - (int64_t)primary->logical_y;
    if (lx < (int64_t)INT32_MIN || lx > (int64_t)INT32_MAX || ly < (int64_t)INT32_MIN || ly > (int64_t)INT32_MAX) {
        return ROT_ERR_OVERFLOW;
    }
    int n = snprintf(out_name, out_name_cap, "%s", primary->name);
    if (n < 0 || (size_t)n >= out_name_cap) {
        return ROT_ERR_OVERFLOW;
    }
    *out_local_rect = (rot_rect){
        .x = (int32_t)lx,
        .y = (int32_t)ly,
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
