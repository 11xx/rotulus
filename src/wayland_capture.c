#define _GNU_SOURCE

#include "wayland_capture.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "wlr-screencopy-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

enum {
    MAX_OUTPUTS = 16,
};

typedef struct wl_output_info {
    struct wl_output *output;
    struct zxdg_output_v1 *xdg_output;
    uint32_t registry_name;
    char name[64];
    int32_t logical_x;
    int32_t logical_y;
    int32_t logical_w;
    int32_t logical_h;
    int32_t phys_w;
    int32_t phys_h;
    int32_t transform;
    int32_t int_scale;
    bool has_logical;
} wl_output_info;

struct rot_wl_capture {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_shm *shm;
    struct zxdg_output_manager_v1 *xdg_output_mgr;
    struct ext_image_copy_capture_manager_v1 *ext_copy_mgr;
    struct ext_output_image_capture_source_manager_v1 *ext_source_mgr;
    struct zwlr_screencopy_manager_v1 *wlr_mgr;
    wl_output_info outputs[MAX_OUTPUTS];
    size_t output_count;
};

static void out_geometry(void *data, struct wl_output *output, int32_t x, int32_t y, int32_t pw, int32_t ph,
                         int32_t subpixel, const char *make, const char *model, int32_t transform) {
    (void)output;
    (void)pw;
    (void)ph;
    (void)subpixel;
    (void)make;
    (void)model;
    wl_output_info *info = data;
    if (!info->has_logical) {
        info->logical_x = x;
        info->logical_y = y;
    }
    info->transform = transform;
}

static void out_mode(void *data, struct wl_output *output, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    (void)output;
    (void)refresh;
    wl_output_info *info = data;
    if ((flags & WL_OUTPUT_MODE_CURRENT) != 0U) {
        info->phys_w = w;
        info->phys_h = h;
    }
}

static void out_done(void *data, struct wl_output *output) {
    (void)data;
    (void)output;
}

static void out_scale(void *data, struct wl_output *output, int32_t factor) {
    (void)output;
    wl_output_info *info = data;
    info->int_scale = factor > 0 ? factor : 1;
}

static void out_name(void *data, struct wl_output *output, const char *name) {
    (void)output;
    wl_output_info *info = data;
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
    wl_output_info *info = data;
    info->logical_x = x;
    info->logical_y = y;
    info->has_logical = true;
}

static void xdg_out_size(void *data, struct zxdg_output_v1 *xdg, int32_t w, int32_t h) {
    (void)xdg;
    wl_output_info *info = data;
    info->logical_w = w;
    info->logical_h = h;
    info->has_logical = true;
}

static void xdg_out_done(void *data, struct zxdg_output_v1 *xdg) {
    (void)data;
    (void)xdg;
}

static void xdg_out_name(void *data, struct zxdg_output_v1 *xdg, const char *name) {
    (void)xdg;
    wl_output_info *info = data;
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
    } else if (strcmp(iface, wl_output_interface.name) == 0 && cap->output_count < MAX_OUTPUTS) {
        uint32_t v = version < 4U ? version : 4U;
        wl_output_info *info = &cap->outputs[cap->output_count];
        *info = (wl_output_info){
            .output = wl_registry_bind(reg, name, &wl_output_interface, v),
            .registry_name = name,
            .int_scale = 1,
        };
        wl_output_add_listener(info->output, &output_listener, info);
        cap->output_count += 1U;
    }
}

static void reg_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data;
    (void)reg;
    (void)name;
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
            cap->outputs[i].xdg_output =
                zxdg_output_manager_v1_get_xdg_output(cap->xdg_output_mgr, cap->outputs[i].output);
            zxdg_output_v1_add_listener(cap->outputs[i].xdg_output, &xdg_output_listener, &cap->outputs[i]);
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
    return (rot_wl_caps){
        .has_ext_image_copy = cap->ext_copy_mgr != NULL && cap->ext_source_mgr != NULL,
        .has_wlr_screencopy = cap->wlr_mgr != NULL,
        .has_xdg_output = cap->xdg_output_mgr != NULL,
        .output_count = (uint32_t)cap->output_count,
    };
}

static double output_scale(const wl_output_info *o) {
    bool swap = (o->transform == 1 || o->transform == 3 || o->transform == 5 || o->transform == 7);
    int32_t upright_w = swap ? o->phys_h : o->phys_w;
    if (o->logical_w > 0 && upright_w > 0) {
        return (double)upright_w / (double)o->logical_w;
    }
    return (double)(o->int_scale > 0 ? o->int_scale : 1);
}

static int32_t output_logical_w(const wl_output_info *o) {
    if (o->logical_w > 0) {
        return o->logical_w;
    }
    return o->phys_w / (o->int_scale > 0 ? o->int_scale : 1);
}

static int32_t output_logical_h(const wl_output_info *o) {
    if (o->logical_h > 0) {
        return o->logical_h;
    }
    return o->phys_h / (o->int_scale > 0 ? o->int_scale : 1);
}

static bool rects_intersect(rot_rect a, int32_t bx, int32_t by, int32_t bw, int32_t bh) {
    int64_t ax1 = (int64_t)a.x + (int64_t)a.width;
    int64_t ay1 = (int64_t)a.y + (int64_t)a.height;
    int64_t bx1 = (int64_t)bx + (int64_t)bw;
    int64_t by1 = (int64_t)by + (int64_t)bh;
    return (int64_t)a.x < bx1 && ax1 > (int64_t)bx && (int64_t)a.y < by1 && ay1 > (int64_t)by;
}

static rot_status check_scale_and_pick_output(const rot_wl_capture *cap, rot_rect region,
                                              const wl_output_info **out_primary, double *out_scale) {
    const wl_output_info *first = NULL;
    double first_scale = 0.0;
    for (size_t i = 0; i < cap->output_count; ++i) {
        const wl_output_info *o = &cap->outputs[i];
        int32_t lw = output_logical_w(o);
        int32_t lh = output_logical_h(o);
        if (!rects_intersect(region, o->logical_x, o->logical_y, lw, lh)) {
            continue;
        }
        double sc = output_scale(o);
        if (first == NULL) {
            first = o;
            first_scale = sc;
        } else if (fabs(sc - first_scale) > 0.01) {
            return ROT_ERR_MIXED_SCALE;
        }
    }
    if (first == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    *out_primary = first;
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
    const wl_output_info *primary = NULL;
    rot_status st = check_scale_and_pick_output(cap, region, &primary, NULL);
    if (st != ROT_OK) {
        return st;
    }
    snprintf(out_name, out_name_cap, "%s", primary->name);
    *out_local_rect = (rot_rect){
        .x = region.x - primary->logical_x,
        .y = region.y - primary->logical_y,
        .width = region.width,
        .height = region.height,
    };
    return ROT_OK;
}

static bool shm_format_to_rot(uint32_t wl_fmt, rot_pixel_format *out) {
    switch (wl_fmt) {
    case WL_SHM_FORMAT_ARGB8888:
        *out = ROT_PIX_ARGB8888;
        return true;
    case WL_SHM_FORMAT_XRGB8888:
        *out = ROT_PIX_XRGB8888;
        return true;
    case WL_SHM_FORMAT_ABGR8888:
        *out = ROT_PIX_ABGR8888;
        return true;
    case WL_SHM_FORMAT_XBGR8888:
        *out = ROT_PIX_XBGR8888;
        return true;
    default:
        return false;
    }
}

typedef struct shm_buf {
    struct wl_buffer *buffer;
    uint8_t *data;
    size_t size;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t wl_format;
} shm_buf;

static void shm_buf_free(shm_buf *b) {
    if (b->buffer != NULL) {
        wl_buffer_destroy(b->buffer);
    }
    if (b->data != NULL && b->data != MAP_FAILED) {
        munmap(b->data, b->size);
    }
    *b = (shm_buf){0};
}

static rot_status shm_buf_alloc(struct wl_shm *shm, uint32_t w, uint32_t h, uint32_t stride, uint32_t wl_fmt,
                                shm_buf *out) {
    if (w == 0U || h == 0U || stride < w * 4U) {
        return ROT_ERR_INVALID_ARG;
    }
    size_t sz = (size_t)stride * (size_t)h;
    int fd = memfd_create("rotulus-shm", MFD_CLOEXEC);
    if (fd < 0) {
        return ROT_ERR_IO;
    }
    if (ftruncate(fd, (off_t)sz) < 0) {
        close(fd);
        return ROT_ERR_IO;
    }
    void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        close(fd);
        return ROT_ERR_NO_MEMORY;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)sz);
    close(fd);
    if (pool == NULL) {
        munmap(mem, sz);
        return ROT_ERR_WAYLAND;
    }
    struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, (int32_t)w, (int32_t)h, (int32_t)stride, wl_fmt);
    wl_shm_pool_destroy(pool);
    if (buf == NULL) {
        munmap(mem, sz);
        return ROT_ERR_WAYLAND;
    }
    *out = (shm_buf){
        .buffer = buf,
        .data = mem,
        .size = sz,
        .width = w,
        .height = h,
        .stride = stride,
        .wl_format = wl_fmt,
    };
    return ROT_OK;
}

typedef struct ext_session_state {
    uint32_t width;
    uint32_t height;
    uint32_t shm_fmt;
    bool has_fmt;
    bool done;
    bool stopped;
} ext_session_state;

static void ext_sess_size(void *data, struct ext_image_copy_capture_session_v1 *s, uint32_t w, uint32_t h) {
    (void)s;
    ext_session_state *st = data;
    st->width = w;
    st->height = h;
}

static void ext_sess_shm_fmt(void *data, struct ext_image_copy_capture_session_v1 *s, uint32_t fmt) {
    (void)s;
    ext_session_state *st = data;
    rot_pixel_format dummy;
    if (!st->has_fmt && shm_format_to_rot(fmt, &dummy)) {
        st->shm_fmt = fmt;
        st->has_fmt = true;
    }
}

static void ext_sess_dmabuf_dev(void *data, struct ext_image_copy_capture_session_v1 *s, struct wl_array *dev) {
    (void)data;
    (void)s;
    (void)dev;
}

static void ext_sess_dmabuf_fmt(void *data, struct ext_image_copy_capture_session_v1 *s, uint32_t fmt,
                                struct wl_array *mods) {
    (void)data;
    (void)s;
    (void)fmt;
    (void)mods;
}

static void ext_sess_done(void *data, struct ext_image_copy_capture_session_v1 *s) {
    (void)s;
    ((ext_session_state *)data)->done = true;
}

static void ext_sess_stopped(void *data, struct ext_image_copy_capture_session_v1 *s) {
    (void)s;
    ((ext_session_state *)data)->stopped = true;
}

static const struct ext_image_copy_capture_session_v1_listener ext_sess_listener = {
    .buffer_size = ext_sess_size,
    .shm_format = ext_sess_shm_fmt,
    .dmabuf_device = ext_sess_dmabuf_dev,
    .dmabuf_format = ext_sess_dmabuf_fmt,
    .done = ext_sess_done,
    .stopped = ext_sess_stopped,
};

typedef struct ext_frame_state {
    uint32_t transform;
    bool ready;
    bool failed;
} ext_frame_state;

static void ext_frm_transform(void *data, struct ext_image_copy_capture_frame_v1 *f, uint32_t tr) {
    (void)f;
    ((ext_frame_state *)data)->transform = tr;
}

static void ext_frm_damage(void *data, struct ext_image_copy_capture_frame_v1 *f, int32_t x, int32_t y, int32_t w,
                           int32_t h) {
    (void)data;
    (void)f;
    (void)x;
    (void)y;
    (void)w;
    (void)h;
}

static void ext_frm_time(void *data, struct ext_image_copy_capture_frame_v1 *f, uint32_t s_hi, uint32_t s_lo,
                         uint32_t ns) {
    (void)data;
    (void)f;
    (void)s_hi;
    (void)s_lo;
    (void)ns;
}

static void ext_frm_ready(void *data, struct ext_image_copy_capture_frame_v1 *f) {
    (void)f;
    ((ext_frame_state *)data)->ready = true;
}

static void ext_frm_failed(void *data, struct ext_image_copy_capture_frame_v1 *f, uint32_t reason) {
    (void)f;
    (void)reason;
    ((ext_frame_state *)data)->failed = true;
}

static const struct ext_image_copy_capture_frame_v1_listener ext_frm_listener = {
    .transform = ext_frm_transform,
    .damage = ext_frm_damage,
    .presentation_time = ext_frm_time,
    .ready = ext_frm_ready,
    .failed = ext_frm_failed,
};

static rot_status capture_output_ext(rot_wl_capture *cap, const wl_output_info *o, bool mask_cursor,
                                     rot_image *out_full) {
    struct ext_image_capture_source_v1 *src =
        ext_output_image_capture_source_manager_v1_create_source(cap->ext_source_mgr, o->output);
    if (src == NULL) {
        return ROT_ERR_WAYLAND;
    }
    uint32_t opts = mask_cursor ? 0U : EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS;
    struct ext_image_copy_capture_session_v1 *sess =
        ext_image_copy_capture_manager_v1_create_session(cap->ext_copy_mgr, src, opts);
    if (sess == NULL) {
        ext_image_capture_source_v1_destroy(src);
        return ROT_ERR_WAYLAND;
    }

    ext_session_state sst = {0};
    ext_image_copy_capture_session_v1_add_listener(sess, &ext_sess_listener, &sst);
    while (!sst.done && !sst.stopped) {
        if (wl_display_dispatch(cap->display) < 0) {
            ext_image_copy_capture_session_v1_destroy(sess);
            ext_image_capture_source_v1_destroy(src);
            return ROT_ERR_WAYLAND;
        }
    }
    if (sst.stopped || !sst.has_fmt || sst.width == 0U || sst.height == 0U) {
        ext_image_copy_capture_session_v1_destroy(sess);
        ext_image_capture_source_v1_destroy(src);
        return ROT_ERR_UNSUPPORTED;
    }

    shm_buf buf = {0};
    rot_status st = shm_buf_alloc(cap->shm, sst.width, sst.height, sst.width * 4U, sst.shm_fmt, &buf);
    if (st != ROT_OK) {
        ext_image_copy_capture_session_v1_destroy(sess);
        ext_image_capture_source_v1_destroy(src);
        return st;
    }

    struct ext_image_copy_capture_frame_v1 *frm = ext_image_copy_capture_session_v1_create_frame(sess);
    ext_frame_state fst = {0};
    ext_image_copy_capture_frame_v1_add_listener(frm, &ext_frm_listener, &fst);
    ext_image_copy_capture_frame_v1_attach_buffer(frm, buf.buffer);
    ext_image_copy_capture_frame_v1_damage_buffer(frm, 0, 0, (int32_t)sst.width, (int32_t)sst.height);
    ext_image_copy_capture_frame_v1_capture(frm);

    /* Poll with a bounded timeout: ext-image-copy-capture waits for the next
       output repaint, so an idle monitor falls back to zwlr_screencopy. */
    int wl_fd = wl_display_get_fd(cap->display);
    while (!fst.ready && !fst.failed && !sst.stopped) {
        while (wl_display_prepare_read(cap->display) != 0) {
            if (wl_display_dispatch_pending(cap->display) < 0) {
                fst.failed = true;
                break;
            }
        }
        if (fst.ready || fst.failed || sst.stopped) {
            wl_display_cancel_read(cap->display);
            break;
        }
        wl_display_flush(cap->display);
        struct pollfd pfd = {.fd = wl_fd, .events = POLLIN};
        int pr = poll(&pfd, 1, 150);
        if (pr <= 0) {
            wl_display_cancel_read(cap->display);
            fst.failed = true;
            break;
        }
        if (wl_display_read_events(cap->display) < 0 || wl_display_dispatch_pending(cap->display) < 0) {
            fst.failed = true;
            break;
        }
    }

    if (fst.ready) {
        rot_pixel_format pix = ROT_PIX_ARGB8888;
        shm_format_to_rot(buf.wl_format, &pix);
        st = rot_image_convert_buffer(buf.data, buf.width, buf.height, buf.stride, pix, false, (int32_t)fst.transform,
                                      out_full);
    } else {
        st = ROT_ERR_WAYLAND;
    }

    ext_image_copy_capture_frame_v1_destroy(frm);
    shm_buf_free(&buf);
    ext_image_copy_capture_session_v1_destroy(sess);
    ext_image_capture_source_v1_destroy(src);
    return st;
}

typedef struct wlr_frame_state {
    uint32_t wl_fmt;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t flags;
    bool has_buf;
    bool ready;
    bool failed;
} wlr_frame_state;

static void wlr_buffer(void *data, struct zwlr_screencopy_frame_v1 *f, uint32_t fmt, uint32_t w, uint32_t h,
                       uint32_t stride) {
    (void)f;
    wlr_frame_state *st = data;
    rot_pixel_format dummy;
    if (!st->has_buf && shm_format_to_rot(fmt, &dummy)) {
        st->wl_fmt = fmt;
        st->width = w;
        st->height = h;
        st->stride = stride;
        st->has_buf = true;
    }
}

static void wlr_flags(void *data, struct zwlr_screencopy_frame_v1 *f, uint32_t flags) {
    (void)f;
    ((wlr_frame_state *)data)->flags = flags;
}

static void wlr_ready(void *data, struct zwlr_screencopy_frame_v1 *f, uint32_t s_hi, uint32_t s_lo, uint32_t ns) {
    (void)f;
    (void)s_hi;
    (void)s_lo;
    (void)ns;
    ((wlr_frame_state *)data)->ready = true;
}

static void wlr_failed(void *data, struct zwlr_screencopy_frame_v1 *f) {
    (void)f;
    ((wlr_frame_state *)data)->failed = true;
}

static void wlr_damage(void *data, struct zwlr_screencopy_frame_v1 *f, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    (void)data;
    (void)f;
    (void)x;
    (void)y;
    (void)w;
    (void)h;
}

static void wlr_dmabuf(void *data, struct zwlr_screencopy_frame_v1 *f, uint32_t fmt, uint32_t w, uint32_t h) {
    (void)data;
    (void)f;
    (void)fmt;
    (void)w;
    (void)h;
}

static void wlr_buf_done(void *data, struct zwlr_screencopy_frame_v1 *f) {
    (void)data;
    (void)f;
}

static const struct zwlr_screencopy_frame_v1_listener wlr_frm_listener = {
    .buffer = wlr_buffer,
    .flags = wlr_flags,
    .ready = wlr_ready,
    .failed = wlr_failed,
    .damage = wlr_damage,
    .linux_dmabuf = wlr_dmabuf,
    .buffer_done = wlr_buf_done,
};

static rot_status capture_output_wlr(rot_wl_capture *cap, const wl_output_info *o, bool mask_cursor,
                                     rot_image *out_full) {
    struct zwlr_screencopy_frame_v1 *frm =
        zwlr_screencopy_manager_v1_capture_output(cap->wlr_mgr, mask_cursor ? 0 : 1, o->output);
    if (frm == NULL) {
        return ROT_ERR_WAYLAND;
    }
    wlr_frame_state fst = {0};
    zwlr_screencopy_frame_v1_add_listener(frm, &wlr_frm_listener, &fst);
    if (wl_display_roundtrip(cap->display) < 0 || !fst.has_buf) {
        zwlr_screencopy_frame_v1_destroy(frm);
        return ROT_ERR_WAYLAND;
    }
    shm_buf buf = {0};
    rot_status st = shm_buf_alloc(cap->shm, fst.width, fst.height, fst.stride, fst.wl_fmt, &buf);
    if (st != ROT_OK) {
        zwlr_screencopy_frame_v1_destroy(frm);
        return st;
    }
    zwlr_screencopy_frame_v1_copy(frm, buf.buffer);
    int wl_fd = wl_display_get_fd(cap->display);
    while (!fst.ready && !fst.failed) {
        while (wl_display_prepare_read(cap->display) != 0) {
            if (wl_display_dispatch_pending(cap->display) < 0) {
                fst.failed = true;
                break;
            }
        }
        if (fst.ready || fst.failed) {
            wl_display_cancel_read(cap->display);
            break;
        }
        wl_display_flush(cap->display);
        struct pollfd pfd = {.fd = wl_fd, .events = POLLIN};
        if (poll(&pfd, 1, 500) <= 0) {
            wl_display_cancel_read(cap->display);
            fst.failed = true;
            break;
        }
        if (wl_display_read_events(cap->display) < 0 || wl_display_dispatch_pending(cap->display) < 0) {
            fst.failed = true;
            break;
        }
    }
    if (fst.ready) {
        rot_pixel_format pix = ROT_PIX_ARGB8888;
        shm_format_to_rot(buf.wl_format, &pix);
        bool y_inv = (fst.flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT) != 0U;
        st = rot_image_convert_buffer(buf.data, buf.width, buf.height, buf.stride, pix, y_inv, o->transform, out_full);
    } else {
        st = ROT_ERR_WAYLAND;
    }
    shm_buf_free(&buf);
    zwlr_screencopy_frame_v1_destroy(frm);
    return st;
}

rot_status rot_wl_grab(rot_wl_capture *cap, rot_rect region, bool mask_cursor, rot_image *out) {
    if (cap == NULL || out == NULL || region.width == 0U || region.height == 0U) {
        return ROT_ERR_INVALID_ARG;
    }
    if (cap->shm == NULL) {
        return ROT_ERR_UNSUPPORTED;
    }
    const wl_output_info *primary = NULL;
    double scale = 1.0;
    rot_status st = check_scale_and_pick_output(cap, region, &primary, &scale);
    if (st != ROT_OK) {
        return st;
    }

    uint32_t dst_w = (uint32_t)llround((double)region.width * scale);
    uint32_t dst_h = (uint32_t)llround((double)region.height * scale);
    if (dst_w == 0U || dst_h == 0U) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_image canvas = {0};
    st = rot_image_alloc(dst_w, dst_h, &canvas);
    if (st != ROT_OK) {
        return st;
    }

    for (size_t i = 0; i < cap->output_count; ++i) {
        const wl_output_info *o = &cap->outputs[i];
        int32_t lw = output_logical_w(o);
        int32_t lh = output_logical_h(o);
        if (!rects_intersect(region, o->logical_x, o->logical_y, lw, lh)) {
            continue;
        }
        rot_image full = {0};
        st = ROT_ERR_UNSUPPORTED;
        if (cap->ext_copy_mgr != NULL && cap->ext_source_mgr != NULL) {
            st = capture_output_ext(cap, o, mask_cursor, &full);
        }
        if (st != ROT_OK && cap->wlr_mgr != NULL) {
            st = capture_output_wlr(cap, o, mask_cursor, &full);
        }
        if (st != ROT_OK) {
            rot_image_free(&canvas);
            return st;
        }

        int32_t ix0 = region.x > o->logical_x ? region.x : o->logical_x;
        int32_t iy0 = region.y > o->logical_y ? region.y : o->logical_y;
        int32_t ix1 = (region.x + (int32_t)region.width) < (o->logical_x + lw) ? (region.x + (int32_t)region.width)
                                                                               : (o->logical_x + lw);
        int32_t iy1 = (region.y + (int32_t)region.height) < (o->logical_y + lh) ? (region.y + (int32_t)region.height)
                                                                                : (o->logical_y + lh);

        int32_t src_x0 = (int32_t)llround((double)(ix0 - o->logical_x) * scale);
        int32_t src_y0 = (int32_t)llround((double)(iy0 - o->logical_y) * scale);
        int32_t dst_x0 = (int32_t)llround((double)(ix0 - region.x) * scale);
        int32_t dst_y0 = (int32_t)llround((double)(iy0 - region.y) * scale);
        int32_t cw = (int32_t)llround((double)(ix1 - ix0) * scale);
        int32_t ch = (int32_t)llround((double)(iy1 - iy0) * scale);

        for (int32_t r = 0; r < ch; ++r) {
            int32_t sy = src_y0 + r;
            int32_t dy = dst_y0 + r;
            if (sy < 0 || dy < 0 || (uint32_t)sy >= full.height || (uint32_t)dy >= canvas.height) {
                continue;
            }
            int32_t avail_src = (int32_t)full.width - src_x0;
            int32_t avail_dst = (int32_t)canvas.width - dst_x0;
            int32_t copy_w = cw;
            if (copy_w > avail_src) {
                copy_w = avail_src;
            }
            if (copy_w > avail_dst) {
                copy_w = avail_dst;
            }
            if (copy_w > 0 && src_x0 >= 0 && dst_x0 >= 0) {
                memcpy(canvas.rgba + (size_t)dy * canvas.stride + (size_t)dst_x0 * 4U,
                       full.rgba + (size_t)sy * full.stride + (size_t)src_x0 * 4U, (size_t)copy_w * 4U);
            }
        }
        rot_image_free(&full);
    }
    *out = canvas;
    return ROT_OK;
}
