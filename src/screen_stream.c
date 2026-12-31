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

#include "screen_stream_fmt.h"
#include "wayland_capture_internal.h"

enum {
    MAX_DAMAGE_RECTS = 64,
    FIRST_FRAME_FALLBACK_MS = 150,
    WLR_FALLBACK_TIMEOUT_MS = 500,
    INIT_TIMEOUT_MS = 2000,
    MAX_REBUILDS_PER_CALL = 4,
    NS_PER_MS = 1000000,
    NS_PER_SEC = 1000000000,
};

typedef enum stream_backend {
    BACKEND_EXT = 0,
    BACKEND_WLR,
} stream_backend;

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
    uint32_t output_name; /* An output that comes later can get the index of one that left. */
    rot_color_desc color;
    rot_slot_geom geom;
    rot_grab grab; /* What a buffer holds. */

    shm_buf buf; /* The next frame goes here. */
    bool buf_needs_full_damage;
    shm_buf lent; /* The caller may still read it. */
    bool buf_is_older; /* It lacks the changes that dmg tells of. */
    uint32_t fills; /* Requests for buf since it was lent. */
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
    bool wlr_got_buffer_event;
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
    rot_damage_rect dmg[MAX_DAMAGE_RECTS]; /* Of the last frame, until the next request. */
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
    bool windows_only;
    void *workspaces[ROT_WL_MAX_OUTPUTS]; /* What each output showed at first. */
    int64_t min_interval_ns;
    int64_t paced_ns; /* When the last frame was due. */
    int64_t next_request_ns;
    uint64_t applied_topology_gen;
    uint64_t applied_outputs_gen;
    bool delivered_first;
    bool conv_buf_needs_all_slots;
    bool read_prepared;
    int64_t first_fallback_ns;
    int consecutive_failures;
    int consecutive_rebuilds;

    output_slot slots[ROT_WL_MAX_OUTPUTS];
    size_t slot_count;

    bool wlr_fb_active;
    int64_t wlr_fb_deadline_ns;
    output_slot wlr_fb_slots[ROT_WL_MAX_OUTPUTS];
    size_t wlr_fb_count;

    uint8_t *conv_buf;
    size_t conv_stride;
    uint8_t *stretch_rows; /* Two rows of an output that is stretched, or NULL. */
};

static int64_t monotonic_ns(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * (int64_t)NS_PER_SEC + (int64_t)ts.tv_nsec;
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
    uint32_t bpp = rot_shm_format_bpp(wl_fmt);
    if (bpp == 0U || w == 0U || h == 0U || w > UINT32_MAX / bpp || stride < w * bpp) {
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
    while (ftruncate(fd, (off_t)sz) < 0) {
        if (errno == EINTR) {
            continue;
        }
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
    int rank = rot_shm_format_rank_for_color(fmt, s->color);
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
        s->dmg[s->dmg_count] = (rot_damage_rect){.x = x, .y = y, .w = w, .h = h};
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
    s->wlr_got_buffer_event = true;
    int rank = rot_shm_format_rank_for_color(fmt, s->color);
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
    output_slot *s = data;
    if (x <= (uint32_t)INT32_MAX && y <= (uint32_t)INT32_MAX && w <= (uint32_t)INT32_MAX && h <= (uint32_t)INT32_MAX) {
        record_damage(s, (int32_t)x, (int32_t)y, (int32_t)w, (int32_t)h);
    } else {
        s->dmg_overflow = true;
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
    s->wlr_fmt = 0U;
    s->wlr_w = 0U;
    s->wlr_h = 0U;
    s->wlr_stride = 0U;
    s->wlr_fmt_rank = 0;
    s->wlr_got_buffer_event = false;
    s->wlr_buf_ready = false;
    s->wlr_copy_sent = false;
}

static void destroy_slot(output_slot *s) {
    reset_frame_state(s);
    shm_buf_free(&s->buf);
    shm_buf_free(&s->lent);
    if (s->ext_sess != NULL) {
        ext_image_copy_capture_session_v1_destroy(s->ext_sess);
    }
    if (s->ext_src != NULL) {
        ext_image_capture_source_v1_destroy(s->ext_src);
    }
    *s = (output_slot){0};
}

static void cancel_wlr_fallback(rot_screen_stream *stream) {
    for (size_t i = 0; i < stream->wlr_fb_count; ++i) {
        destroy_slot(&stream->wlr_fb_slots[i]);
    }
    stream->wlr_fb_count = 0U;
    stream->wlr_fb_active = false;
    stream->wlr_fb_deadline_ns = 0;
}

static void destroy_all_slots(rot_screen_stream *stream) {
    cancel_wlr_fallback(stream);
    for (size_t i = 0; i < stream->slot_count; ++i) {
        destroy_slot(&stream->slots[i]);
    }
    stream->slot_count = 0U;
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

static void free_conv_buf(rot_screen_stream *stream) {
    free(stream->conv_buf);
    stream->conv_buf = NULL;
    stream->conv_stride = 0U;
    free(stream->stretch_rows);
    stream->stretch_rows = NULL;
}

static rot_status poll_display_once(struct wl_display *dpy, int wait_ms) {
    bool dispatched = false;
    while (wl_display_prepare_read(dpy) != 0) {
        int n = wl_display_dispatch_pending(dpy);
        if (n < 0) {
            return (errno == EINTR) ? ROT_ERR_CANCELLED : ROT_ERR_WAYLAND;
        }
        if (n > 0) {
            dispatched = true;
        }
    }
    if (dispatched) {
        wl_display_cancel_read(dpy);
        return ROT_OK;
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
        if ((pfd.revents & POLLOUT) != 0 && wl_display_flush(dpy) < 0 && errno != EAGAIN) {
            return ROT_ERR_WAYLAND;
        }
        return ROT_OK;
    }
    wl_display_cancel_read(dpy);
    if ((pfd.revents & POLLOUT) != 0 && wl_display_flush(dpy) < 0 && errno != EAGAIN) {
        return ROT_ERR_WAYLAND;
    }
    return ROT_OK;
}

static void sync_cb_done(void *data, struct wl_callback *cb, uint32_t serial) {
    (void)cb;
    (void)serial;
    bool *done = data;
    *done = true;
}

static const struct wl_callback_listener sync_cb_listener = {
    .done = sync_cb_done,
};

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

rot_status rot_wl_roundtrip(struct wl_display *dpy, int timeout_ms) {
    bool done = false;
    struct wl_callback *cb = wl_display_sync(dpy);
    if (cb == NULL) {
        return ROT_ERR_WAYLAND;
    }
    wl_callback_add_listener(cb, &sync_cb_listener, &done);
    int64_t end_ns = monotonic_ns() + (int64_t)timeout_ms * (int64_t)NS_PER_MS;
    rot_status st = ROT_OK;
    while (!done) {
        int wait_ms = compute_wait_ms(timeout_ms, end_ns, 0, monotonic_ns());
        if (wait_ms == 0) {
            st = ROT_ERR_WAYLAND;
            break;
        }
        st = poll_display_once(dpy, wait_ms);
        if (st == ROT_ERR_CANCELLED || st == ROT_ERR_WAYLAND) {
            break;
        }
    }
    wl_callback_destroy(cb);
    return done ? ROT_OK : st;
}

/* Its fourth byte is the opacity, whatever converts the other three. */
static bool has_opacity(uint32_t wl_format) {
    return wl_format == WL_SHM_FORMAT_ARGB8888 || wl_format == WL_SHM_FORMAT_ABGR8888;
}

static rot_status init_ext_slot(rot_screen_stream *stream, output_slot *s) {
    rot_wl_capture *cap = stream->cap;
    const rot_wl_output *o = &cap->outputs[s->output_idx];
    if (!o->active || o->output == NULL || cap->ext_copy_mgr == NULL ||
        (cap->ext_source_mgr == NULL && !stream->windows_only)) {
        return ROT_ERR_WAYLAND;
    }
    s->ext_src = stream->windows_only
                     ? rot_wl_windows_source(cap, s->output_idx, &stream->workspaces[s->output_idx])
                     : ext_output_image_capture_source_manager_v1_create_source(cap->ext_source_mgr, o->output);
    if (s->ext_src == NULL) {
        return stream->windows_only ? ROT_ERR_UNSUPPORTED : ROT_ERR_WAYLAND;
    }
    /* Always pass options=0 so cursors are not requested in the capture. */
    s->ext_sess = ext_image_copy_capture_manager_v1_create_session(cap->ext_copy_mgr, s->ext_src, 0U);
    if (s->ext_sess == NULL) {
        return ROT_ERR_WAYLAND;
    }
    ext_image_copy_capture_session_v1_add_listener(s->ext_sess, &ext_sess_listener, s);

    int64_t end_ns = monotonic_ns() + (int64_t)INIT_TIMEOUT_MS * (int64_t)NS_PER_MS;
    while (s->constraints_gen == 0U && !s->ext_stopped) {
        int64_t rem_ns = end_ns - monotonic_ns();
        if (rem_ns <= 0) {
            return ROT_ERR_WAYLAND;
        }
        int64_t rem_ms = (rem_ns + NS_PER_MS - 1) / NS_PER_MS;
        rot_status pst = poll_display_once(cap->display, rem_ms > INT_MAX ? INT_MAX : (int)rem_ms);
        if (pst == ROT_ERR_CANCELLED || pst == ROT_ERR_WAYLAND) {
            return pst;
        }
    }
    if (s->ext_stopped || s->ext_fmt_rank == 0 || s->ext_w == 0U || s->ext_h == 0U ||
        (stream->windows_only && (!has_opacity(s->ext_fmt) || !rot_color_desc_is_sdr(s->color)))) {
        return ROT_ERR_UNSUPPORTED;
    }
    uint32_t bpp = rot_shm_format_bpp(s->ext_fmt);
    if (bpp == 0U || s->ext_w > (UINT32_MAX - 3U) / bpp) {
        return ROT_ERR_OVERFLOW;
    }
    uint32_t stride = (s->ext_w * bpp + 3U) & ~3U;
    rot_status st = shm_buf_alloc(cap->shm, s->ext_w, s->ext_h, stride, s->ext_fmt, &s->buf);
    if (st != ROT_OK) {
        return st;
    }
    s->applied_constraints_gen = s->constraints_gen;
    s->buf_needs_full_damage = true;
    return ROT_OK;
}

static rot_pixel_grid output_grid(const rot_wl_output *o, double scale) {
    uint32_t uh = rot_wl_output_upright_h(o);
    int32_t lh = rot_wl_output_logical_h(o);
    return (rot_pixel_grid){
        .x = o->logical_x,
        .y = o->logical_y,
        .scale_x = scale,
        .scale_y = uh > 0U && lh > 0 ? (double)uh / (double)lh : scale,
    };
}

static rot_grab whole_output(const rot_wl_output *o) {
    return (rot_grab){
        .w = rot_wl_output_logical_w(o),
        .h = rot_wl_output_logical_h(o),
        .pw = rot_wl_output_upright_w(o),
        .ph = rot_wl_output_upright_h(o),
    };
}

static rot_grab grab_around(const rot_slot_geom *geom, const rot_wl_output *o) {
    rot_grab g = rot_stream_grab(geom, rot_wl_output_logical_w(o), rot_wl_output_logical_h(o),
                                 rot_wl_output_upright_w(o), rot_wl_output_upright_h(o));
    /* Some compositors turn the part upright and others do not. The size tells which, unless it is a square. */
    return rot_transform_swaps_axes(o->transform) && g.pw == g.ph ? whole_output(o) : g;
}

/* Every output counts, as one that the region did not touch can move into it. */
static uint64_t outputs_gen(const rot_wl_capture *cap) {
    uint64_t sum = 0U;
    for (size_t i = 0; i < cap->output_count; ++i) {
        sum += cap->outputs[i].gen;
    }
    return sum;
}

typedef struct slot_plan {
    double scale;
    uint32_t dst_w;
    uint32_t dst_h;
    size_t count;
    size_t indices[ROT_WL_MAX_OUTPUTS];
    rot_slot_geom geoms[ROT_WL_MAX_OUTPUTS];
} slot_plan;

static rot_status plan_slots(const rot_screen_stream *stream, slot_plan *plan) {
    size_t sharpest = 0U;
    rot_status st = rot_wl_pick_outputs(stream->cap, stream->region, plan->indices, ROT_WL_MAX_OUTPUTS, &plan->count,
                                        &plan->scale, &sharpest);
    if (st != ROT_OK) {
        return st;
    }
    /* The sharpest output keeps its own pixels, and what others show is stretched to its scale. */
    const rot_pixel_grid grid = output_grid(&stream->cap->outputs[plan->indices[sharpest]], plan->scale);
    if (!rot_stream_region_pixels(stream->region, &grid, &plan->dst_w, &plan->dst_h)) {
        return ROT_ERR_OVERFLOW;
    }
    for (size_t i = 0; i < plan->count; ++i) {
        const rot_wl_output *o = &stream->cap->outputs[plan->indices[i]];
        if (!rot_stream_compute_slot_geom(stream->region, o->logical_x, o->logical_y, rot_wl_output_logical_w(o),
                                          rot_wl_output_logical_h(o), rot_wl_output_upright_w(o),
                                          rot_wl_output_upright_h(o), &grid, &plan->geoms[i])) {
            return ROT_ERR_OVERFLOW;
        }
    }
    return ROT_OK;
}

static bool plan_shows_the_same(const rot_screen_stream *stream, const slot_plan *plan) {
    if (plan->count != stream->slot_count || plan->dst_w != stream->dst_w || plan->dst_h != stream->dst_h) {
        return false;
    }
    for (size_t i = 0; i < plan->count; ++i) {
        const output_slot *s = &stream->slots[i];
        if (s->output_idx != plan->indices[i] ||
            s->output_name != stream->cap->outputs[plan->indices[i]].registry_name ||
            memcmp(&s->geom, &plan->geoms[i], sizeof s->geom) != 0) {
            return false;
        }
    }
    return true;
}

static bool slot_is_stretched(const output_slot *s) {
    return s->geom.src_w != s->geom.slice_w || s->geom.src_h != s->geom.slice_h;
}

/* Until the first frame the region goes with the layout. After it, the region must keep showing the same part of the
 * same outputs: the next frame would not continue the last one, and a border around the region would be in it. */
static rot_status setup_slots(rot_screen_stream *stream) {
    slot_plan plan = {0};
    rot_status st = plan_slots(stream, &plan);
    if (stream->delivered_first && (st != ROT_OK || !plan_shows_the_same(stream, &plan))) {
        return ROT_ERR_UNSUPPORTED;
    }
    if (st != ROT_OK) {
        return st;
    }

    destroy_all_slots(stream);
    free_conv_buf(stream);
    stream->scale = plan.scale;
    stream->dst_w = plan.dst_w;
    stream->dst_h = plan.dst_h;
    stream->applied_topology_gen = stream->cap->topology_gen;
    stream->applied_outputs_gen = outputs_gen(stream->cap);
    stream->slot_count = plan.count;

    for (size_t i = 0; i < plan.count; ++i) {
        output_slot *s = &stream->slots[i];
        const rot_wl_output *o = &stream->cap->outputs[plan.indices[i]];
        s->output_idx = plan.indices[i];
        s->output_name = o->registry_name;
        s->color = o->color;
        s->geom = plan.geoms[i];
        if (stream->backend == BACKEND_WLR) {
            s->grab = grab_around(&s->geom, o);
            continue;
        }
        s->grab = whole_output(o);
        st = init_ext_slot(stream, s);
        if (st != ROT_OK) {
            destroy_all_slots(stream);
            return st;
        }
    }
    stream->conv_buf_needs_all_slots = plan.count > 1U;
    if (plan.count > 1U) {
        st = ensure_conv_buf(stream);
        size_t widest = 0U;
        for (size_t i = 0; i < plan.count; ++i) {
            const output_slot *s = &stream->slots[i];
            widest = slot_is_stretched(s) && s->geom.src_w > widest ? s->geom.src_w : widest;
        }
        if (st == ROT_OK && widest > 0U && (stream->stretch_rows = calloc(widest, 8U)) == NULL) {
            st = ROT_ERR_NO_MEMORY;
        }
        if (st != ROT_OK) {
            destroy_all_slots(stream);
        }
    }
    return st;
}

static rot_status request_wlr_frame(const rot_screen_stream *stream, output_slot *s) {
    struct zwlr_screencopy_manager_v1 *mgr = stream->cap->wlr_mgr;
    const rot_wl_output *o = &stream->cap->outputs[s->output_idx];
    if (!o->active || o->output == NULL || mgr == NULL) {
        return ROT_ERR_WAYLAND;
    }
    const rot_grab *g = &s->grab;
    if (g->w == rot_wl_output_logical_w(o) && g->h == rot_wl_output_logical_h(o)) {
        s->wlr_frm = zwlr_screencopy_manager_v1_capture_output(mgr, 0, o->output);
    } else {
        s->wlr_frm = zwlr_screencopy_manager_v1_capture_output_region(mgr, 0, o->output, g->x, g->y, g->w, g->h);
    }
    if (s->wlr_frm == NULL) {
        return ROT_ERR_WAYLAND;
    }
    zwlr_screencopy_frame_v1_add_listener(s->wlr_frm, &wlr_frm_listener, s);
    s->frame_transform = o->transform;
    s->pending = true;
    return ROT_OK;
}

static void forget_damage(output_slot *s) {
    s->dmg_count = 0U;
    s->dmg_overflow = false;
    s->buf_is_older = false;
}

static rot_status submit_slot(rot_screen_stream *stream, output_slot *s) {
    reset_frame_state(s);
    s->fills += 1U;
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
        for (size_t i = 0; s->buf_is_older && !s->buf_needs_full_damage && i < s->dmg_count; ++i) {
            const rot_damage_rect *d = &s->dmg[i];
            ext_image_copy_capture_frame_v1_damage_buffer(s->ext_frm, d->x, d->y, d->w, d->h);
        }
        forget_damage(s);
        ext_image_copy_capture_frame_v1_capture(s->ext_frm);
        s->pending = true;
        return ROT_OK;
    }

    forget_damage(s);
    return request_wlr_frame(stream, s);
}

static bool wlr_slot_ready_to_copy(const rot_screen_stream *stream, const output_slot *s) {
    if (!s->pending || s->wlr_copy_sent || s->frame_failed) {
        return false;
    }
    return (stream->cap->wlr_version >= 3U) ? s->wlr_buf_ready : s->wlr_got_buffer_event;
}

static rot_status advance_wlr_slot_list(rot_screen_stream *stream, output_slot *slots, size_t count, bool is_fallback) {
    for (size_t i = 0; i < count; ++i) {
        output_slot *s = &slots[i];
        if (!wlr_slot_ready_to_copy(stream, s)) {
            continue;
        }
        if (s->wlr_fmt_rank == 0 || s->wlr_w == 0U || s->wlr_h == 0U) {
            return ROT_ERR_UNSUPPORTED;
        }
        bool swap = rot_transform_swaps_axes(s->frame_transform);
        uint32_t upright_w = swap ? s->wlr_h : s->wlr_w;
        uint32_t upright_h = swap ? s->wlr_w : s->wlr_h;
        if (swap && upright_w == upright_h) {
            return ROT_ERR_UNSUPPORTED; /* a square output: see grab_around */
        }
        if (upright_w != s->grab.pw || upright_h != s->grab.ph) {
            rot_grab whole = whole_output(&stream->cap->outputs[s->output_idx]);
            if (s->grab.w == whole.w && s->grab.h == whole.h) {
                return ROT_ERR_UNSUPPORTED;
            }
            s->grab = whole;
            reset_frame_state(s);
            rot_status st = request_wlr_frame(stream, s);
            if (st != ROT_OK) {
                return st;
            }
            continue;
        }
        if (s->buf.buffer == NULL || s->buf.width != s->wlr_w || s->buf.height != s->wlr_h ||
            s->buf.stride != s->wlr_stride || s->buf.wl_format != s->wlr_fmt) {
            shm_buf_free(&s->buf);
            rot_status st = shm_buf_alloc(stream->cap->shm, s->wlr_w, s->wlr_h, s->wlr_stride, s->wlr_fmt, &s->buf);
            if (st != ROT_OK) {
                return st;
            }
        }
        if (!is_fallback && s->has_delivered && stream->cap->wlr_version >= 2U) {
            zwlr_screencopy_frame_v1_copy_with_damage(s->wlr_frm, s->buf.buffer);
        } else {
            zwlr_screencopy_frame_v1_copy(s->wlr_frm, s->buf.buffer);
        }
        s->wlr_copy_sent = true;
    }
    return ROT_OK;
}

static bool slot_damage_touches_region(const output_slot *s) {
    if (!s->has_delivered || s->dmg_overflow || s->dmg_count == 0U) {
        return true;
    }
    int64_t rx0 = (int64_t)s->geom.src_x0 - (int64_t)s->grab.px;
    int64_t ry0 = (int64_t)s->geom.src_y0 - (int64_t)s->grab.py;
    int64_t rx1 = rx0 + (int64_t)s->geom.src_w;
    int64_t ry1 = ry0 + (int64_t)s->geom.src_h;
    for (size_t i = 0; i < s->dmg_count; ++i) {
        int64_t ux0 = 0;
        int64_t uy0 = 0;
        int64_t ux1 = 0;
        int64_t uy1 = 0;
        rot_transform_damage_to_upright(s->dmg[i], s->buf.width, s->buf.height, s->frame_transform, &ux0, &uy0, &ux1,
                                        &uy1);
        if (ux0 < rx1 && ux1 > rx0 && uy0 < ry1 && uy1 > ry0) {
            return true;
        }
    }
    return false;
}

static const uint8_t *slot_pixel(const output_slot *s, uint32_t ux, uint32_t uy, uint32_t bpp) {
    const shm_buf *b = &s->buf;
    uint32_t bx = 0U;
    uint32_t by = 0U;
    rot_transform_inverse_pixel(ux, uy, b->width, b->height, s->last_transform, &bx, &by);
    uint32_t raw_y = s->last_y_invert ? (b->height - 1U - by) : by;
    return b->data + (size_t)raw_y * b->stride + (size_t)bx * bpp;
}

/* COUNT pixels of an upright row. Along it the buffer is walked in steps of one size, whatever the transform. */
static void read_row(const rot_screen_stream *stream, const output_slot *s, uint32_t x, uint32_t y, uint32_t count,
                     uint8_t *dst) {
    const uint32_t bpp = rot_shm_format_bpp(s->buf.wl_format);
    const uint8_t *first = slot_pixel(s, x, y, bpp);
    ptrdiff_t step = count > 1U ? slot_pixel(s, x + 1U, y, bpp) - first : (ptrdiff_t)bpp;
    rot_shm_convert_line(first, step, count, s->buf.wl_format, s->color, dst);
    for (uint32_t i = 0; stream->windows_only && i < count; ++i) {
        dst[(size_t)i * 4U + 3U] = first[(ptrdiff_t)i * step + 3];
    }
}

static void stretch_slot_to_conv(rot_screen_stream *stream, const output_slot *s) {
    const rot_slot_geom *g = &s->geom;
    const uint32_t x = (uint32_t)g->src_x0 - s->grab.px;
    const uint32_t y = (uint32_t)g->src_y0 - s->grab.py;
    uint8_t *rows[2] = {stream->stretch_rows, stream->stretch_rows + (size_t)g->src_w * 4U};
    uint32_t held[2] = {UINT32_MAX, UINT32_MAX};
    for (uint32_t r = 0; r < g->slice_h; ++r) {
        const uint32_t at = rot_stretch_at(r, g->slice_h, g->src_h);
        const uint32_t want[2] = {at >> 8, (at >> 8) + ((at & 255U) != 0U)};
        if (held[1] == want[0]) {
            uint8_t *other = rows[0];
            rows[0] = rows[1];
            rows[1] = other;
            held[1] = held[0];
            held[0] = want[0];
        }
        for (int i = 0; i < (want[1] > want[0] ? 2 : 1); ++i) {
            if (held[i] != want[i]) {
                read_row(stream, s, x, y + want[i], g->src_w, rows[i]);
                held[i] = want[i];
            }
        }
        rot_stretch_row(rows[0], want[1] > want[0] ? rows[1] : rows[0], at & 255U, g->src_w, g->slice_w,
                        stream->conv_buf + ((size_t)g->dst_y0 + r) * stream->conv_stride + (size_t)g->dst_x0 * 4U);
    }
}

static void blit_slot_to_conv(rot_screen_stream *stream, const output_slot *s) {
    const shm_buf *b = &s->buf;
    bool swap = rot_transform_swaps_axes(s->last_transform);
    int64_t upright_w = swap ? b->height : b->width;
    int64_t upright_h = swap ? b->width : b->height;
    int64_t sx0 = (int64_t)s->geom.src_x0 - (int64_t)s->grab.px;
    int64_t sy0 = (int64_t)s->geom.src_y0 - (int64_t)s->grab.py;
    int64_t dx0 = s->geom.dst_x0;
    uint32_t bpp = rot_shm_format_bpp(b->wl_format);
    if (bpp == 0U) {
        return;
    }
    if (slot_is_stretched(s)) {
        if (sx0 >= 0 && sy0 >= 0 && sx0 + s->geom.src_w <= upright_w && sy0 + s->geom.src_h <= upright_h) {
            stretch_slot_to_conv(stream, s);
        }
        return;
    }
    int64_t c0 = 0;
    c0 = -sx0 > c0 ? -sx0 : c0;
    c0 = -dx0 > c0 ? -dx0 : c0;
    int64_t c1 = s->geom.slice_w;
    c1 = upright_w - sx0 < c1 ? upright_w - sx0 : c1;
    c1 = (int64_t)stream->dst_w - dx0 < c1 ? (int64_t)stream->dst_w - dx0 : c1;
    if (c0 >= c1) {
        return;
    }

    for (uint32_t r = 0; r < s->geom.slice_h; ++r) {
        int64_t uy = sy0 + (int64_t)r;
        int64_t dy = (int64_t)s->geom.dst_y0 + (int64_t)r;
        if (uy < 0 || dy < 0 || uy >= upright_h || dy >= (int64_t)stream->dst_h) {
            continue;
        }
        read_row(stream, s, (uint32_t)(sx0 + c0), (uint32_t)uy, (uint32_t)(c1 - c0),
                 stream->conv_buf + (size_t)dy * stream->conv_stride + (size_t)(dx0 + c0) * 4U);
    }
}

static bool slot_can_zero_copy(const rot_screen_stream *stream, const output_slot *s) {
    if (stream->slot_count != 1U || s->last_transform != WL_OUTPUT_TRANSFORM_NORMAL || s->last_y_invert) {
        return false;
    }
    if (!rot_color_desc_is_sdr(s->color) || !rot_shm_format_is_direct(s->buf.wl_format)) {
        return false;
    }
    if (s->geom.dst_x0 != 0 || s->geom.dst_y0 != 0 || s->geom.slice_w != stream->dst_w ||
        s->geom.slice_h != stream->dst_h) {
        return false;
    }
    int64_t sx0 = (int64_t)s->geom.src_x0 - (int64_t)s->grab.px;
    int64_t sy0 = (int64_t)s->geom.src_y0 - (int64_t)s->grab.py;
    return sx0 >= 0 && sy0 >= 0 && sx0 + (int64_t)stream->dst_w <= (int64_t)s->buf.width &&
           sy0 + (int64_t)stream->dst_h <= (int64_t)s->buf.height;
}

static rot_status publish_frame(rot_screen_stream *stream, rot_frame *out) {
    if (stream->slot_count == 1U && slot_can_zero_copy(stream, &stream->slots[0])) {
        free_conv_buf(stream);
        const output_slot *s = &stream->slots[0];
        const uint8_t *base = s->buf.data + (size_t)((uint32_t)s->geom.src_y0 - s->grab.py) * s->buf.stride +
                              (size_t)((uint32_t)s->geom.src_x0 - s->grab.px) * 4U;
        *out = (rot_frame){
            .width = stream->dst_w,
            .height = stream->dst_h,
            .stride = s->buf.stride,
            .pixels = base,
            .bgr = rot_shm_format_is_bgr(s->buf.wl_format),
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

static bool stream_needs_rebuild(const rot_screen_stream *stream) {
    if (stream->cap->topology_gen != stream->applied_topology_gen ||
        outputs_gen(stream->cap) != stream->applied_outputs_gen) {
        return true;
    }
    for (size_t i = 0; i < stream->slot_count; ++i) {
        const output_slot *s = &stream->slots[i];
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

static bool has_idle_slots(const rot_screen_stream *stream) {
    for (size_t i = 0; i < stream->slot_count; ++i) {
        if (!stream->slots[i].pending) {
            return true;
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

/* Lends the buffer of a frame to the caller, and takes the one before it for the next frame. */
static bool swap_buffers(const rot_screen_stream *stream, output_slot *s) {
    bool knows_changes = s->lent.buffer != NULL && s->fills == 1U && s->dmg_count > 0U && !s->dmg_overflow;
    if (stream->backend == BACKEND_EXT && s->lent.buffer == NULL) {
        const shm_buf *b = &s->buf;
        if (shm_buf_alloc(stream->cap->shm, b->width, b->height, b->stride, b->wl_format, &s->lent) != ROT_OK) {
            return false;
        }
    }
    shm_buf next = s->lent;
    s->lent = s->buf;
    s->buf = next;
    s->buf_is_older = true;
    s->buf_needs_full_damage = !knows_changes;
    s->fills = 0U;
    return true;
}

/* Asks for the next frame before the caller works on this one, as the screen may be redrawn meanwhile. */
static void request_ahead(rot_screen_stream *stream, const rot_frame *lent) {
    if (stream->next_request_ns > monotonic_ns() ||
        (lent->pixels != stream->conv_buf && !swap_buffers(stream, &stream->slots[0]))) {
        return;
    }
    /* What fails here is tried again by the next poll. */
    if (submit_idle_slots(stream) == ROT_OK) {
        (void)wl_display_flush(stream->cap->display);
    }
}

/* A frame comes with a redraw, which is rarely when it is due. Half an interval early or late keeps the rate. */
static void pace_next_request(rot_screen_stream *stream, int64_t now) {
    if (stream->min_interval_ns == 0) {
        return;
    }
    const int64_t half = stream->min_interval_ns / 2;
    const int64_t due = stream->paced_ns + stream->min_interval_ns;
    const int64_t earliest = now - half;
    stream->paced_ns = due > earliest ? due : earliest;
    stream->next_request_ns = stream->paced_ns + half;
}

static rot_status rebuild_stream(rot_screen_stream *stream, bool submit) {
    cancel_wlr_fallback(stream);
    for (size_t i = 0; i < stream->slot_count; ++i) {
        reset_frame_state(&stream->slots[i]);
    }
    /* Roundtrip so pending wl_output and xdg_output updates settle before checking scale. */
    rot_status st = rot_wl_roundtrip(stream->cap->display, INIT_TIMEOUT_MS);
    if (st != ROT_OK) {
        return st;
    }
    st = setup_slots(stream);
    if (st != ROT_OK || !submit) {
        return st;
    }
    return submit_idle_slots(stream);
}

static rot_status start_wlr_fallback(rot_screen_stream *stream) {
    if (stream->cap->wlr_mgr == NULL || stream->slot_count == 0U || stream->windows_only) {
        stream->first_fallback_ns = 0;
        return ROT_OK;
    }
    cancel_wlr_fallback(stream);
    for (size_t i = 0; i < stream->slot_count; ++i) {
        const output_slot *src = &stream->slots[i];
        const rot_wl_output *o = &stream->cap->outputs[src->output_idx];
        if (!o->active || o->output == NULL) {
            cancel_wlr_fallback(stream);
            return ROT_ERR_EMPTY;
        }
        output_slot *fb = &stream->wlr_fb_slots[i];
        *fb = (output_slot){
            .output_idx = src->output_idx,
            .color = src->color,
            .geom = src->geom,
            .grab = grab_around(&src->geom, o),
        };
        rot_status st = request_wlr_frame(stream, fb);
        if (st != ROT_OK) {
            cancel_wlr_fallback(stream);
            return st;
        }
        stream->wlr_fb_count = i + 1U;
    }
    stream->wlr_fb_active = true;
    stream->wlr_fb_deadline_ns = monotonic_ns() + (int64_t)WLR_FALLBACK_TIMEOUT_MS * (int64_t)NS_PER_MS;
    stream->first_fallback_ns = 0;
    return ROT_OK;
}

static bool needs_all_slots(const rot_screen_stream *stream) {
    return (!stream->delivered_first || stream->conv_buf_needs_all_slots) && stream->slot_count > 1U;
}

static bool all_frames_ready(const output_slot *slots, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (!slots[i].frame_ready) {
            return false;
        }
    }
    return true;
}

static rot_status step_wlr_fallback(rot_screen_stream *stream, rot_frame *out, bool *out_delivered) {
    *out_delivered = false;
    if (!stream->wlr_fb_active) {
        return ROT_OK;
    }
    rot_status st = advance_wlr_slot_list(stream, stream->wlr_fb_slots, stream->wlr_fb_count, true);
    if (st != ROT_OK) {
        cancel_wlr_fallback(stream);
        return (st == ROT_ERR_NO_MEMORY || st == ROT_ERR_WAYLAND) ? st : ROT_OK;
    }
    for (size_t i = 0; i < stream->wlr_fb_count; ++i) {
        if (stream->wlr_fb_slots[i].frame_failed) {
            cancel_wlr_fallback(stream);
            return ROT_OK;
        }
    }
    if (!all_frames_ready(stream->wlr_fb_slots, stream->wlr_fb_count)) {
        if (monotonic_ns() >= stream->wlr_fb_deadline_ns) {
            cancel_wlr_fallback(stream);
        }
        return ROT_OK;
    }
    st = ensure_conv_buf(stream);
    if (st != ROT_OK) {
        cancel_wlr_fallback(stream);
        return st;
    }
    for (size_t i = 0; i < stream->wlr_fb_count; ++i) {
        output_slot *fb = &stream->wlr_fb_slots[i];
        fb->last_transform = fb->frame_transform;
        fb->last_y_invert = fb->frame_y_invert;
        blit_slot_to_conv(stream, fb);
    }
    cancel_wlr_fallback(stream);
    *out = (rot_frame){
        .width = stream->dst_w,
        .height = stream->dst_h,
        .stride = stream->conv_stride,
        .pixels = stream->conv_buf,
        .bgr = false,
    };
    *out_delivered = true;
    return ROT_OK;
}

static rot_status process_ready_slots(rot_screen_stream *stream, bool *out_ready) {
    *out_ready = false;
    if (needs_all_slots(stream)) {
        if (!all_frames_ready(stream->slots, stream->slot_count)) {
            return ROT_OK;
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
        stream->conv_buf_needs_all_slots = false;
        *out_ready = true;
        return ROT_OK;
    }

    bool delivered_any = false;
    for (size_t i = 0; i < stream->slot_count; ++i) {
        output_slot *s = &stream->slots[i];
        if (!s->frame_ready) {
            continue;
        }
        bool touched = slot_damage_touches_region(s);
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
    if (cfg->windows_only) {
        rot_status opened = rot_wl_windows_open(capture);
        if (opened != ROT_OK) {
            return opened;
        }
    }
    stream_backend backend = BACKEND_EXT;
    if (cfg->windows_only || (capture->ext_copy_mgr != NULL && capture->ext_source_mgr != NULL)) {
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
    stream->windows_only = cfg->windows_only;
    if (cfg->max_fps > 0.0) {
        double period_ns = 1e9 / cfg->max_fps;
        double max_period_ns = 3600.0 * 1e9;
        if (!isfinite(period_ns) || period_ns > max_period_ns) {
            period_ns = max_period_ns;
        }
        stream->min_interval_ns = (int64_t)llround(period_ns);
    }

    rot_status st = setup_slots(stream);
    if (st == ROT_ERR_UNSUPPORTED && stream->backend == BACKEND_EXT && capture->wlr_mgr != NULL && !cfg->windows_only) {
        stream->backend = BACKEND_WLR;
        st = setup_slots(stream);
    }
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
    rot_screen_stream_cancel_poll(stream);
    destroy_all_slots(stream);
    free_conv_buf(stream);
    free(stream);
}

double rot_screen_stream_scale(const rot_screen_stream *stream) {
    if (stream == NULL || !isfinite(stream->scale) || stream->scale <= 0.0) {
        return 1.0;
    }
    return stream->scale;
}

size_t rot_screen_stream_outputs(const rot_screen_stream *stream, rot_box *out, size_t capacity) {
    size_t count = stream != NULL ? stream->slot_count : 0U;
    for (size_t i = 0; i < count && i < capacity; ++i) {
        const rot_slot_geom *g = &stream->slots[i].geom;
        int64_t x1 = (int64_t)g->dst_x0 + g->slice_w;
        int64_t y1 = (int64_t)g->dst_y0 + g->slice_h;
        out[i] = (rot_box){.x0 = g->dst_x0 > 0 ? (int32_t)g->dst_x0 : 0,
                           .y0 = g->dst_y0 > 0 ? (int32_t)g->dst_y0 : 0,
                           .x1 = (int32_t)(x1 < stream->dst_w ? x1 : stream->dst_w),
                           .y1 = (int32_t)(y1 < stream->dst_h ? y1 : stream->dst_h)};
    }
    return count;
}

void rot_screen_stream_cancel_poll(rot_screen_stream *stream) {
    if (stream == NULL || !stream->read_prepared) {
        return;
    }
    if (stream->cap != NULL && stream->cap->display != NULL) {
        wl_display_cancel_read(stream->cap->display);
    }
    stream->read_prepared = false;
}

/* Whether a step would get anywhere without waiting. A frame that waits for its neighbours is no work. */
static bool stream_has_ready_work(const rot_screen_stream *stream) {
    if (stream_needs_rebuild(stream)) {
        return true;
    }
    if (needs_all_slots(stream) && all_frames_ready(stream->slots, stream->slot_count)) {
        return true;
    }
    for (size_t i = 0; i < stream->slot_count; ++i) {
        const output_slot *s = &stream->slots[i];
        if (s->frame_failed || (s->frame_ready && !needs_all_slots(stream))) {
            return true;
        }
        if (stream->backend == BACKEND_WLR && wlr_slot_ready_to_copy(stream, s)) {
            return true;
        }
    }
    if (stream->wlr_fb_active) {
        if (all_frames_ready(stream->wlr_fb_slots, stream->wlr_fb_count)) {
            return true;
        }
        for (size_t i = 0; i < stream->wlr_fb_count; ++i) {
            const output_slot *fb = &stream->wlr_fb_slots[i];
            if (fb->frame_failed || wlr_slot_ready_to_copy(stream, fb)) {
                return true;
            }
        }
    }
    return false;
}

static rot_status retry_failed_slots(rot_screen_stream *stream) {
    for (size_t i = 0; i < stream->slot_count; ++i) {
        output_slot *s = &stream->slots[i];
        if (!s->frame_failed) {
            continue;
        }
        if (stream->consecutive_failures >= MAX_REBUILDS_PER_CALL) {
            return ROT_ERR_WAYLAND;
        }
        stream->consecutive_failures += 1;
        s->buf_needs_full_damage = true;
        rot_status st = submit_slot(stream, s);
        if (st != ROT_OK) {
            return st;
        }
    }
    return ROT_OK;
}

rot_status rot_screen_stream_prepare_poll(rot_screen_stream *stream, int *out_fd, short *out_events,
                                          int *out_timeout_ms) {
    if (stream == NULL || out_fd == NULL || out_events == NULL || out_timeout_ms == NULL || stream->read_prepared) {
        return ROT_ERR_INVALID_ARG;
    }
    int64_t now = monotonic_ns();
    if (!stream->delivered_first && !stream->wlr_fb_active && stream->first_fallback_ns == 0 &&
        stream->backend == BACKEND_EXT && stream->cap->wlr_mgr != NULL) {
        stream->first_fallback_ns = now + (int64_t)FIRST_FRAME_FALLBACK_MS * (int64_t)NS_PER_MS;
    }
    bool pacing = stream->delivered_first && has_idle_slots(stream) && stream->next_request_ns > 0 &&
                  now < stream->next_request_ns;
    if (!pacing && !stream_needs_rebuild(stream)) {
        rot_status st = submit_idle_slots(stream);
        if (st != ROT_OK) {
            return st;
        }
    }

    struct wl_display *dpy = stream->cap->display;
    while (wl_display_prepare_read(dpy) != 0) {
        if (wl_display_dispatch_pending(dpy) < 0) {
            return (errno == EINTR) ? ROT_ERR_CANCELLED : ROT_ERR_WAYLAND;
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
    } else if (stream->wlr_fb_active) {
        timeout_ms = compute_wait_ms(-1, 0, stream->wlr_fb_deadline_ns, now);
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
        if (stream->consecutive_rebuilds >= MAX_REBUILDS_PER_CALL) {
            return ROT_ERR_WAYLAND;
        }
        stream->consecutive_rebuilds += 1;
        bool submit =
            !stream->delivered_first || stream->next_request_ns == 0 || monotonic_ns() >= stream->next_request_ns;
        rot_status st = rebuild_stream(stream, submit);
        if (st != ROT_OK) {
            return st;
        }
        return ROT_ERR_EMPTY;
    }
    stream->consecutive_rebuilds = 0;

    if (stream->delivered_first && has_idle_slots(stream) &&
        (stream->next_request_ns == 0 || monotonic_ns() >= stream->next_request_ns)) {
        rot_status st = submit_idle_slots(stream);
        if (st != ROT_OK) {
            return st;
        }
    }
    rot_status st = ROT_OK;
    if (stream->backend == BACKEND_WLR) {
        st = advance_wlr_slot_list(stream, stream->slots, stream->slot_count, false);
        if (st != ROT_OK) {
            return st;
        }
    }
    bool ready = false;
    st = process_ready_slots(stream, &ready);
    if (st != ROT_OK) {
        return st;
    }
    if (ready) {
        cancel_wlr_fallback(stream);
        st = publish_frame(stream, out);
        if (st != ROT_OK) {
            return st;
        }
        stream->first_fallback_ns = 0;
        stream->consecutive_failures = 0;
        pace_next_request(stream, monotonic_ns());
        if (stream->delivered_first) { /* A single picture needs no second one. */
            request_ahead(stream, out);
        }
        stream->delivered_first = true;
        return ROT_OK;
    }
    st = retry_failed_slots(stream);
    if (st != ROT_OK) {
        return st;
    }
    if (!stream->delivered_first && !stream->wlr_fb_active && stream->first_fallback_ns > 0 &&
        monotonic_ns() >= stream->first_fallback_ns) {
        st = start_wlr_fallback(stream);
        if (st != ROT_OK && st != ROT_ERR_EMPTY) {
            return st;
        }
    }
    if (stream->wlr_fb_active) {
        bool fb_ready = false;
        st = step_wlr_fallback(stream, out, &fb_ready);
        if (st != ROT_OK) {
            return st;
        }
        if (fb_ready) {
            stream->delivered_first = true;
            stream->conv_buf_needs_all_slots = false;
            stream->first_fallback_ns = 0;
            stream->consecutive_failures = 0;
            pace_next_request(stream, monotonic_ns());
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
            return (errno == EINTR) ? ROT_ERR_CANCELLED : ROT_ERR_WAYLAND;
        }
        if ((revents & POLLHUP) != 0 || wl_display_get_error(dpy) != 0) {
            return ROT_ERR_WAYLAND;
        }
        if ((revents & POLLOUT) != 0 && wl_display_flush(dpy) < 0 && errno != EAGAIN) {
            return ROT_ERR_WAYLAND;
        }
    } else {
        wl_display_cancel_read(dpy);
        if ((revents & POLLOUT) != 0 && wl_display_flush(dpy) < 0 && errno != EAGAIN) {
            return ROT_ERR_WAYLAND;
        }
        if (wl_display_dispatch_pending(dpy) < 0) {
            return (errno == EINTR) ? ROT_ERR_CANCELLED : ROT_ERR_WAYLAND;
        }
        if (wl_display_get_error(dpy) != 0) {
            return ROT_ERR_WAYLAND;
        }
    }
    return finish_poll_step(stream, out);
}

rot_status rot_screen_stream_next(rot_screen_stream *stream, int timeout_ms, rot_frame *out) {
    if (stream == NULL || out == NULL || stream->read_prepared) {
        return ROT_ERR_INVALID_ARG;
    }
    int64_t start_ns = monotonic_ns();
    int64_t deadline_ns = (timeout_ms >= 0) ? (start_ns + (int64_t)timeout_ms * (int64_t)NS_PER_MS) : 0;

    for (;;) {
        int fd = -1;
        short events = 0;
        int stream_to = -1;
        rot_status st = rot_screen_stream_prepare_poll(stream, &fd, &events, &stream_to);
        if (st != ROT_OK) {
            return st;
        }
        int64_t now = monotonic_ns();
        /* Past the deadline one step still takes what has come, and work left over earns no other. */
        const bool last = timeout_ms >= 0 && now >= deadline_ns;
        int wait_ms = stream_to;
        if (timeout_ms >= 0) {
            int rem_ms = compute_wait_ms(timeout_ms, deadline_ns, 0, now);
            if (wait_ms < 0 || rem_ms < wait_ms) {
                wait_ms = rem_ms;
            }
        }
        struct pollfd pfd = {
            .fd = fd,
            .events = events,
        };
        int rc = poll(&pfd, 1U, wait_ms);
        if (rc < 0) {
            int err = errno;
            rot_screen_stream_cancel_poll(stream);
            return (err == EINTR) ? ROT_ERR_CANCELLED : ROT_ERR_WAYLAND;
        }
        short revents = (rc > 0) ? pfd.revents : 0;
        st = rot_screen_stream_finish_poll(stream, revents, out);
        if (st != ROT_ERR_EMPTY || last) {
            return st;
        }
    }
}
