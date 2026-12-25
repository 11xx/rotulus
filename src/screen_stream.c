#define _GNU_SOURCE

#include "screen_stream.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "wayland_capture_internal.h"

enum {
    MAX_DAMAGE_RECTS = 64,
    FIRST_FRAME_FALLBACK_MS = 150,
    MAX_REBUILDS_PER_CALL = 4,
    NS_PER_MS = 1000000,
    NS_PER_SEC = 1000000000,
};

typedef enum stream_backend {
    BACKEND_EXT = 0,
    BACKEND_WLR,
} stream_backend;

typedef struct damage_rect {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} damage_rect;

typedef struct shm_buf {
    struct wl_buffer *buffer;
    uint8_t *data;
    size_t size;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t wl_format;
} shm_buf;

typedef struct output_slot {
    size_t output_idx;
    uint64_t output_gen;
    int32_t local_x;
    int32_t local_y;
    int32_t local_w;
    int32_t local_h;
    int32_t src_x0;
    int32_t src_y0;
    int32_t dst_x0;
    int32_t dst_y0;
    uint32_t slice_w;
    uint32_t slice_h;

    shm_buf buf;
    bool buf_needs_full_damage;
    bool has_delivered;

    struct ext_image_capture_source_v1 *ext_src;
    struct ext_image_copy_capture_session_v1 *ext_sess;
    struct ext_image_copy_capture_frame_v1 *ext_frm;
    uint32_t ext_w;
    uint32_t ext_h;
    uint32_t ext_fmt;
    int ext_fmt_rank;
    uint32_t pend_w;
    uint32_t pend_h;
    uint32_t pend_fmt;
    int pend_fmt_rank;
    bool constraints_receiving;
    uint64_t constraints_gen;
    uint64_t applied_constraints_gen;
    bool ext_stopped;

    struct zwlr_screencopy_frame_v1 *wlr_frm;
    uint32_t wlr_fmt;
    uint32_t wlr_w;
    uint32_t wlr_h;
    uint32_t wlr_stride;
    int wlr_fmt_rank;
    bool wlr_buf_ready;
    bool wlr_copy_sent;

    bool pending;
    bool frame_ready;
    bool frame_failed;
    uint32_t fail_reason;
    int32_t frame_transform;
    bool frame_y_invert;
    int32_t last_transform;
    bool last_y_invert;
    damage_rect dmg[MAX_DAMAGE_RECTS];
    size_t dmg_count;
    bool dmg_overflow;
} output_slot;

struct rot_screen_stream {
    rot_wl_capture *cap;
    rot_rect region;
    double scale;
    uint32_t dst_w;
    uint32_t dst_h;
    stream_backend backend;
    int64_t min_interval_ns;
    int64_t next_request_ns;
    uint64_t applied_topology_gen;
    bool delivered_first;
    bool read_prepared;
    int64_t first_fallback_ns;
    int consecutive_failures;

    output_slot slots[ROT_WL_MAX_OUTPUTS];
    size_t slot_count;

    uint8_t *conv_buf;
    size_t conv_stride;
};

static int64_t monotonic_ns(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * (int64_t)NS_PER_SEC + (int64_t)ts.tv_nsec;
}

static int shm_format_rank(uint32_t fmt) {
    switch (fmt) {
    case WL_SHM_FORMAT_XRGB8888:
        return 1;
    case WL_SHM_FORMAT_XBGR8888:
        return 2;
    case WL_SHM_FORMAT_ARGB8888:
        return 3;
    case WL_SHM_FORMAT_ABGR8888:
        return 4;
    case WL_SHM_FORMAT_RGBX8888:
        return 5;
    case WL_SHM_FORMAT_RGBA8888:
        return 6;
    case WL_SHM_FORMAT_BGRX8888:
        return 7;
    case WL_SHM_FORMAT_BGRA8888:
        return 8;
    case WL_SHM_FORMAT_RGB888:
        return 9;
    case WL_SHM_FORMAT_BGR888:
        return 10;
    case WL_SHM_FORMAT_XRGB2101010:
        return 11;
    case WL_SHM_FORMAT_ARGB2101010:
        return 12;
    case WL_SHM_FORMAT_XBGR2101010:
        return 13;
    case WL_SHM_FORMAT_ABGR2101010:
        return 14;
    default:
        return 0;
    }
}

static bool shm_format_is_direct(uint32_t fmt) {
    int r = shm_format_rank(fmt);
    return r >= 1 && r <= 4;
}

static bool shm_format_is_bgr(uint32_t fmt) {
    return fmt == WL_SHM_FORMAT_XRGB8888 || fmt == WL_SHM_FORMAT_ARGB8888;
}

static uint32_t shm_format_bpp(uint32_t fmt) {
    return (fmt == WL_SHM_FORMAT_RGB888 || fmt == WL_SHM_FORMAT_BGR888) ? 3U : 4U;
}

static void unpack_shm_pixel(const uint8_t *p, uint32_t fmt, uint8_t dst[4]) {
    uint32_t v = 0U;
    switch (fmt) {
    case WL_SHM_FORMAT_XRGB8888:
    case WL_SHM_FORMAT_ARGB8888:
    case WL_SHM_FORMAT_RGB888:
        dst[0] = p[2];
        dst[1] = p[1];
        dst[2] = p[0];
        dst[3] = 255U;
        return;
    case WL_SHM_FORMAT_XBGR8888:
    case WL_SHM_FORMAT_ABGR8888:
    case WL_SHM_FORMAT_BGR888:
        dst[0] = p[0];
        dst[1] = p[1];
        dst[2] = p[2];
        dst[3] = 255U;
        return;
    case WL_SHM_FORMAT_RGBX8888:
    case WL_SHM_FORMAT_RGBA8888:
        dst[0] = p[3];
        dst[1] = p[2];
        dst[2] = p[1];
        dst[3] = 255U;
        return;
    case WL_SHM_FORMAT_BGRX8888:
    case WL_SHM_FORMAT_BGRA8888:
        dst[0] = p[1];
        dst[1] = p[2];
        dst[2] = p[3];
        dst[3] = 255U;
        return;
    case WL_SHM_FORMAT_XRGB2101010:
    case WL_SHM_FORMAT_ARGB2101010:
        memcpy(&v, p, sizeof v);
        dst[0] = (uint8_t)((v >> 22U) & 0xFFU);
        dst[1] = (uint8_t)((v >> 12U) & 0xFFU);
        dst[2] = (uint8_t)((v >> 2U) & 0xFFU);
        dst[3] = 255U;
        return;
    case WL_SHM_FORMAT_XBGR2101010:
    case WL_SHM_FORMAT_ABGR2101010:
        memcpy(&v, p, sizeof v);
        dst[0] = (uint8_t)((v >> 2U) & 0xFFU);
        dst[1] = (uint8_t)((v >> 12U) & 0xFFU);
        dst[2] = (uint8_t)((v >> 22U) & 0xFFU);
        dst[3] = 255U;
        return;
    default:
        dst[0] = 0U;
        dst[1] = 0U;
        dst[2] = 0U;
        dst[3] = 255U;
        return;
    }
}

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
    uint32_t bpp = shm_format_bpp(wl_fmt);
    if (w == 0U || h == 0U || w > UINT32_MAX / bpp || stride < w * bpp) {
        return ROT_ERR_INVALID_ARG;
    }
    if ((size_t)h > SIZE_MAX / (size_t)stride || (size_t)stride * (size_t)h > (size_t)INT32_MAX) {
        return ROT_ERR_OVERFLOW;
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

static void ext_sess_begin_batch(output_slot *s) {
    if (!s->constraints_receiving) {
        s->constraints_receiving = true;
        s->pend_w = 0U;
        s->pend_h = 0U;
        s->pend_fmt = 0U;
        s->pend_fmt_rank = 0;
    }
}

static void ext_sess_size(void *data, struct ext_image_copy_capture_session_v1 *sess, uint32_t w, uint32_t h) {
    (void)sess;
    output_slot *s = data;
    ext_sess_begin_batch(s);
    s->pend_w = w;
    s->pend_h = h;
}

static void ext_sess_shm_fmt(void *data, struct ext_image_copy_capture_session_v1 *sess, uint32_t fmt) {
    (void)sess;
    output_slot *s = data;
    ext_sess_begin_batch(s);
    int rank = shm_format_rank(fmt);
    if (rank > 0 && (s->pend_fmt_rank == 0 || rank < s->pend_fmt_rank)) {
        s->pend_fmt = fmt;
        s->pend_fmt_rank = rank;
    }
}

static void ext_sess_dmabuf_dev(void *data, struct ext_image_copy_capture_session_v1 *sess, struct wl_array *dev) {
    (void)data;
    (void)sess;
    (void)dev;
}

static void ext_sess_dmabuf_fmt(void *data, struct ext_image_copy_capture_session_v1 *sess, uint32_t fmt,
                                struct wl_array *mods) {
    (void)data;
    (void)sess;
    (void)fmt;
    (void)mods;
}

static void ext_sess_done(void *data, struct ext_image_copy_capture_session_v1 *sess) {
    (void)sess;
    output_slot *s = data;
    s->ext_w = s->pend_w;
    s->ext_h = s->pend_h;
    s->ext_fmt = s->pend_fmt;
    s->ext_fmt_rank = s->pend_fmt_rank;
    s->constraints_receiving = false;
    s->constraints_gen += 1U;
}

static void ext_sess_stopped(void *data, struct ext_image_copy_capture_session_v1 *sess) {
    (void)sess;
    output_slot *s = data;
    s->ext_stopped = true;
}

static const struct ext_image_copy_capture_session_v1_listener ext_sess_listener = {
    .buffer_size = ext_sess_size,
    .shm_format = ext_sess_shm_fmt,
    .dmabuf_device = ext_sess_dmabuf_dev,
    .dmabuf_format = ext_sess_dmabuf_fmt,
    .done = ext_sess_done,
    .stopped = ext_sess_stopped,
};

static void record_damage(output_slot *s, int32_t x, int32_t y, int32_t w, int32_t h) {
    if (w <= 0 || h <= 0) {
        return;
    }
    if (s->dmg_count < MAX_DAMAGE_RECTS) {
        s->dmg[s->dmg_count] = (damage_rect){.x = x, .y = y, .w = w, .h = h};
        s->dmg_count += 1U;
    } else {
        s->dmg_overflow = true;
    }
}

static void ext_frm_transform(void *data, struct ext_image_copy_capture_frame_v1 *f, uint32_t tr) {
    (void)f;
    output_slot *s = data;
    s->frame_transform = (int32_t)tr;
}

static void ext_frm_damage(void *data, struct ext_image_copy_capture_frame_v1 *f, int32_t x, int32_t y, int32_t w,
                           int32_t h) {
    (void)f;
    record_damage(data, x, y, w, h);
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
    output_slot *s = data;
    s->frame_ready = true;
}

static void ext_frm_failed(void *data, struct ext_image_copy_capture_frame_v1 *f, uint32_t reason) {
    (void)f;
    output_slot *s = data;
    s->frame_failed = true;
    s->fail_reason = reason;
}

static const struct ext_image_copy_capture_frame_v1_listener ext_frm_listener = {
    .transform = ext_frm_transform,
    .damage = ext_frm_damage,
    .presentation_time = ext_frm_time,
    .ready = ext_frm_ready,
    .failed = ext_frm_failed,
};

static void wlr_frm_buffer(void *data, struct zwlr_screencopy_frame_v1 *f, uint32_t fmt, uint32_t w, uint32_t h,
                           uint32_t stride) {
    (void)f;
    output_slot *s = data;
    int rank = shm_format_rank(fmt);
    if (rank > 0 && (s->wlr_fmt_rank == 0 || rank < s->wlr_fmt_rank)) {
        s->wlr_fmt = fmt;
        s->wlr_w = w;
        s->wlr_h = h;
        s->wlr_stride = stride;
        s->wlr_fmt_rank = rank;
    }
}

static void wlr_frm_flags(void *data, struct zwlr_screencopy_frame_v1 *f, uint32_t flags) {
    (void)f;
    output_slot *s = data;
    s->frame_y_invert = (flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT) != 0U;
}

static void wlr_frm_ready(void *data, struct zwlr_screencopy_frame_v1 *f, uint32_t s_hi, uint32_t s_lo, uint32_t ns) {
    (void)f;
    (void)s_hi;
    (void)s_lo;
    (void)ns;
    output_slot *s = data;
    s->frame_ready = true;
}

static void wlr_frm_failed(void *data, struct zwlr_screencopy_frame_v1 *f) {
    (void)f;
    output_slot *s = data;
    s->frame_failed = true;
}

static void wlr_frm_damage(void *data, struct zwlr_screencopy_frame_v1 *f, uint32_t x, uint32_t y, uint32_t w,
                           uint32_t h) {
    (void)f;
    if (x <= (uint32_t)INT32_MAX && y <= (uint32_t)INT32_MAX && w <= (uint32_t)INT32_MAX && h <= (uint32_t)INT32_MAX) {
        record_damage(data, (int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h);
    }
}

static void wlr_frm_dmabuf(void *data, struct zwlr_screencopy_frame_v1 *f, uint32_t fmt, uint32_t w, uint32_t h) {
    (void)data;
    (void)f;
    (void)fmt;
    (void)w;
    (void)h;
}

static void wlr_frm_buf_done(void *data, struct zwlr_screencopy_frame_v1 *f) {
    (void)f;
    output_slot *s = data;
    s->wlr_buf_ready = true;
}

static const struct zwlr_screencopy_frame_v1_listener wlr_frm_listener = {
    .buffer = wlr_frm_buffer,
    .flags = wlr_frm_flags,
    .ready = wlr_frm_ready,
    .failed = wlr_frm_failed,
    .damage = wlr_frm_damage,
    .linux_dmabuf = wlr_frm_dmabuf,
    .buffer_done = wlr_frm_buf_done,
};

static void reset_frame_state(output_slot *s) {
    if (s->ext_frm != NULL) {
        ext_image_copy_capture_frame_v1_destroy(s->ext_frm);
        s->ext_frm = NULL;
    }
    if (s->wlr_frm != NULL) {
        zwlr_screencopy_frame_v1_destroy(s->wlr_frm);
        s->wlr_frm = NULL;
    }
    s->pending = false;
    s->frame_ready = false;
    s->frame_failed = false;
    s->fail_reason = 0U;
    s->frame_transform = 0;
    s->frame_y_invert = false;
    s->dmg_count = 0U;
    s->dmg_overflow = false;
    s->wlr_fmt = 0U;
    s->wlr_w = 0U;
    s->wlr_h = 0U;
    s->wlr_stride = 0U;
    s->wlr_fmt_rank = 0;
    s->wlr_buf_ready = false;
    s->wlr_copy_sent = false;
}

static void destroy_slot(output_slot *s) {
    reset_frame_state(s);
    shm_buf_free(&s->buf);
    if (s->ext_sess != NULL) {
        ext_image_copy_capture_session_v1_destroy(s->ext_sess);
    }
    if (s->ext_src != NULL) {
        ext_image_capture_source_v1_destroy(s->ext_src);
    }
    *s = (output_slot){0};
}

static void destroy_all_slots(rot_screen_stream *stream) {
    for (size_t i = 0; i < stream->slot_count; ++i) {
        destroy_slot(&stream->slots[i]);
    }
    stream->slot_count = 0U;
}

static void compute_slot_geometry(const rot_wl_output *o, rot_rect region, double scale, output_slot *s) {
    int32_t lw = rot_wl_output_logical_w(o);
    int32_t lh = rot_wl_output_logical_h(o);
    int64_t rx1 = (int64_t)region.x + (int64_t)region.width;
    int64_t ry1 = (int64_t)region.y + (int64_t)region.height;
    int64_t ox1 = (int64_t)o->logical_x + (int64_t)lw;
    int64_t oy1 = (int64_t)o->logical_y + (int64_t)lh;

    int32_t ix0 = region.x > o->logical_x ? region.x : o->logical_x;
    int32_t iy0 = region.y > o->logical_y ? region.y : o->logical_y;
    int32_t ix1 = (int32_t)(rx1 < ox1 ? rx1 : ox1);
    int32_t iy1 = (int32_t)(ry1 < oy1 ? ry1 : oy1);

    s->local_x = ix0 - o->logical_x;
    s->local_y = iy0 - o->logical_y;
    s->local_w = ix1 - ix0;
    s->local_h = iy1 - iy0;
    s->src_x0 = (int32_t)llround((double)s->local_x * scale);
    s->src_y0 = (int32_t)llround((double)s->local_y * scale);
    s->dst_x0 = (int32_t)llround((double)(ix0 - region.x) * scale);
    s->dst_y0 = (int32_t)llround((double)(iy0 - region.y) * scale);
    s->slice_w = (uint32_t)llround((double)s->local_w * scale);
    s->slice_h = (uint32_t)llround((double)s->local_h * scale);
}

static rot_status ensure_conv_buf(rot_screen_stream *stream) {
    if (stream->conv_buf != NULL) {
        return ROT_OK;
    }
    size_t stride = (size_t)stream->dst_w * 4U;
    uint8_t *buf = calloc((size_t)stream->dst_h, stride);
    if (buf == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    stream->conv_buf = buf;
    stream->conv_stride = stride;
    return ROT_OK;
}

static rot_status init_ext_slot(rot_screen_stream *stream, output_slot *s) {
    rot_wl_capture *cap = stream->cap;
    const rot_wl_output *o = &cap->outputs[s->output_idx];
    s->ext_src = ext_output_image_capture_source_manager_v1_create_source(cap->ext_source_mgr, o->output);
    if (s->ext_src == NULL) {
        return ROT_ERR_WAYLAND;
    }
    /* Always pass options=0 so cursors are not requested in the capture. */
    s->ext_sess = ext_image_copy_capture_manager_v1_create_session(cap->ext_copy_mgr, s->ext_src, 0U);
    if (s->ext_sess == NULL) {
        return ROT_ERR_WAYLAND;
    }
    ext_image_copy_capture_session_v1_add_listener(s->ext_sess, &ext_sess_listener, s);
    while (s->constraints_gen == 0U && !s->ext_stopped) {
        if (wl_display_dispatch(cap->display) < 0) {
            return ROT_ERR_WAYLAND;
        }
    }
    if (s->ext_stopped || s->ext_fmt_rank == 0 || s->ext_w == 0U || s->ext_h == 0U) {
        return ROT_ERR_UNSUPPORTED;
    }
    uint32_t bpp = shm_format_bpp(s->ext_fmt);
    if (s->ext_w > UINT32_MAX / bpp) {
        return ROT_ERR_OVERFLOW;
    }
    rot_status st = shm_buf_alloc(cap->shm, s->ext_w, s->ext_h, s->ext_w * bpp, s->ext_fmt, &s->buf);
    if (st != ROT_OK) {
        return st;
    }
    s->applied_constraints_gen = s->constraints_gen;
    s->buf_needs_full_damage = true;
    return ROT_OK;
}

static rot_status setup_slots(rot_screen_stream *stream, bool check_size_unchanged) {
    size_t indices[ROT_WL_MAX_OUTPUTS];
    size_t count = 0U;
    double scale = 1.0;
    rot_status st = rot_wl_pick_outputs(stream->cap, stream->region, indices, ROT_WL_MAX_OUTPUTS, &count, &scale);
    if (st != ROT_OK) {
        return check_size_unchanged ? ROT_ERR_UNSUPPORTED : st;
    }
    uint32_t new_w = (uint32_t)llround((double)stream->region.width * scale);
    uint32_t new_h = (uint32_t)llround((double)stream->region.height * scale);
    if (new_w == 0U || new_h == 0U) {
        return check_size_unchanged ? ROT_ERR_UNSUPPORTED : ROT_ERR_INVALID_ARG;
    }
    if (new_w > UINT32_MAX / 4U || (size_t)new_h > SIZE_MAX / ((size_t)new_w * 4U)) {
        return ROT_ERR_OVERFLOW;
    }
    if (check_size_unchanged && (new_w != stream->dst_w || new_h != stream->dst_h)) {
        return ROT_ERR_UNSUPPORTED;
    }

    destroy_all_slots(stream);
    stream->scale = scale;
    stream->dst_w = new_w;
    stream->dst_h = new_h;
    stream->applied_topology_gen = stream->cap->topology_gen;
    stream->slot_count = count;

    for (size_t i = 0; i < count; ++i) {
        output_slot *s = &stream->slots[i];
        const rot_wl_output *o = &stream->cap->outputs[indices[i]];
        s->output_idx = indices[i];
        s->output_gen = o->gen;
        compute_slot_geometry(o, stream->region, scale, s);
        if (stream->backend == BACKEND_EXT) {
            st = init_ext_slot(stream, s);
            if (st != ROT_OK) {
                destroy_all_slots(stream);
                return st;
            }
        }
    }
    if (count > 1U) {
        st = ensure_conv_buf(stream);
        if (st != ROT_OK) {
            destroy_all_slots(stream);
            return st;
        }
    }
    return ROT_OK;
}

static rot_status submit_slot(rot_screen_stream *stream, output_slot *s) {
    reset_frame_state(s);
    if (stream->backend == BACKEND_EXT) {
        s->ext_frm = ext_image_copy_capture_session_v1_create_frame(s->ext_sess);
        if (s->ext_frm == NULL) {
            return ROT_ERR_WAYLAND;
        }
        ext_image_copy_capture_frame_v1_add_listener(s->ext_frm, &ext_frm_listener, s);
        ext_image_copy_capture_frame_v1_attach_buffer(s->ext_frm, s->buf.buffer);
        if (s->buf_needs_full_damage) {
            ext_image_copy_capture_frame_v1_damage_buffer(s->ext_frm, 0, 0, (int32_t)s->buf.width,
                                                          (int32_t)s->buf.height);
        }
        ext_image_copy_capture_frame_v1_capture(s->ext_frm);
        s->pending = true;
        return ROT_OK;
    }

    const rot_wl_output *o = &stream->cap->outputs[s->output_idx];
    s->wlr_frm = zwlr_screencopy_manager_v1_capture_output_region(stream->cap->wlr_mgr, 0, o->output, s->local_x,
                                                                  s->local_y, s->local_w, s->local_h);
    if (s->wlr_frm == NULL) {
        return ROT_ERR_WAYLAND;
    }
    zwlr_screencopy_frame_v1_add_listener(s->wlr_frm, &wlr_frm_listener, s);
    s->frame_transform = o->transform;
    s->pending = true;
    return ROT_OK;
}

static rot_status advance_wlr_slots(rot_screen_stream *stream) {
    if (stream->backend != BACKEND_WLR) {
        return ROT_OK;
    }
    for (size_t i = 0; i < stream->slot_count; ++i) {
        output_slot *s = &stream->slots[i];
        bool ready_to_copy = (stream->cap->wlr_version >= 3U) ? s->wlr_buf_ready : (s->wlr_fmt_rank > 0);
        if (!s->pending || s->wlr_copy_sent || s->frame_failed || !ready_to_copy) {
            continue;
        }
        if (s->wlr_fmt_rank == 0 || s->wlr_w == 0U || s->wlr_h == 0U) {
            return ROT_ERR_UNSUPPORTED;
        }
        bool swap =
            (s->frame_transform == 1 || s->frame_transform == 3 || s->frame_transform == 5 || s->frame_transform == 7);
        uint32_t upright_w = swap ? s->wlr_h : s->wlr_w;
        uint32_t upright_h = swap ? s->wlr_w : s->wlr_h;
        if (s->has_delivered && (upright_w != s->slice_w || upright_h != s->slice_h)) {
            return ROT_ERR_UNSUPPORTED;
        }
        if (s->buf.buffer == NULL || s->buf.width != s->wlr_w || s->buf.height != s->wlr_h ||
            s->buf.stride != s->wlr_stride || s->buf.wl_format != s->wlr_fmt) {
            shm_buf_free(&s->buf);
            rot_status st = shm_buf_alloc(stream->cap->shm, s->wlr_w, s->wlr_h, s->wlr_stride, s->wlr_fmt, &s->buf);
            if (st != ROT_OK) {
                return st;
            }
        }
        if (s->has_delivered && stream->cap->wlr_version >= 2U) {
            zwlr_screencopy_frame_v1_copy_with_damage(s->wlr_frm, s->buf.buffer);
        } else {
            zwlr_screencopy_frame_v1_copy(s->wlr_frm, s->buf.buffer);
        }
        s->wlr_copy_sent = true;
    }
    return ROT_OK;
}

static void map_damage_to_upright(damage_rect d, uint32_t bw, uint32_t bh, int32_t transform, int32_t *ox0,
                                  int32_t *oy0, int32_t *ox1, int32_t *oy1) {
    int32_t x0 = d.x;
    int32_t y0 = d.y;
    int32_t x1 = d.x + d.w;
    int32_t y1 = d.y + d.h;
    int32_t w = (int32_t)bw;
    int32_t h = (int32_t)bh;
    switch (transform) {
    case 1:
        *ox0 = y0;
        *ox1 = y1;
        *oy0 = w - x1;
        *oy1 = w - x0;
        return;
    case 2:
        *ox0 = w - x1;
        *ox1 = w - x0;
        *oy0 = h - y1;
        *oy1 = h - y0;
        return;
    case 3:
        *ox0 = h - y1;
        *ox1 = h - y0;
        *oy0 = x0;
        *oy1 = x1;
        return;
    case 4:
        *ox0 = w - x1;
        *ox1 = w - x0;
        *oy0 = y0;
        *oy1 = y1;
        return;
    case 5:
        *ox0 = y0;
        *ox1 = y1;
        *oy0 = x0;
        *oy1 = x1;
        return;
    case 6:
        *ox0 = x0;
        *ox1 = x1;
        *oy0 = h - y1;
        *oy1 = h - y0;
        return;
    case 7:
        *ox0 = h - y1;
        *ox1 = h - y0;
        *oy0 = w - x1;
        *oy1 = w - x0;
        return;
    default:
        *ox0 = x0;
        *ox1 = x1;
        *oy0 = y0;
        *oy1 = y1;
        return;
    }
}

static bool slot_damage_touches_region(const rot_screen_stream *stream, const output_slot *s) {
    if (!s->has_delivered || s->dmg_overflow || s->dmg_count == 0U) {
        return true;
    }
    int32_t rx0 = (stream->backend == BACKEND_WLR) ? 0 : s->src_x0;
    int32_t ry0 = (stream->backend == BACKEND_WLR) ? 0 : s->src_y0;
    int32_t rx1 = rx0 + (int32_t)s->slice_w;
    int32_t ry1 = ry0 + (int32_t)s->slice_h;
    for (size_t i = 0; i < s->dmg_count; ++i) {
        int32_t ux0 = 0;
        int32_t uy0 = 0;
        int32_t ux1 = 0;
        int32_t uy1 = 0;
        map_damage_to_upright(s->dmg[i], s->buf.width, s->buf.height, s->frame_transform, &ux0, &uy0, &ux1, &uy1);
        if (ux0 < rx1 && ux1 > rx0 && uy0 < ry1 && uy1 > ry0) {
            return true;
        }
    }
    return false;
}

static void inverse_transform(uint32_t ux, uint32_t uy, uint32_t bw, uint32_t bh, int32_t transform, uint32_t *sx,
                              uint32_t *sy) {
    switch (transform) {
    case 1:
        *sx = bw - 1U - uy;
        *sy = ux;
        return;
    case 2:
        *sx = bw - 1U - ux;
        *sy = bh - 1U - uy;
        return;
    case 3:
        *sx = uy;
        *sy = bh - 1U - ux;
        return;
    case 4:
        *sx = bw - 1U - ux;
        *sy = uy;
        return;
    case 5:
        *sx = uy;
        *sy = ux;
        return;
    case 6:
        *sx = ux;
        *sy = bh - 1U - uy;
        return;
    case 7:
        *sx = bw - 1U - uy;
        *sy = bh - 1U - ux;
        return;
    default:
        *sx = ux;
        *sy = uy;
        return;
    }
}

static void blit_slot_to_conv(rot_screen_stream *stream, const output_slot *s) {
    const shm_buf *b = &s->buf;
    bool swap = (s->last_transform == 1 || s->last_transform == 3 || s->last_transform == 5 || s->last_transform == 7);
    uint32_t upright_w = swap ? b->height : b->width;
    uint32_t upright_h = swap ? b->width : b->height;
    int32_t sx0 = (stream->backend == BACKEND_WLR) ? 0 : s->src_x0;
    int32_t sy0 = (stream->backend == BACKEND_WLR) ? 0 : s->src_y0;
    uint32_t bpp = shm_format_bpp(b->wl_format);

    for (uint32_t r = 0; r < s->slice_h; ++r) {
        int32_t uy = sy0 + (int32_t)r;
        int32_t dy = s->dst_y0 + (int32_t)r;
        if (uy < 0 || dy < 0 || (uint32_t)uy >= upright_h || (uint32_t)dy >= stream->dst_h) {
            continue;
        }
        uint8_t *dst_row = stream->conv_buf + (size_t)dy * stream->conv_stride;
        if (s->last_transform == 0 && !s->last_y_invert && sx0 >= 0 && s->dst_x0 >= 0) {
            uint32_t avail_s = ((uint32_t)sx0 < upright_w) ? (upright_w - (uint32_t)sx0) : 0U;
            uint32_t avail_d = ((uint32_t)s->dst_x0 < stream->dst_w) ? (stream->dst_w - (uint32_t)s->dst_x0) : 0U;
            uint32_t cw = s->slice_w;
            if (cw > avail_s) {
                cw = avail_s;
            }
            if (cw > avail_d) {
                cw = avail_d;
            }
            const uint8_t *src_row = b->data + (size_t)uy * b->stride + (size_t)sx0 * bpp;
            uint8_t *dp = dst_row + (size_t)s->dst_x0 * 4U;
            for (uint32_t c = 0; c < cw; ++c) {
                unpack_shm_pixel(src_row + (size_t)c * bpp, b->wl_format, dp + (size_t)c * 4U);
            }
            continue;
        }
        for (uint32_t c = 0; c < s->slice_w; ++c) {
            int32_t ux = sx0 + (int32_t)c;
            int32_t dx = s->dst_x0 + (int32_t)c;
            if (ux < 0 || dx < 0 || (uint32_t)ux >= upright_w || (uint32_t)dx >= stream->dst_w) {
                continue;
            }
            uint32_t bx = 0U;
            uint32_t by = 0U;
            inverse_transform((uint32_t)ux, (uint32_t)uy, b->width, b->height, s->last_transform, &bx, &by);
            uint32_t raw_y = s->last_y_invert ? (b->height - 1U - by) : by;
            const uint8_t *sp = b->data + (size_t)raw_y * b->stride + (size_t)bx * bpp;
            unpack_shm_pixel(sp, b->wl_format, dst_row + (size_t)dx * 4U);
        }
    }
}

static bool slot_can_zero_copy(const rot_screen_stream *stream, const output_slot *s) {
    if (stream->slot_count != 1U || s->last_transform != 0 || s->last_y_invert) {
        return false;
    }
    if (!shm_format_is_direct(s->buf.wl_format)) {
        return false;
    }
    if (s->dst_x0 != 0 || s->dst_y0 != 0 || s->slice_w != stream->dst_w || s->slice_h != stream->dst_h) {
        return false;
    }
    if (stream->backend == BACKEND_WLR) {
        return s->buf.width >= stream->dst_w && s->buf.height >= stream->dst_h;
    }
    return s->src_x0 >= 0 && s->src_y0 >= 0 && (uint32_t)s->src_x0 + stream->dst_w <= s->buf.width &&
           (uint32_t)s->src_y0 + stream->dst_h <= s->buf.height;
}

static rot_status publish_frame(rot_screen_stream *stream, rot_frame *out) {
    if (stream->slot_count == 1U && slot_can_zero_copy(stream, &stream->slots[0])) {
        const output_slot *s = &stream->slots[0];
        const uint8_t *base = s->buf.data;
        if (stream->backend == BACKEND_EXT) {
            base += (size_t)s->src_y0 * s->buf.stride + (size_t)s->src_x0 * 4U;
        }
        *out = (rot_frame){
            .width = stream->dst_w,
            .height = stream->dst_h,
            .stride = s->buf.stride,
            .pixels = base,
            .bgr = shm_format_is_bgr(s->buf.wl_format),
        };
        return ROT_OK;
    }
    rot_status st = ensure_conv_buf(stream);
    if (st != ROT_OK) {
        return st;
    }
    if (stream->slot_count == 1U) {
        blit_slot_to_conv(stream, &stream->slots[0]);
    }
    *out = (rot_frame){
        .width = stream->dst_w,
        .height = stream->dst_h,
        .stride = stream->conv_stride,
        .pixels = stream->conv_buf,
        .bgr = false,
    };
    return ROT_OK;
}

static rot_status poll_display_once(struct wl_display *dpy, int wait_ms) {
    while (wl_display_prepare_read(dpy) != 0) {
        if (wl_display_dispatch_pending(dpy) < 0) {
            return ROT_ERR_WAYLAND;
        }
    }
    short events = POLLIN;
    if (wl_display_flush(dpy) < 0) {
        if (errno == EAGAIN) {
            events = POLLIN | POLLOUT;
        } else {
            wl_display_cancel_read(dpy);
            return ROT_ERR_WAYLAND;
        }
    }
    struct pollfd pfd = {
        .fd = wl_display_get_fd(dpy),
        .events = events,
    };
    int rc = poll(&pfd, 1U, wait_ms);
    if (rc < 0) {
        int err = errno;
        wl_display_cancel_read(dpy);
        return (err == EINTR) ? ROT_ERR_CANCELLED : ROT_ERR_WAYLAND;
    }
    if (rc == 0) {
        wl_display_cancel_read(dpy);
        return ROT_ERR_EMPTY;
    }
    if ((pfd.revents & (POLLERR | POLLNVAL)) != 0) {
        wl_display_cancel_read(dpy);
        return ROT_ERR_WAYLAND;
    }
    if ((pfd.revents & (POLLIN | POLLHUP)) != 0) {
        if (wl_display_read_events(dpy) < 0 || wl_display_dispatch_pending(dpy) < 0) {
            return ROT_ERR_WAYLAND;
        }
        return ROT_OK;
    }
    wl_display_cancel_read(dpy);
    if (wl_display_flush(dpy) < 0 && errno != EAGAIN) {
        return ROT_ERR_WAYLAND;
    }
    return ROT_OK;
}

static bool stream_needs_rebuild(const rot_screen_stream *stream) {
    if (stream->cap->topology_gen != stream->applied_topology_gen) {
        return true;
    }
    for (size_t i = 0; i < stream->slot_count; ++i) {
        const output_slot *s = &stream->slots[i];
        if (stream->cap->outputs[s->output_idx].gen != s->output_gen) {
            return true;
        }
        if (stream->backend == BACKEND_EXT) {
            if (s->ext_stopped || s->constraints_gen != s->applied_constraints_gen) {
                return true;
            }
            if (s->frame_failed &&
                (s->fail_reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS ||
                 s->fail_reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED)) {
                return true;
            }
        }
    }
    return false;
}

static rot_status rebuild_stream(rot_screen_stream *stream, bool submit) {
    for (size_t i = 0; i < stream->slot_count; ++i) {
        reset_frame_state(&stream->slots[i]);
    }
    /* Roundtrip so pending wl_output and xdg_output updates settle before checking scale. */
    if (wl_display_roundtrip(stream->cap->display) < 0) {
        return ROT_ERR_WAYLAND;
    }
    rot_status st = setup_slots(stream, true);
    if (st != ROT_OK || !submit) {
        return st;
    }
    for (size_t i = 0; i < stream->slot_count; ++i) {
        st = submit_slot(stream, &stream->slots[i]);
        if (st != ROT_OK) {
            return st;
        }
    }
    return ROT_OK;
}

static rot_status grab_first_frame_wlr(rot_screen_stream *stream, rot_frame *out) {
    rot_status st = ensure_conv_buf(stream);
    if (st != ROT_OK) {
        return st;
    }
    for (size_t i = 0; i < stream->slot_count; ++i) {
        const output_slot *s = &stream->slots[i];
        const rot_wl_output *o = &stream->cap->outputs[s->output_idx];
        output_slot tmp = {
            .output_idx = s->output_idx,
            .local_x = s->local_x,
            .local_y = s->local_y,
            .local_w = s->local_w,
            .local_h = s->local_h,
            .dst_x0 = s->dst_x0,
            .dst_y0 = s->dst_y0,
            .slice_w = s->slice_w,
            .slice_h = s->slice_h,
            .frame_transform = o->transform,
        };
        tmp.wlr_frm = zwlr_screencopy_manager_v1_capture_output_region(stream->cap->wlr_mgr, 0, o->output, tmp.local_x,
                                                                       tmp.local_y, tmp.local_w, tmp.local_h);
        if (tmp.wlr_frm == NULL) {
            return ROT_ERR_WAYLAND;
        }
        zwlr_screencopy_frame_v1_add_listener(tmp.wlr_frm, &wlr_frm_listener, &tmp);
        int64_t end_ns = monotonic_ns() + 500 * (int64_t)NS_PER_MS;
        while (!tmp.frame_failed && !((stream->cap->wlr_version >= 3U) ? tmp.wlr_buf_ready : (tmp.wlr_fmt_rank > 0))) {
            int rem = (int)((end_ns - monotonic_ns()) / NS_PER_MS);
            if (rem <= 0) {
                destroy_slot(&tmp);
                return ROT_ERR_WAYLAND;
            }
            st = poll_display_once(stream->cap->display, rem);
            if (st != ROT_OK && st != ROT_ERR_EMPTY) {
                destroy_slot(&tmp);
                return st;
            }
        }
        if (tmp.frame_failed || tmp.wlr_fmt_rank == 0) {
            destroy_slot(&tmp);
            return ROT_ERR_WAYLAND;
        }
        st = shm_buf_alloc(stream->cap->shm, tmp.wlr_w, tmp.wlr_h, tmp.wlr_stride, tmp.wlr_fmt, &tmp.buf);
        if (st != ROT_OK) {
            destroy_slot(&tmp);
            return st;
        }
        zwlr_screencopy_frame_v1_copy(tmp.wlr_frm, tmp.buf.buffer);
        while (!tmp.frame_ready && !tmp.frame_failed) {
            int rem = (int)((end_ns - monotonic_ns()) / NS_PER_MS);
            if (rem <= 0) {
                destroy_slot(&tmp);
                return ROT_ERR_WAYLAND;
            }
            st = poll_display_once(stream->cap->display, rem);
            if (st != ROT_OK && st != ROT_ERR_EMPTY) {
                destroy_slot(&tmp);
                return st;
            }
        }
        if (!tmp.frame_ready) {
            destroy_slot(&tmp);
            return ROT_ERR_WAYLAND;
        }
        tmp.last_transform = tmp.frame_transform;
        tmp.last_y_invert = tmp.frame_y_invert;
        stream_backend saved = stream->backend;
        stream->backend = BACKEND_WLR;
        blit_slot_to_conv(stream, &tmp);
        stream->backend = saved;
        destroy_slot(&tmp);
    }
    *out = (rot_frame){
        .width = stream->dst_w,
        .height = stream->dst_h,
        .stride = stream->conv_stride,
        .pixels = stream->conv_buf,
        .bgr = false,
    };
    return ROT_OK;
}

static bool any_slot_pending(const rot_screen_stream *stream) {
    for (size_t i = 0; i < stream->slot_count; ++i) {
        if (stream->slots[i].pending) {
            return true;
        }
    }
    return false;
}

static int compute_wait_ms(int timeout_ms, int64_t deadline_ns, int64_t target_ns, int64_t now_ns) {
    int64_t cap_ns = target_ns;
    if (timeout_ms >= 0 && (cap_ns == 0 || deadline_ns < cap_ns)) {
        cap_ns = deadline_ns;
    }
    if (cap_ns == 0) {
        return -1;
    }
    if (cap_ns <= now_ns) {
        return 0;
    }
    int64_t diff_ms = (cap_ns - now_ns + NS_PER_MS - 1) / NS_PER_MS;
    return diff_ms > INT_MAX ? INT_MAX : (int)diff_ms;
}

static rot_status wait_for_pace(rot_screen_stream *stream, int timeout_ms, int64_t deadline_ns) {
    while (stream->next_request_ns > 0) {
        int64_t now = monotonic_ns();
        if (now >= stream->next_request_ns) {
            break;
        }
        if (timeout_ms >= 0 && now >= deadline_ns) {
            return ROT_ERR_EMPTY;
        }
        int wait_ms = compute_wait_ms(timeout_ms, deadline_ns, stream->next_request_ns, now);
        rot_status st = poll_display_once(stream->cap->display, wait_ms);
        if (st == ROT_ERR_CANCELLED || st == ROT_ERR_WAYLAND) {
            return st;
        }
        if (stream_needs_rebuild(stream)) {
            st = rebuild_stream(stream, false);
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    return ROT_OK;
}

static rot_status process_ready_slots(rot_screen_stream *stream, bool *out_ready) {
    *out_ready = false;
    if (!stream->delivered_first && stream->slot_count > 1U) {
        for (size_t i = 0; i < stream->slot_count; ++i) {
            if (!stream->slots[i].frame_ready) {
                return ROT_OK;
            }
        }
        for (size_t i = 0; i < stream->slot_count; ++i) {
            output_slot *s = &stream->slots[i];
            s->last_transform = s->frame_transform;
            s->last_y_invert = s->frame_y_invert;
            blit_slot_to_conv(stream, s);
            s->has_delivered = true;
            s->buf_needs_full_damage = false;
            reset_frame_state(s);
        }
        *out_ready = true;
        return ROT_OK;
    }

    bool delivered_any = false;
    for (size_t i = 0; i < stream->slot_count; ++i) {
        output_slot *s = &stream->slots[i];
        if (!s->frame_ready) {
            continue;
        }
        bool touched = slot_damage_touches_region(stream, s);
        s->buf_needs_full_damage = false;
        if (touched) {
            s->last_transform = s->frame_transform;
            s->last_y_invert = s->frame_y_invert;
            if (stream->slot_count > 1U) {
                blit_slot_to_conv(stream, s);
            }
            s->has_delivered = true;
            delivered_any = true;
            reset_frame_state(s);
        } else {
            rot_status st = submit_slot(stream, s);
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    *out_ready = delivered_any;
    return ROT_OK;
}

rot_status rot_screen_stream_open(rot_wl_capture *capture, const rot_screen_stream_config *cfg,
                                  rot_screen_stream **out) {
    if (capture == NULL || cfg == NULL || out == NULL || cfg->region.width == 0U || cfg->region.height == 0U ||
        cfg->max_fps < 0.0 || !isfinite(cfg->max_fps)) {
        return ROT_ERR_INVALID_ARG;
    }
    if (capture->shm == NULL) {
        return ROT_ERR_UNSUPPORTED;
    }
    stream_backend backend = BACKEND_EXT;
    if (capture->ext_copy_mgr != NULL && capture->ext_source_mgr != NULL) {
        backend = BACKEND_EXT;
    } else if (capture->wlr_mgr != NULL) {
        backend = BACKEND_WLR;
    } else {
        return ROT_ERR_UNSUPPORTED;
    }

    rot_screen_stream *stream = calloc(1, sizeof *stream);
    if (stream == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    stream->cap = capture;
    stream->region = cfg->region;
    stream->backend = backend;
    stream->min_interval_ns = (cfg->max_fps > 0.0) ? (int64_t)llround(1e9 / cfg->max_fps) : 0;

    rot_status st = setup_slots(stream, false);
    if (st != ROT_OK) {
        rot_screen_stream_close(stream);
        return st;
    }
    *out = stream;
    return ROT_OK;
}

void rot_screen_stream_close(rot_screen_stream *stream) {
    if (stream == NULL) {
        return;
    }
    if (stream->read_prepared && stream->cap != NULL && stream->cap->display != NULL) {
        wl_display_cancel_read(stream->cap->display);
        stream->read_prepared = false;
    }
    destroy_all_slots(stream);
    free(stream->conv_buf);
    free(stream);
}

double rot_screen_stream_scale(const rot_screen_stream *stream) {
    if (stream == NULL || !isfinite(stream->scale) || stream->scale <= 0.0) {
        return 1.0;
    }
    return stream->scale;
}

static bool stream_has_ready_work(const rot_screen_stream *stream) {
    if (stream_needs_rebuild(stream)) {
        return true;
    }
    for (size_t i = 0; i < stream->slot_count; ++i) {
        const output_slot *s = &stream->slots[i];
        if (s->frame_ready || s->frame_failed) {
            return true;
        }
        if (stream->backend == BACKEND_WLR && s->pending && !s->wlr_copy_sent) {
            bool ready_to_copy = (stream->cap->wlr_version >= 3U) ? s->wlr_buf_ready : (s->wlr_fmt_rank > 0);
            if (ready_to_copy) {
                return true;
            }
        }
    }
    return false;
}

static rot_status submit_idle_slots(rot_screen_stream *stream) {
    for (size_t i = 0; i < stream->slot_count; ++i) {
        if (!stream->slots[i].pending) {
            rot_status st = submit_slot(stream, &stream->slots[i]);
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    return ROT_OK;
}

static rot_status retry_failed_slots(rot_screen_stream *stream, int *rebuilds) {
    for (size_t i = 0; i < stream->slot_count; ++i) {
        output_slot *s = &stream->slots[i];
        if (!s->frame_failed) {
            continue;
        }
        if (*rebuilds >= MAX_REBUILDS_PER_CALL) {
            return ROT_ERR_WAYLAND;
        }
        *rebuilds += 1;
        s->buf_needs_full_damage = true;
        rot_status st = submit_slot(stream, s);
        if (st != ROT_OK) {
            return st;
        }
    }
    return ROT_OK;
}

rot_status rot_screen_stream_next(rot_screen_stream *stream, int timeout_ms, rot_frame *out) {
    if (stream == NULL || out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    int64_t start_ns = monotonic_ns();
    int64_t deadline_ns = (timeout_ms >= 0) ? (start_ns + (int64_t)timeout_ms * NS_PER_MS) : 0;
    int64_t first_fallback_ns =
        (!stream->delivered_first && stream->backend == BACKEND_EXT && stream->cap->wlr_mgr != NULL)
            ? (start_ns + (int64_t)FIRST_FRAME_FALLBACK_MS * NS_PER_MS)
            : 0;

    if (stream->delivered_first && !any_slot_pending(stream)) {
        rot_status st = wait_for_pace(stream, timeout_ms, deadline_ns);
        if (st != ROT_OK) {
            return st;
        }
    }
    rot_status st = submit_idle_slots(stream);
    if (st != ROT_OK) {
        return st;
    }

    int rebuilds = 0;
    bool polled = false;
    for (;;) {
        if (wl_display_dispatch_pending(stream->cap->display) < 0) {
            return ROT_ERR_WAYLAND;
        }
        if (stream_needs_rebuild(stream)) {
            if (rebuilds >= MAX_REBUILDS_PER_CALL) {
                return ROT_ERR_WAYLAND;
            }
            rebuilds += 1;
            st = rebuild_stream(stream, true);
            if (st != ROT_OK) {
                return st;
            }
            continue;
        }
        st = advance_wlr_slots(stream);
        if (st != ROT_OK) {
            return st;
        }
        bool ready = false;
        st = process_ready_slots(stream, &ready);
        if (st != ROT_OK) {
            return st;
        }
        if (ready) {
            st = publish_frame(stream, out);
            if (st != ROT_OK) {
                return st;
            }
            stream->delivered_first = true;
            stream->next_request_ns = (stream->min_interval_ns > 0) ? (monotonic_ns() + stream->min_interval_ns) : 0;
            return ROT_OK;
        }
        st = retry_failed_slots(stream, &rebuilds);
        if (st != ROT_OK) {
            return st;
        }

        int64_t now = monotonic_ns();
        if (first_fallback_ns > 0 && now >= first_fallback_ns && !stream->delivered_first) {
            st = grab_first_frame_wlr(stream, out);
            if (st == ROT_OK) {
                stream->delivered_first = true;
                stream->next_request_ns =
                    (stream->min_interval_ns > 0) ? (monotonic_ns() + stream->min_interval_ns) : 0;
                return ROT_OK;
            }
            first_fallback_ns = 0;
        }
        if (polled && timeout_ms >= 0 && now >= deadline_ns) {
            return ROT_ERR_EMPTY;
        }
        int wait_ms = compute_wait_ms(timeout_ms, deadline_ns, first_fallback_ns, now);
        st = poll_display_once(stream->cap->display, wait_ms);
        polled = true;
        if (st == ROT_ERR_CANCELLED || st == ROT_ERR_WAYLAND) {
            return st;
        }
    }
}

rot_status rot_screen_stream_prepare_poll(rot_screen_stream *stream, int *out_fd, short *out_events,
                                          int *out_timeout_ms) {
    if (stream == NULL || out_fd == NULL || out_events == NULL || out_timeout_ms == NULL || stream->read_prepared) {
        return ROT_ERR_INVALID_ARG;
    }
    int64_t now = monotonic_ns();
    if (!stream->delivered_first && stream->first_fallback_ns == 0 && stream->backend == BACKEND_EXT &&
        stream->cap->wlr_mgr != NULL) {
        stream->first_fallback_ns = now + (int64_t)FIRST_FRAME_FALLBACK_MS * NS_PER_MS;
    }
    bool pacing = stream->delivered_first && !any_slot_pending(stream) && stream->next_request_ns > 0 &&
                  now < stream->next_request_ns;
    if (!pacing) {
        rot_status st = submit_idle_slots(stream);
        if (st != ROT_OK) {
            return st;
        }
    }

    struct wl_display *dpy = stream->cap->display;
    while (wl_display_prepare_read(dpy) != 0) {
        if (wl_display_dispatch_pending(dpy) < 0) {
            return ROT_ERR_WAYLAND;
        }
    }
    short events = POLLIN;
    if (wl_display_flush(dpy) < 0) {
        if (errno == EAGAIN) {
            events = POLLIN | POLLOUT;
        } else {
            wl_display_cancel_read(dpy);
            return ROT_ERR_WAYLAND;
        }
    }

    int timeout_ms = -1;
    if (stream_has_ready_work(stream)) {
        timeout_ms = 0;
    } else if (pacing) {
        timeout_ms = compute_wait_ms(-1, 0, stream->next_request_ns, now);
    } else if (!stream->delivered_first && stream->first_fallback_ns > 0) {
        timeout_ms = compute_wait_ms(-1, 0, stream->first_fallback_ns, now);
    }

    stream->read_prepared = true;
    *out_fd = wl_display_get_fd(dpy);
    *out_events = events;
    *out_timeout_ms = timeout_ms;
    return ROT_OK;
}

static rot_status finish_poll_step(rot_screen_stream *stream, rot_frame *out) {
    if (stream_needs_rebuild(stream)) {
        if (stream->consecutive_failures >= MAX_REBUILDS_PER_CALL) {
            return ROT_ERR_WAYLAND;
        }
        stream->consecutive_failures += 1;
        bool submit = !stream->delivered_first || any_slot_pending(stream) || stream->next_request_ns == 0 ||
                      monotonic_ns() >= stream->next_request_ns;
        rot_status st = rebuild_stream(stream, submit);
        if (st != ROT_OK) {
            return st;
        }
        return ROT_ERR_EMPTY;
    }
    if (stream->delivered_first && !any_slot_pending(stream) &&
        (stream->next_request_ns == 0 || monotonic_ns() >= stream->next_request_ns)) {
        rot_status st = submit_idle_slots(stream);
        if (st != ROT_OK) {
            return st;
        }
    }
    rot_status st = advance_wlr_slots(stream);
    if (st != ROT_OK) {
        return st;
    }
    bool ready = false;
    st = process_ready_slots(stream, &ready);
    if (st != ROT_OK) {
        return st;
    }
    if (ready) {
        st = publish_frame(stream, out);
        if (st != ROT_OK) {
            return st;
        }
        stream->delivered_first = true;
        stream->first_fallback_ns = 0;
        stream->consecutive_failures = 0;
        stream->next_request_ns = (stream->min_interval_ns > 0) ? (monotonic_ns() + stream->min_interval_ns) : 0;
        return ROT_OK;
    }
    st = retry_failed_slots(stream, &stream->consecutive_failures);
    if (st != ROT_OK) {
        return st;
    }
    if (!stream->delivered_first && stream->first_fallback_ns > 0 && monotonic_ns() >= stream->first_fallback_ns) {
        st = grab_first_frame_wlr(stream, out);
        stream->first_fallback_ns = 0;
        if (st == ROT_OK) {
            stream->delivered_first = true;
            stream->consecutive_failures = 0;
            stream->next_request_ns = (stream->min_interval_ns > 0) ? (monotonic_ns() + stream->min_interval_ns) : 0;
            return ROT_OK;
        }
    }
    return ROT_ERR_EMPTY;
}

rot_status rot_screen_stream_finish_poll(rot_screen_stream *stream, short revents, rot_frame *out) {
    if (stream == NULL || out == NULL || !stream->read_prepared) {
        return ROT_ERR_INVALID_ARG;
    }
    stream->read_prepared = false;
    struct wl_display *dpy = stream->cap->display;
    if ((revents & (POLLERR | POLLNVAL)) != 0) {
        wl_display_cancel_read(dpy);
        return ROT_ERR_WAYLAND;
    }
    if ((revents & (POLLIN | POLLHUP)) != 0) {
        if (wl_display_read_events(dpy) < 0 || wl_display_dispatch_pending(dpy) < 0) {
            return ROT_ERR_WAYLAND;
        }
    } else {
        wl_display_cancel_read(dpy);
        if ((revents & POLLOUT) != 0 && wl_display_flush(dpy) < 0 && errno != EAGAIN) {
            return ROT_ERR_WAYLAND;
        }
        if (wl_display_dispatch_pending(dpy) < 0) {
            return ROT_ERR_WAYLAND;
        }
    }
    return finish_poll_step(stream, out);
}
