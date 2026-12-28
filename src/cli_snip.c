#define _GNU_SOURCE
#include "cli_snip.h"

#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cli_output.h"
#include "cli_recent.h"
#include "cli_signals.h"
#include "cli_text.h"
#include "clipboard.h"
#include "selector.h"
#include "session.h"
#include "shelf.h"
#include "shelf_socket.h"
#include "wayland_capture_internal.h"

bool rot_output_bounds(const rot_wl_capture *wl, const char *monitor, rot_rect *rect) {
    int32_t left = INT32_MAX, top = INT32_MAX;
    int64_t right = INT64_MIN, bottom = INT64_MIN;
    for (size_t i = 0; i < wl->output_count; i++) {
        const rot_wl_output *o = &wl->outputs[i];
        if (!o->active || (monitor && strcmp(o->name, monitor))) {
            continue;
        }
        if (o->logical_w <= 0 || o->logical_h <= 0) {
            return false;
        }
        if (o->logical_x < left) {
            left = o->logical_x;
        }
        if (o->logical_y < top) {
            top = o->logical_y;
        }
        int64_t x = (int64_t)o->logical_x + o->logical_w;
        int64_t y = (int64_t)o->logical_y + o->logical_h;
        if (x > right) {
            right = x;
        }
        if (y > bottom) {
            bottom = y;
        }
    }
    if (right <= left || bottom <= top || right - left > UINT32_MAX || bottom - top > UINT32_MAX) {
        return false;
    }
    *rect = (rot_rect){.x = left, .y = top, .width = (uint32_t)(right - left), .height = (uint32_t)(bottom - top)};
    return true;
}

bool rot_capture_origin(rot_origin *origin, const rot_wl_capture *wl, rot_rect rect, double scale) {
    origin->scale = scale;
    int n = snprintf(origin->geometry, sizeof origin->geometry, "%d,%d %ux%u", rect.x, rect.y, rect.width, rect.height);
    if (n <= 0 || (size_t)n >= sizeof origin->geometry) {
        return false;
    }
    size_t len = 0;
    for (size_t i = 0; i < wl->output_count; i++) {
        const rot_wl_output *o = &wl->outputs[i];
        if (!o->active || (int64_t)rect.x + rect.width <= o->logical_x ||
            (int64_t)rect.y + rect.height <= o->logical_y || rect.x >= (int64_t)o->logical_x + o->logical_w ||
            rect.y >= (int64_t)o->logical_y + o->logical_h) {
            continue;
        }
        n = snprintf(origin->outputs + len, sizeof origin->outputs - len, "%s%s@%d,%d:%dx%d", len ? "," : "", o->name,
                     o->logical_x, o->logical_y, o->logical_w, o->logical_h);
        if (n <= 0 || (size_t)n >= sizeof origin->outputs - len) {
            return false;
        }
        len += (size_t)n;
    }
    return true;
}

int rot_report_no_display(void) {
    if (rot_sig_cancel_requested() || rot_sig_finish_requested()) {
        return 130;
    }
    fprintf(stderr, "rotulus: could not connect to Wayland display\n");
    return 2;
}

static int64_t now_ms(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void on_answer(void *data, struct wl_callback *callback, uint32_t serial) {
    (void)callback;
    (void)serial;
    *(bool *)data = true;
}

/* wl_display_roundtrip would sit out a signal for as long as the compositor stands still. */
static rot_status round_trip(struct wl_display *display) {
    static const struct wl_callback_listener listener = {.done = on_answer};
    bool answered = false;
    struct wl_callback *callback = wl_display_sync(display);
    if (!callback) {
        return ROT_ERR_WAYLAND;
    }
    rot_status st = wl_callback_add_listener(callback, &listener, &answered) == 0 ? ROT_OK : ROT_ERR_WAYLAND;
    while (st == ROT_OK && !answered) {
        if (rot_sig_cancel_requested() || rot_sig_finish_requested()) {
            st = ROT_ERR_CANCELLED;
        } else if (wl_display_prepare_read(display) != 0) {
            st = wl_display_dispatch_pending(display) < 0 ? ROT_ERR_WAYLAND : ROT_OK;
        } else {
            bool full = wl_display_flush(display) < 0;
            struct pollfd fds[] = {
                {.fd = wl_display_get_fd(display), .events = (short)(POLLIN | (full ? POLLOUT : 0))},
                {.fd = rot_sig_fd(), .events = POLLIN},
            };
            if (poll(fds, 2, -1) <= 0 || !(fds[0].revents & ~POLLOUT)) {
                wl_display_cancel_read(display);
            } else if (wl_display_read_events(display) < 0 || wl_display_dispatch_pending(display) < 0) {
                st = ROT_ERR_WAYLAND;
            }
        }
    }
    wl_callback_destroy(callback);
    return st;
}

/* A compositor can fade a stale layer after slurp exits. Identical frames can repeat mid-fade, so wait for region
 * damage to stop. A busy compositor can also stop mid-fade, and then it leaves the round trip after a step unanswered.
 * That time does not count, and if it was longer than the quiet that proves the end, the quiet before it proves nothing.
 */
rot_status rot_first_frame(rot_wl_capture *wl, rot_screen_stream *stream, bool slurped, rot_image *kept,
                           rot_frame *frame) {
    enum { FIRST_MS = 2000, STEP_MS = 20, QUIET_STEPS = 5, MAX_WAIT_MS = 1000 };
    rot_status st = rot_screen_stream_next(stream, FIRST_MS, frame);
    if (st != ROT_OK || !slurped) {
        return st;
    }
    st = rot_image_alloc(frame->width, frame->height, kept);
    int64_t left = MAX_WAIT_MS;
    for (int quiet = 0; st == ROT_OK && quiet < QUIET_STEPS && left > 0;) {
        /* The next frame may go into the buffer that this one lies in. */
        if (frame->pixels != kept->rgba) {
            rot_row_source rows = rot_cli_frame_row_source(frame);
            st = rows.read(rows.context, 0, frame->height, kept->rgba, kept->stride);
            if (st != ROT_OK) {
                break;
            }
            *frame = (rot_frame){
                .pixels = kept->rgba,
                .stride = kept->stride,
                .width = kept->width,
                .height = kept->height,
            };
        }
        int64_t begin = now_ms();
        rot_frame next = {0};
        st = rot_screen_stream_next(stream, left < STEP_MS ? (int)left : STEP_MS, &next);
        int64_t end = now_ms();
        left -= end - begin;
        if (st == ROT_OK) {
            *frame = next;
            quiet = 0;
        } else if (st == ROT_ERR_EMPTY) {
            st = round_trip(wl->display);
            quiet = now_ms() - end > QUIET_STEPS * STEP_MS ? 0 : quiet + 1;
        }
    }
    return st;
}

/* Work that a capture needs later and that runs beside the drag. */
typedef struct ahead {
    const rot_config *cfg;
    pthread_t connect, tidy;
    bool connecting, tidying;
    rot_wl_capture *wl;
} ahead;

static void *connect_ahead(void *data) {
    ahead *a = data;
    (void)rot_wl_open(&a->wl);
    return NULL;
}

static void *tidy_ahead(void *data) {
    ahead *a = data;
    rot_digest_prepare();
    rot_store_sweep(a->cfg);
    return NULL;
}

static void start_tidy(ahead *a) {
    a->tidying = pthread_create(&a->tidy, NULL, tidy_ahead, a) == 0;
}

static void on_press(void *data) {
    ahead *a = data;
    a->connecting = pthread_create(&a->connect, NULL, connect_ahead, a) == 0;
    start_tidy(a);
}

static rot_wl_capture *finish_connect(ahead *a) {
    if (a->connecting) {
        pthread_join(a->connect, NULL);
        a->connecting = false;
    }
    if (!a->wl) {
        (void)rot_wl_open(&a->wl);
    }
    return a->wl;
}

static void finish_tidy(ahead *a) {
    if (a->tidying) {
        pthread_join(a->tidy, NULL);
        a->tidying = false;
    }
}

static int capture(const rot_cli_opts *opts, ahead *work, rot_item *item, rot_image *preview, bool *show) {
    const rot_config *cfg = work->cfg;
    rot_screen_stream_config scfg = {0};
    rot_selector *selector = NULL;
    bool interactive = !opts->geometry && !opts->monitor && !opts->screen;
    int shelf = interactive ? rot_shelf_select() : -1;
    int rc = 0;
    if (interactive) {
        char buf[128];
        rc = rot_select_region(opts, cfg, buf, sizeof buf, &scfg.region, &selector,
                               &(rot_select_hook){.pressed = on_press, .data = work});
        if (rc != 0) {
            rot_shelf_release(shelf);
            if (work->connecting) {
                rot_wl_close(finish_connect(work));
            }
            return rc;
        }
    } else if (opts->geometry && !rot_cli_parse_geometry(opts->geometry, &scfg.region)) {
        fprintf(stderr, "rotulus: invalid geometry\n");
        return 2;
    }
    if (!work->tidying) {
        start_tidy(work);
    }
    rot_wl_capture *wl = finish_connect(work);
    if (!wl) {
        rc = rot_report_no_display();
        rot_selector_close(selector);
        rot_shelf_release(shelf);
        return rc;
    }
    if ((opts->monitor || opts->screen) && !rot_output_bounds(wl, opts->monitor, &scfg.region)) {
        fprintf(stderr, "rotulus: output not found or logical dimensions unavailable\n");
        rot_wl_close(wl);
        return 2;
    }
    *show = cfg->shelf_enabled && wl->has_layer_shell && wl->has_presentation;
    shelf = rot_shelf_frame(shelf, scfg.region, false);
    rot_screen_stream *stream = NULL;
    rot_frame frame = {0};
    rot_status st = rot_screen_stream_open(wl, &scfg, &stream);
    rot_image kept = {0};
    if (st == ROT_OK) {
        st = rot_first_frame(wl, stream, interactive && !selector, &kept, &frame);
    }
    rot_selector_close(selector);
    rot_shelf_release(shelf);
    if (st == ROT_OK && !rot_sig_cancel_requested()) {
        rot_origin origin = {.plain_shot = !strcmp(opts->cmd, "shot")};
        rot_store store = {0};
        rot_row_source src = rot_cli_frame_row_source(&frame);
        if (!rot_capture_origin(&origin, wl, scfg.region, rot_screen_stream_scale(stream))) {
            st = ROT_ERR_OVERFLOW;
        } else if (rot_store_begin(cfg, &src, &origin, false, &store, item)) {
            rot_store_finish(&store, cfg, item, true);
            if (*show) {
                rot_shelf_thumbnail(src, preview);
            }
        } else if (rot_store_fallback(&src, &origin, false, item)) {
            rc = 4;
        } else {
            st = ROT_ERR_IO;
        }
    }
    if (!item->record) {
        rc = rot_sig_cancel_requested() || st == ROT_ERR_CANCELLED ? 130 : 2;
        if (rc == 2) {
            fprintf(stderr, "rotulus: capture or publication failed (%s)\n", rot_status_name(st));
        }
    }
    rot_image_free(&kept);
    rot_screen_stream_close(stream);
    rot_wl_close(wl);
    return rc;
}

int rot_cmd_snip(const rot_cli_opts *opts, const rot_config *cfg) {
    rot_copy_mode mode = cfg->capture_copy;
    if (opts->copy && !rot_parse_copy(opts->copy, &mode)) {
        fprintf(stderr, "rotulus: --copy expects auto, image, path or none\n");
        return 2;
    }
    if (opts->finish_if_active) {
        rot_session_result result = rot_session_signal_at(NULL, SIGUSR1, NULL);
        if (result == ROT_SESSION_OK) {
            return 0;
        }
        if (result != ROT_SESSION_NONE) {
            fprintf(stderr, "rotulus: could not check or finish the active scroll\n");
            return 2;
        }
    }
    rot_sig_install();
    rot_item item = {0};
    rot_image preview = {0};
    bool show = false;
    ahead work = {.cfg = cfg};
    int rc = capture(opts, &work, &item, &preview, &show);
    rot_sig_close();
    finish_tidy(&work);
    if (!item.record) {
        rot_store_sweep(cfg);
        return rc;
    }
    if (item.id[0] && show) {
        rot_shelf_publish(opts, cfg, item.id, preview);
    } else if (item.id[0]) {
        rot_shelf_notify(ROT_SHELF_REFRESH);
    }
    rot_image_free(&preview);
    if (!opts->text) {
        if (mode == ROT_COPY_AUTO) {
            mode = item.id[0] && show ? ROT_COPY_NONE : ROT_COPY_IMAGE;
        }
        (void)rot_clipboard_copy(&item, mode, true);
    }
    if (opts->save && rc == 0 && !rot_recent_save(cfg, &item, NULL)) {
        fprintf(stderr, "rotulus: permanent save failed, temporary picture retained\n");
        rc = 2;
    }
    bool notify = opts->notify_set ? opts->notify : cfg->capture_notify;
    if (opts->text) {
        if (notify) {
            rot_notify_snip();
        }
        int text_rc = rot_cmd_text(opts, cfg, &item);
        json_decref(item.record);
        rot_store_sweep(cfg);
        return text_rc ? text_rc : rc;
    }
    if (opts->print_json) {
        if (json_dumpf(item.record, stdout, JSON_COMPACT) != 0) {
            rc = 2;
        }
        putchar('\n');
    } else {
        puts(item.path);
    }
    json_decref(item.record);
    rc = fflush(stdout) == 0 && !ferror(stdout) ? rc : 2;
    if (notify) {
        rot_notify_snip();
    }
    /* A pile that shows the picture has swept the store to find it. */
    if (!show) {
        rot_store_sweep(cfg);
    }
    return rc;
}

bool rot_prepare_replace(rot_cli_opts *opts, const rot_config *cfg, rot_origin *origin) {
    rot_store store = {0};
    if (!rot_store_open(&store, cfg)) {
        return false;
    }
    rot_item *item = rot_store_find(&store, opts->replaces);
    bool ok = item && rot_item_can_scroll(item);
    if (ok) {
        const char *geometry = rot_item_string(item, "geometry");
        rot_rect rect = {0};
        ok = rot_cli_parse_geometry(geometry, &rect) && strlen(geometry) < sizeof origin->geometry &&
             (!opts->geometry || !strcmp(opts->geometry, geometry));
        if (ok) {
            memcpy(origin->geometry, geometry, strlen(geometry) + 1);
            memcpy(origin->replaces, item->id, sizeof origin->replaces);
            opts->geometry = origin->geometry;
            opts->replaces = origin->replaces;
        }
    }
    rot_store_close(&store);
    return ok;
}

static bool same_pixels(const rot_row_source *saved, const rot_frame *frame) {
    if (saved->width != frame->width || saved->height != frame->height) {
        return false;
    }
    rot_row_source fresh = rot_cli_frame_row_source(frame);
    size_t stride = (size_t)frame->width * 4;
    uint8_t *rows = calloc(2, stride);
    if (!rows) {
        return false;
    }
    bool ok = true;
    for (uint32_t y = 0; y < frame->height; y++) {
        if (saved->read(saved->context, y, 1, rows, stride) != ROT_OK ||
            fresh.read(fresh.context, y, 1, rows + stride, stride) != ROT_OK || memcmp(rows, rows + stride, stride)) {
            ok = false;
            break;
        }
    }
    free(rows);
    return ok;
}

bool rot_matches_snip(const rot_config *cfg, const rot_origin *origin, const rot_frame *frame) {
    rot_store store = {0};
    if (!rot_store_open(&store, cfg)) {
        return false;
    }
    rot_item *item = rot_store_find(&store, origin->replaces);
    bool match = item && origin->outputs[0] && !strcmp(origin->outputs, rot_item_string(item, "outputs")) &&
                 !strcmp(origin->geometry, rot_item_string(item, "geometry")) &&
                 origin->scale == json_number_value(json_object_get(item->record, "scale"));
    char path[4096];
    if (match) {
        memcpy(path, item->path, strlen(item->path) + 1);
    }
    rot_store_close(&store);
    if (!match) {
        return false;
    }
    rot_picture *pic = NULL;
    rot_row_source saved = {0};
    if (rot_picture_open(path, &pic, &saved) != ROT_OK) {
        return false;
    }
    match = same_pixels(&saved, frame);
    rot_picture_close(pic);
    return match;
}
