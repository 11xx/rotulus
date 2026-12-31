#define _GNU_SOURCE

#include "cli_capture.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>

#include "beneath.h"
#include "cli_output.h"
#include "cli_signals.h"
#include "clipboard.h"
#include "cli_snip.h"
#include "engine/page.h"
#include "lazy.h"
#include "overlay.h"
#include "scroll_end.h"
#include "screen_stream.h"
#include "selector.h"
#include "shelf.h"
#include "shelf_socket.h"
#include "wayland_capture.h"
#include "wayland_capture_internal.h"

enum {
    ROT_NS_PER_MS = 1000000,
    ROT_NS_PER_SEC = 1000000000,
};

static const uint32_t ROT_LOST_BORDER_RGBA = UINT32_C(0xEB6F92FF);

typedef struct scroll_loop_state {
    rot_origin origin;
    bool locked;
    uint32_t trailing_lost;
    rot_status error_status;
    bool error_from_stream;
} scroll_loop_state;

/* What the pile gets to open with, once everything the scroll held is closed. */
typedef struct scroll_arrival {
    bool wanted;
    char id[ROT_ID_LEN + 1];
    rot_image preview;
} scroll_arrival;

static int64_t monotonic_ns(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * (int64_t)ROT_NS_PER_SEC + (int64_t)ts.tv_nsec;
}

static int64_t compute_deadline_ns(bool has_duration, double duration_sec) {
    if (!has_duration) {
        return 0;
    }
    int64_t now = monotonic_ns();
    double max_sec = (double)(INT64_MAX - now) / (double)ROT_NS_PER_SEC;
    if (duration_sec >= max_sec) {
        return INT64_MAX;
    }
    int64_t delta = (int64_t)(duration_sec * (double)ROT_NS_PER_SEC);
    return (delta > INT64_MAX - now) ? INT64_MAX : (now + delta);
}

/* The first line has always been there, and later ones tell more. */
static bool write_ready_file(const char *path, const char *layers) {
    if (!rot_cli_ensure_parent_dir(path)) {
        return false;
    }
    char tmp[4096];
    int n = snprintf(tmp, sizeof tmp, "%s.%ld.tmp", path, (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof tmp) {
        return false;
    }
    (void)unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) {
        return false;
    }
    FILE *fp = fdopen(fd, "w");
    if (fp == NULL) {
        close(fd);
        (void)unlink(tmp);
        return false;
    }
    fprintf(fp, "ready\nlayers=%s\n", layers);
    bool err = ferror(fp) != 0;
    if (fclose(fp) != 0 || err) {
        (void)unlink(tmp);
        return false;
    }
    if (rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return false;
    }
    return true;
}

static bool remove_ready_file(const char *path) {
    if (unlink(path) == 0 || errno == ENOENT) {
        return true;
    }
    fprintf(stderr, "rotulus: could not remove ready file %s (%s)\n", path, strerror(errno));
    return false;
}

static bool tool_in_path(const char *name) {
    const char *path_env = getenv("PATH");
    if (path_env == NULL) {
        return false;
    }
    char *copy = strdup(path_env);
    if (copy == NULL) {
        return false;
    }
    bool found = false;
    char *saveptr = NULL;
    for (char *dir = strtok_r(copy, ":", &saveptr); dir != NULL; dir = strtok_r(NULL, ":", &saveptr)) {
        char candidate[4096];
        int n = snprintf(candidate, sizeof candidate, "%s/%s", dir, name);
        struct stat st = {0};
        if (n > 0 && (size_t)n < sizeof candidate && stat(candidate, &st) == 0 && S_ISREG(st.st_mode) &&
            access(candidate, X_OK) == 0) {
            found = true;
            break;
        }
    }
    free(copy);
    return found;
}

static bool probe_dir_writable(const char *dir) {
    struct stat st = {0};
    if (stat(dir, &st) == 0) {
        if (!S_ISDIR(st.st_mode)) {
            return false;
        }
#ifdef O_TMPFILE
        int fd = open(dir, O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
        if (fd >= 0) {
            close(fd);
            return true;
        }
        if (errno != EOPNOTSUPP && errno != EISDIR && errno != EINVAL && errno != ENOSYS) {
            return false;
        }
#endif
        char tmpl[4096];
        int n = snprintf(tmpl, sizeof tmpl, "%s/.rotulus-probe-XXXXXX", dir);
        if (n <= 0 || (size_t)n >= sizeof tmpl) {
            return false;
        }
        int pfd = mkostemp(tmpl, O_CLOEXEC);
        if (pfd < 0) {
            return false;
        }
        close(pfd);
        (void)unlink(tmpl);
        return true;
    }

    char parent[4096];
    int n = snprintf(parent, sizeof parent, "%s", dir);
    if (n <= 0 || (size_t)n >= sizeof parent) {
        return false;
    }
    for (;;) {
        char *slash = strrchr(parent, '/');
        if (slash == NULL) {
            return access(".", W_OK | X_OK) == 0;
        }
        if (slash == parent) {
            return access("/", W_OK | X_OK) == 0;
        }
        *slash = '\0';
        if (stat(parent, &st) == 0) {
            return S_ISDIR(st.st_mode) && access(parent, W_OK | X_OK) == 0;
        }
        if (errno != ENOENT) {
            return false;
        }
    }
}

static void doctor_reg_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
    (void)reg;
    (void)name;
    (void)version;
    bool *found = data;
    if (strcmp(iface, "zwlr_layer_shell_v1") == 0) {
        *found = true;
    }
}

static void doctor_reg_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data;
    (void)reg;
    (void)name;
}

static bool probe_layer_shell(void) {
    struct wl_display *dpy = wl_display_connect(NULL);
    if (dpy == NULL) {
        return false;
    }
    bool found = false;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    if (reg != NULL) {
        static const struct wl_registry_listener listener = {
            .global = doctor_reg_global,
            .global_remove = doctor_reg_remove,
        };
        wl_registry_add_listener(reg, &listener, &found);
        (void)wl_display_roundtrip(dpy);
        wl_registry_destroy(reg);
    }
    wl_display_disconnect(dpy);
    return found;
}

static bool inspect_config_path(const rot_cli_opts *opts, char *cfg_path, size_t cfg_cap, const char **out_state) {
    if (opts != NULL && opts->config_path != NULL && opts->config_path[0] != '\0') {
        int n = snprintf(cfg_path, cfg_cap, "%s", opts->config_path);
        if (n <= 0 || (size_t)n >= cfg_cap) {
            cfg_path[0] = '\0';
            *out_state = "invalid path";
            return false;
        }
    } else {
        rot_default_config_path(cfg_path, cfg_cap);
    }
    struct stat st = {0};
    if (stat(cfg_path, &st) == 0) {
        if (S_ISREG(st.st_mode)) {
            *out_state = "ok";
            return true;
        }
        *out_state = "not a regular file";
        return false;
    }
    if (errno == ENOENT) {
        *out_state = "default";
        return true;
    }
    *out_state = "unreadable";
    return false;
}

int rot_cmd_doctor(const rot_cli_opts *opts, const rot_config *cfg) {
    (void)cfg;
    rot_wl_capture *wl = NULL;
    rot_wl_caps caps = {0};
    bool wl_ok = rot_wl_open(&wl) == ROT_OK;
    if (wl_ok) {
        caps = rot_wl_capabilities(wl);
        rot_wl_close(wl);
    }
    bool layer_ok = wl_ok && probe_layer_shell();

    char cfg_path[4096] = "";
    const char *cfg_state = "unknown";
    bool cfg_ok = inspect_config_path(opts, cfg_path, sizeof cfg_path, &cfg_state);

    char cache_dir[4096] = "";
    bool cache_ok = rot_cli_resolve_cache_dir(cache_dir, sizeof cache_dir) && probe_dir_writable(cache_dir);

    printf("config: %s (%s)\n", cfg_path, cfg_state);
    printf("cache: %s (%s)\n", cache_ok ? "ok" : "unwritable", cache_dir[0] != '\0' ? cache_dir : "unresolved");
    printf("wayland: %s (outputs=%u)\n", wl_ok ? "ok" : "unavailable", caps.output_count);
    printf("%-8s ext-image-copy-capture-v1\n", caps.has_ext_image_copy ? "ok" : "optional");
    printf("%-8s zwlr-screencopy-manager-v1\n", caps.has_wlr_screencopy ? "ok" : "optional");
    printf("%-8s hyprland-workspace-image-capture-source-v1\n", caps.has_window_source ? "ok" : "optional");
    printf("%-8s zxdg-output-manager-v1\n", caps.has_xdg_output ? "ok" : "optional");
    printf("%-8s zwlr-layer-shell-v1\n", layer_ok ? "ok" : "optional");
    printf("%-8s slurp\n", tool_in_path("slurp") ? "ok" : "optional");
    bool crypto_ok = rot_lazy_loads(ROT_SONAME_CRYPTO);
    printf("%-8s %s\n", crypto_ok ? "ok" : "missing", ROT_SONAME_CRYPTO);
    printf("%-8s %s\n", rot_lazy_loads(ROT_SONAME_SYSTEMD) ? "ok" : "optional", ROT_SONAME_SYSTEMD);
    return (wl_ok && (caps.has_ext_image_copy || caps.has_wlr_screencopy) && cache_ok && cfg_ok && crypto_ok) ? 0 : 1;
}

int rot_cmd_signal(int sig) {
    rot_session_result res = rot_session_signal_at(NULL, sig, NULL);
    if (res == ROT_SESSION_NONE) {
        puts("no active scroll capture");
        return 1;
    }
    return (res == ROT_SESSION_OK) ? 0 : 2;
}

int rot_cmd_status(void) {
    rot_session_info info = {0};
    rot_session_result res = rot_session_read_at(NULL, &info);
    if (res == ROT_SESSION_NONE) {
        puts("no active scroll capture");
        return 1;
    }
    if (res != ROT_SESSION_OK) {
        fprintf(stderr, "rotulus: failed to read session state\n");
        return 2;
    }
    rot_session_write_json(stdout, &info);
    return 0;
}

static rot_image_format resolve_requested_format(const rot_cli_opts *opts, const rot_config *cfg) {
    rot_image_format fmt = cfg->format;
    if (opts->format_str != NULL) {
        (void)rot_cli_parse_format(opts->format_str, &fmt);
    }
    return fmt;
}

bool rot_check_destinations(const rot_cli_opts *opts, const rot_config *cfg) {
    if (opts->output != NULL && strcmp(opts->output, "-") == 0) {
        if (!strcmp(opts->cmd, "scroll") && !opts->foreground && !opts->has_duration) {
            fprintf(stderr, "rotulus: -o - requires --foreground or --duration\n");
            return false;
        }
        if (resolve_requested_format(opts, cfg) == ROT_FMT_JXL) {
            fprintf(stderr, "rotulus: standard output only supports PNG format\n");
            return false;
        }
    }
    return rot_cli_destinations_apart(opts);
}

int rot_report_slurp_failure(rot_slurp_status st) {
    if (st == ROT_SLURP_NOT_FOUND) {
        fprintf(stderr, "rotulus: slurp not found in PATH\n");
        return 2;
    }
    if (st == ROT_SLURP_ERROR) {
        fprintf(stderr, "rotulus: failed to read region from slurp\n");
        return 2;
    }
    fprintf(stderr, "rotulus: region selection cancelled\n");
    return 130;
}

int rot_cmd_shot(const rot_cli_opts *opts, const rot_config *cfg) {
    rot_sig_install();
    int rc = 2;
    rot_selector *selector = NULL;
    int shelf = -1;
    char geom_buf[128] = "";
    rot_rect rect = {0};
    if (opts->geometry != NULL) {
        int gn = snprintf(geom_buf, sizeof geom_buf, "%s", opts->geometry);
        if (gn <= 0 || (size_t)gn >= sizeof geom_buf || !rot_cli_parse_geometry(geom_buf, &rect)) {
            fprintf(stderr, "rotulus: invalid geometry %s\n", opts->geometry);
            goto done;
        }
    } else if (!opts->monitor && !opts->screen) {
        shelf = rot_shelf_select();
        int selection = rot_select_region(opts, cfg, geom_buf, sizeof geom_buf, &rect, &selector, NULL);
        if (selection != 0) {
            rc = selection;
            goto done;
        }
    }

    rot_wl_capture *wl = NULL;
    if (rot_wl_open(&wl) != ROT_OK) {
        rc = rot_report_no_display();
        goto done;
    }
    if (opts->monitor || opts->screen) {
        if (!rot_output_bounds(wl, opts->monitor, &rect)) {
            fprintf(stderr, "rotulus: output not found or logical dimensions unavailable\n");
            rot_wl_close(wl);
            goto done;
        }
        int n = snprintf(geom_buf, sizeof geom_buf, "%d,%d %ux%u", rect.x, rect.y, rect.width, rect.height);
        if (n <= 0 || (size_t)n >= sizeof geom_buf) {
            rot_wl_close(wl);
            goto done;
        }
    }
    bool slurped = !opts->geometry && !opts->monitor && !opts->screen && !selector;
    rot_shot shot;
    rot_status st = rot_shot_take(wl, rect, rot_layers_excluded(opts, cfg), slurped, &shelf, &shot);
    rot_shelf_release(shelf);
    shelf = -1;
    rot_selector_close(selector);
    selector = NULL;
    if (st == ROT_ERR_CANCELLED || rot_sig_cancel_requested()) {
        rc = 130;
    } else if (st != ROT_OK) {
        fprintf(stderr, "rotulus: capture failed (%s)\n", rot_status_name(st));
    } else {
        rot_row_source src = rot_cli_frame_row_source(&shot.frame);
        rot_cli_part part = {.width = shot.frame.width, .height = shot.frame.height};
        rot_cli_result res = {
            .geometry = geom_buf,
            .layers_excluded = shot.layers_excluded,
            .parts = &part,
            .part_count = 1U,
        };
        rot_image_format req_fmt = resolve_requested_format(opts, cfg);
        rc = rot_cli_commit_capture(opts, cfg, &src, &res, req_fmt, "shot");
    }
    rot_shot_free(&shot);
    rot_wl_close(wl);
done:
    rot_shelf_release(shelf);
    rot_selector_close(selector);
    rot_sig_close();
    return rc;
}

static const char *capture_error_message(rot_status st, bool from_stream) {
    if (from_stream) {
        switch (st) {
        case ROT_ERR_UNSUPPORTED:
            return "output mode, position or scale changed during capture";
        case ROT_ERR_WAYLAND:
            return "Wayland display connection error during capture";
        case ROT_ERR_NO_MEMORY:
            return "out of memory while receiving frames";
        case ROT_ERR_NO_SPACE:
            return "no space left on disk while receiving frames";
        default:
            return "capture stream error";
        }
    }
    switch (st) {
    case ROT_ERR_NO_SPACE:
        return "no space left on disk during capture";
    case ROT_ERR_IO:
        return "cache I/O error during capture";
    case ROT_ERR_NO_MEMORY:
        return "out of memory while building capture";
    case ROT_ERR_OVERFLOW:
        return "capture dimensions exceeded limit";
    default:
        return "capture engine error";
    }
}

static int compute_poll_timeout(int stream_timeout, bool has_duration, int64_t deadline_ns) {
    int timeout = stream_timeout;
    if (has_duration) {
        int64_t rem_ns = deadline_ns - monotonic_ns();
        int dur_ms = 0;
        if (rem_ns > 0) {
            int64_t ms = (rem_ns + ROT_NS_PER_MS - 1) / ROT_NS_PER_MS;
            dur_ms = (ms > INT_MAX) ? INT_MAX : (int)ms;
        }
        if (timeout < 0 || dur_ms < timeout) {
            timeout = dur_ms;
        }
    }
    return timeout;
}

static void apply_page_step(scroll_loop_state *st, const rot_page_step *step, rot_overlay *ov) {
    switch (step->event) {
    case ROT_PAGE_LOST:
        st->locked = false;
        st->trailing_lost += 1U;
        break;
    case ROT_PAGE_FOLLOWED:
    case ROT_PAGE_BROKEN:
    case ROT_PAGE_JOINED:
        st->locked = true;
        st->trailing_lost = 0U;
        break;
    case ROT_PAGE_SAME:
        break;
    }
    if (ov != NULL) {
        rot_overlay_set_locked(ov, st->locked);
    }
}

static void run_scroll_loop(rot_screen_stream *stream, rot_page *page, rot_overlay *ov, const rot_cli_opts *opts,
                            scroll_loop_state *state) {
    int64_t deadline_ns = compute_deadline_ns(opts->has_duration, opts->duration);
    int sig_fd = rot_sig_fd();

    while (!rot_sig_finish_requested() && !rot_sig_cancel_requested()) {
        if (opts->has_duration && monotonic_ns() >= deadline_ns) {
            break;
        }
        int stream_fd = -1;
        short stream_ev = 0;
        int stream_to = -1;
        rot_status pst = rot_screen_stream_prepare_poll(stream, &stream_fd, &stream_ev, &stream_to);
        if (pst != ROT_OK) {
            state->error_status = pst;
            state->error_from_stream = true;
            break;
        }

        short ov_ev = 0;
        int ov_fd = (ov != NULL) ? rot_overlay_prepare_poll(ov, &ov_ev) : -1;

        struct pollfd pfds[3] = {0};
        nfds_t nfds = 0U;
        nfds_t sig_idx = (nfds_t)-1;
        if (sig_fd >= 0) {
            sig_idx = nfds;
            pfds[nfds++] = (struct pollfd){.fd = sig_fd, .events = POLLIN};
        }
        nfds_t stream_idx = nfds;
        pfds[nfds++] = (struct pollfd){.fd = stream_fd, .events = stream_ev};
        nfds_t ov_idx = (nfds_t)-1;
        if (ov_fd >= 0) {
            ov_idx = nfds;
            pfds[nfds++] = (struct pollfd){.fd = ov_fd, .events = ov_ev};
        }

        int wait_ms = compute_poll_timeout(stream_to, opts->has_duration, deadline_ns);
        int fade_ms = rot_overlay_timeout(ov);
        if (fade_ms >= 0 && (wait_ms < 0 || fade_ms < wait_ms)) {
            wait_ms = fade_ms;
        }
        int pr = poll(pfds, nfds, wait_ms);
        if (pr < 0 && errno != EINTR) {
            rot_overlay_finish_poll(ov, 0);
            rot_screen_stream_cancel_poll(stream);
            state->error_status = ROT_ERR_WAYLAND;
            state->error_from_stream = true;
            break;
        }
        if (pr > 0 && sig_idx != (nfds_t)-1 && (pfds[sig_idx].revents & POLLIN) != 0) {
            rot_sig_drain();
        }
        short ov_rev = (pr > 0 && ov_idx != (nfds_t)-1) ? pfds[ov_idx].revents : 0;
        rot_overlay_finish_poll(ov, ov_rev);
        if (rot_sig_finish_requested() || rot_sig_cancel_requested()) {
            rot_screen_stream_cancel_poll(stream);
            break;
        }

        short stream_rev = (pr > 0) ? pfds[stream_idx].revents : 0;
        rot_frame frame = {0};
        rot_status fst = rot_screen_stream_finish_poll(stream, stream_rev, &frame);
        if (rot_sig_finish_requested() || rot_sig_cancel_requested()) {
            break;
        }
        if (fst == ROT_OK && state->origin.layers_excluded && !rot_beneath_filled(&frame)) {
            continue; /* A window moved away, and what is there instead is not known. */
        }
        if (fst == ROT_OK) {
            rot_page_step step = {0};
            rot_status ast = rot_page_add(page, &frame, &step);
            if (ast != ROT_OK) {
                state->error_status = ast;
                state->error_from_stream = false;
                break;
            }
            apply_page_step(state, &step, ov);
        } else if (fst != ROT_ERR_EMPTY && fst != ROT_ERR_CANCELLED) {
            state->error_status = fst;
            state->error_from_stream = true;
            break;
        }
    }
}

/* An image that loads after the last movement comes with a single frame, and the still screen sends no other. */
static void take_last_look(rot_wl_capture *wl, rot_rect rect, rot_page *page, scroll_loop_state *state) {
    rot_page_live live = {0};
    rot_page_live_info(page, &live);
    rot_image shot = {0};
    if (!live.unconfirmed || state->error_status != ROT_OK || rot_sig_cancel_requested() ||
        (state->origin.layers_excluded ? rot_beneath_grab(wl, rect, &shot) : rot_wl_grab(wl, rect, &shot)) != ROT_OK) {
        return;
    }
    const rot_frame frame = {.pixels = shot.rgba, .stride = shot.stride, .width = shot.width, .height = shot.height};
    rot_status st = rot_page_confirm(page, &frame);
    if (st != ROT_OK && st != ROT_ERR_INVALID_ARG) {
        state->error_status = st;
    }
    rot_image_free(&shot);
}

static bool build_scroll_parts_and_gaps(const rot_page_part *parts, size_t part_count, uint32_t trailing_lost,
                                        rot_cli_part **out_parts, rot_cli_gap **out_gaps, size_t *out_gap_count,
                                        uint32_t *out_content_h) {
    rot_cli_part *cli_parts = (part_count > 0U) ? calloc(part_count, sizeof *cli_parts) : NULL;
    rot_cli_gap *cli_gaps = calloc(part_count + 1U, sizeof *cli_gaps);
    if ((part_count > 0U && cli_parts == NULL) || cli_gaps == NULL) {
        free(cli_parts);
        free(cli_gaps);
        return false;
    }

    uint32_t content_height = 0U;
    size_t gap_count = 0U;
    for (size_t i = 0U; i < part_count; ++i) {
        uint32_t pw = (uint32_t)(parts[i].bounds.x1 - parts[i].bounds.x0);
        uint32_t ph = (uint32_t)(parts[i].bounds.y1 - parts[i].bounds.y0);
        cli_parts[i] = (rot_cli_part){
            .x = 0U,
            .y = parts[i].y_start,
            .width = pw,
            .height = ph,
            .averaged = parts[i].averaged,
        };
        content_height += ph;
        if (i > 0U && cli_parts[i - 1U].height > 0U) {
            cli_gaps[gap_count] = (rot_cli_gap){
                .after_y = cli_parts[i - 1U].y + cli_parts[i - 1U].height - 1U,
                .rejected_frames = parts[i].lost_before,
                .mark_y = parts[i].mark_y,
                .mark_height = parts[i].mark_height,
            };
            snprintf(cli_gaps[gap_count].reason, sizeof cli_gaps[gap_count].reason, "tracking-lost");
            gap_count += 1U;
        }
    }
    if (trailing_lost > 0U && part_count > 0U && cli_parts[part_count - 1U].height > 0U) {
        cli_gaps[gap_count] = (rot_cli_gap){
            .after_y = cli_parts[part_count - 1U].y + cli_parts[part_count - 1U].height - 1U,
            .rejected_frames = trailing_lost,
            .mark_y = 0U,
            .mark_height = 0U,
        };
        snprintf(cli_gaps[gap_count].reason, sizeof cli_gaps[gap_count].reason, "tracking-lost");
        gap_count += 1U;
    }

    *out_parts = cli_parts;
    *out_gaps = cli_gaps;
    *out_gap_count = gap_count;
    *out_content_h = content_height;
    return true;
}

static int finish_and_write_scroll(const rot_cli_opts *opts, const rot_config *cfg, const char *geom_buf,
                                   rot_page *page, double scale, uint32_t init_h, const scroll_loop_state *loop_st,
                                   scroll_arrival *arrival) {
    bool use_marks = opts->marks_set ? opts->marks : cfg->marks;
    rot_row_source source = {0};
    rot_status st = rot_page_finish(page, use_marks, scale, &source);
    if (st != ROT_OK) {
        fprintf(stderr, "rotulus: assembly failed (%s)\n", rot_status_name(st));
        return 2;
    }

    size_t part_count = 0U;
    const rot_page_part *parts = rot_page_parts(page, &part_count);
    rot_page_stats stats = rot_page_statistics(page);

    rot_cli_part *cli_parts = NULL;
    rot_cli_gap *cli_gaps = NULL;
    size_t gap_count = 0U;
    uint32_t content_height = 0U;
    if (!build_scroll_parts_and_gaps(parts, part_count, loop_st->trailing_lost, &cli_parts, &cli_gaps, &gap_count,
                                     &content_height)) {
        fprintf(stderr, "rotulus: out of memory preparing capture record\n");
        return 2;
    }

    uint32_t accepted = (stats.frames >= stats.same + stats.lost) ? (stats.frames - stats.same - stats.lost) : 0U;
    rot_cli_capture_stats cstats = {
        .attempted_frames = stats.frames,
        .accepted_frames = accepted,
        .duplicate_frames = stats.same,
        .rejected_frames = stats.lost,
        .document_height = content_height,
        .document_travel = (content_height > init_h) ? (content_height - init_h) : 0U,
        .frames = stats.frames,
        .same = stats.same,
        .exact = stats.exact,
        .approximate = stats.approximate,
        .lost = stats.lost,
        .fixed_cells = stats.fixed_cells,
        .memory_bytes = stats.memory_bytes,
        .spilled_bytes = stats.spilled_bytes,
    };

    const char *err_msg = NULL;
    if (loop_st->error_status != ROT_OK) {
        err_msg = capture_error_message(loop_st->error_status, loop_st->error_from_stream);
        fprintf(stderr, "rotulus: %s (%s); saving captured portion\n", err_msg, rot_status_name(loop_st->error_status));
    }

    rot_cli_result res = {
        .geometry = geom_buf,
        .origin = &loop_st->origin,
        .layers_excluded = loop_st->origin.layers_excluded,
        .parts = cli_parts,
        .part_count = part_count,
        .gaps = cli_gaps,
        .gap_count = gap_count,
        .capture = &cstats,
        .error_status = loop_st->error_status,
        .error_message = err_msg,
    };
    rot_image_format req_fmt = resolve_requested_format(opts, cfg);
    int rc = rot_cli_commit_capture(opts, cfg, &source, &res, req_fmt, "scroll");
    if (arrival->wanted && res.recent_id[0]) {
        memcpy(arrival->id, res.recent_id, sizeof arrival->id);
        rot_shelf_thumbnail(source, &arrival->preview);
    }
    free(cli_parts);
    free(cli_gaps);
    return rc;
}

/* A low frame rate would pass for a screen at rest, so the wait has a stream of its own. A failure shows again in the
 * stream that opens next. */
static bool wait_for_slurp(rot_wl_capture *wl, rot_rect rect) {
    const rot_screen_stream_config cfg = {.region = rect};
    rot_screen_stream *stream = NULL;
    rot_status st = rot_screen_stream_open(wl, &cfg, &stream);
    if (st == ROT_OK) {
        rot_frame frame = {0};
        rot_image kept = {0};
        st = rot_first_frame(wl, stream, true, &kept, &frame);
        rot_image_free(&kept);
        rot_screen_stream_close(stream);
    }
    return st != ROT_ERR_CANCELLED;
}

/* Says why it failed, except for a cancel. */
static rot_status open_screen(rot_wl_capture *wl, rot_rect rect, double fps, bool slurped, rot_screen_stream **out,
                              rot_frame *first) {
    if (slurped && !wait_for_slurp(wl, rect)) {
        return ROT_ERR_CANCELLED;
    }
    const rot_screen_stream_config cfg = {.region = rect, .max_fps = fps};
    rot_screen_stream *stream = NULL;
    rot_status st = rot_screen_stream_open(wl, &cfg, &stream);
    if (st != ROT_OK && st != ROT_ERR_CANCELLED) {
        fprintf(stderr, "rotulus: failed to open capture stream (%s)\n", rot_status_name(st));
    }
    if (st != ROT_OK) {
        return st;
    }
    st = rot_first_frame(wl, stream, false, NULL, first);
    if (st != ROT_OK) {
        if (st != ROT_ERR_CANCELLED) {
            fprintf(stderr, "rotulus: initial capture failed (%s)\n", rot_status_name(st));
        }
        rot_screen_stream_close(stream);
        return st;
    }
    *out = stream;
    return ROT_OK;
}

static rot_status open_scroll_pipeline(const rot_cli_opts *opts, const rot_config *cfg, rot_rect rect, bool slurped,
                                       int *shelf, rot_wl_capture **out_wl, rot_screen_stream **out_stream,
                                       rot_page **out_page, rot_overlay **out_ov, uint32_t *out_init_h,
                                       rot_origin *origin) {
    rot_wl_capture *wl = NULL;
    rot_status st = rot_wl_open(&wl);
    if (st != ROT_OK) {
        (void)rot_report_no_display();
        return st;
    }

    const bool use_overlay = opts->overlay_set ? opts->overlay : cfg->overlay_enabled;
    if (*shelf < 0 && use_overlay && wl->has_layer_shell && wl->has_presentation) {
        rot_shelf_attend(opts, cfg);
    }
    const double fps = opts->fps_set ? opts->fps : cfg->fps;
    rot_frame first = {0};
    rot_screen_stream *stream = rot_layers_excluded(opts, cfg) ? rot_beneath_stream(wl, rect, fps, &first) : NULL;
    origin->layers_excluded = stream != NULL;
    if (stream != NULL) {
        *shelf = rot_shelf_beneath(*shelf, rect);
    } else {
        *shelf = rot_shelf_frame(*shelf, rect, true);
        st = open_screen(wl, rect, fps, slurped, &stream, &first);
        if (st != ROT_OK) {
            rot_wl_close(wl);
            return st;
        }
    }

    if (!rot_capture_origin(origin, wl, rect, rot_screen_stream_scale(stream))) {
        rot_screen_stream_close(stream);
        rot_wl_close(wl);
        return ROT_ERR_OVERFLOW;
    }
    if (opts->replaces) {
        memcpy(origin->replaces, opts->replaces, sizeof origin->replaces);
        if (!rot_matches_snip(cfg, origin, &first)) {
            origin->replaces[0] = 0;
        }
    }
    rot_page *page = NULL;
    enum { OUTPUTS = 8 };
    rot_box outputs[OUTPUTS];
    size_t output_count = rot_screen_stream_outputs(stream, outputs, OUTPUTS);
    const rot_page_config pcfg = {.outputs = outputs, .output_count = output_count <= OUTPUTS ? output_count : 0U};
    st = rot_page_open(&pcfg, &page);
    if (st == ROT_OK) {
        rot_page_step step = {0};
        st = rot_page_add(page, &first, &step);
    }
    if (st != ROT_OK) {
        fprintf(stderr, "rotulus: failed to initialise capture page (%s)\n", rot_status_name(st));
        rot_page_close(page);
        rot_screen_stream_close(stream);
        rot_wl_close(wl);
        return st;
    }

    rot_overlay *ov = NULL;
    if (use_overlay) {
        rot_status ov_st = rot_overlay_open_region(rect, cfg->overlay_width, cfg->overlay_color_rgba,
                                                   ROT_LOST_BORDER_RGBA, !cfg->motion, &ov);
        if (ov_st != ROT_OK) {
            fprintf(stderr, "rotulus: warning: overlay disabled (%s)\n", rot_status_name(ov_st));
        }
    }

    *out_wl = wl;
    *out_stream = stream;
    *out_page = page;
    *out_ov = ov;
    *out_init_h = first.height;
    return ROT_OK;
}

static int claim_foreground_session(const rot_cli_opts *opts, rot_session_handle *preclaimed,
                                    rot_session_handle *local_session, rot_session_handle **out_session) {
    if (preclaimed != NULL || opts->no_session) {
        *out_session = preclaimed;
        return 0;
    }
    pid_t conflict_pid = 0;
    const char *init_phase = (opts->geometry == NULL) ? "selecting" : "starting";
    rot_session_result claim = rot_session_claim_at(NULL, init_phase, opts->geometry, local_session, &conflict_pid);
    if (claim == ROT_SESSION_CONFLICT) {
        fprintf(stderr, "rotulus: scroll capture already active (pid %ld)\n", (long)conflict_pid);
        return 3;
    }
    if (claim != ROT_SESSION_OK) {
        fprintf(stderr, "rotulus: failed to claim global scroll session\n");
        return 2;
    }
    *out_session = local_session;
    return 0;
}

int rot_cmd_scroll_foreground(const rot_cli_opts *opts, const rot_config *cfg, rot_session_handle *preclaimed) {
    scroll_arrival arrival = {0};
    rot_selector *selector = NULL;
    int shelf = -1;
    char geom_buf[128] = "";
    rot_rect rect = {0};
    if (opts->geometry != NULL) {
        int gn = snprintf(geom_buf, sizeof geom_buf, "%s", opts->geometry);
        if (gn <= 0 || (size_t)gn >= sizeof geom_buf || !rot_cli_parse_geometry(geom_buf, &rect)) {
            fprintf(stderr, "rotulus: invalid geometry %s\n", opts->geometry);
            rot_session_release(preclaimed);
            if (preclaimed != NULL) {
                rot_sig_close();
            }
            return 2;
        }
    }

    if (preclaimed == NULL) {
        rot_sig_install();
    }
    rot_session_handle local_session = {0};
    rot_session_handle *session = NULL;
    int claim_rc = claim_foreground_session(opts, preclaimed, &local_session, &session);
    if (claim_rc != 0) {
        rot_sig_close();
        return claim_rc;
    }

    int rc = 2;
    /* A marker left by a killed capture says nothing about this one. */
    if (opts->ready_file != NULL && !remove_ready_file(opts->ready_file)) {
        goto cleanup;
    }
    if (opts->geometry == NULL) {
        if (rot_sig_cancel_requested() || rot_sig_finish_requested()) {
            fprintf(stderr, "rotulus: region selection cancelled\n");
            rc = 130;
            goto cleanup;
        }
        shelf = rot_shelf_select();
        int selection = rot_select_region(opts, cfg, geom_buf, sizeof geom_buf, &rect, &selector, NULL);
        if (selection != 0) {
            rc = selection;
            goto cleanup;
        }
    }
    if (rot_sig_cancel_requested()) {
        rc = 130;
        goto cleanup;
    }
    rot_wl_capture *wl = NULL;
    rot_screen_stream *stream = NULL;
    rot_page *page = NULL;
    rot_overlay *ov = NULL;
    uint32_t init_h = 0U;
    scroll_loop_state loop_st = {.locked = true};
    rot_status st = open_scroll_pipeline(opts, cfg, rect, !opts->geometry && !selector, &shelf, &wl, &stream, &page,
                                         &ov, &init_h, &loop_st.origin);
    if (st != ROT_OK) {
        rc = (st == ROT_ERR_CANCELLED || rot_sig_cancel_requested()) ? 130 : 2;
        if (rc == 2 && preclaimed != NULL) { /* A detached scroll has no other way to tell. */
            rot_notify_failure(opts->notify_set ? opts->notify : cfg->capture_notify, st);
        }
        goto cleanup;
    }

    rot_selector_close(selector);
    selector = NULL;
    const char *layers = rot_layers_name(loop_st.origin.layers_excluded);
    if (session != NULL && rot_session_update(session, "capturing", geom_buf, layers) != ROT_SESSION_OK) {
        fprintf(stderr, "rotulus: warning: failed to update session phase to capturing\n");
    }
    bool ready = opts->ready_file == NULL || write_ready_file(opts->ready_file, layers);
    if (ready) {
        rot_scroll_end end = {0};
        if (session != NULL) { /* Both ways out end the one capture that has the session. */
            rot_scroll_end_open(&end, cfg);
        }
        run_scroll_loop(stream, page, ov, opts, &loop_st);
        rot_scroll_end_close(&end);
        take_last_look(wl, rect, page, &loop_st);
    } else {
        fprintf(stderr, "rotulus: could not create ready file %s\n", opts->ready_file);
    }
    double scale = rot_screen_stream_scale(stream);
    /* The Scroll button belongs to a pile, which sees the new picture by itself. */
    arrival.wanted = cfg->shelf_enabled && !opts->replaces && wl->has_layer_shell && wl->has_presentation;

    rot_overlay_close(ov);
    rot_screen_stream_close(stream);
    rot_wl_close(wl);
    if (ready && opts->ready_file != NULL) {
        (void)remove_ready_file(opts->ready_file);
    }
    if (!ready || rot_sig_cancel_requested()) {
        rot_page_close(page);
        rc = ready ? 130 : 2;
        goto cleanup;
    }

    if (session != NULL && rot_session_update(session, "assembling", geom_buf, layers) != ROT_SESSION_OK) {
        fprintf(stderr, "rotulus: warning: failed to update session phase to assembling\n");
    }
    rc = finish_and_write_scroll(opts, cfg, geom_buf, page, scale, init_h, &loop_st, &arrival);
    rot_page_close(page);

cleanup:
    rot_shelf_release(shelf);
    rot_selector_close(selector);
    rot_session_release(session);
    rot_sig_close();
    if (arrival.id[0]) {
        rot_shelf_publish(opts, cfg, arrival.id, arrival.preview);
    }
    rot_image_free(&arrival.preview);
    return rc;
}

static void redirect_stdio_devnull(int *keep_fd) {
    if (*keep_fd <= STDERR_FILENO) {
        int moved = fcntl(*keep_fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
        if (moved >= 0) {
            close(*keep_fd);
            *keep_fd = moved;
        }
    }
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        (void)dup2(devnull, STDIN_FILENO);
        (void)dup2(devnull, STDOUT_FILENO);
        (void)dup2(devnull, STDERR_FILENO);
        if (devnull > STDERR_FILENO) {
            close(devnull);
        }
    }
}

static void run_detached_child(const rot_cli_opts *opts, const rot_config *cfg, int ready_write_fd) {
    setsid();
    redirect_stdio_devnull(&ready_write_fd);
    rot_sig_install();
    const char *init_phase = (opts->geometry == NULL) ? "selecting" : "starting";
    for (int attempt = 0; attempt < 3; ++attempt) {
        rot_session_handle session = {0};
        pid_t conflict_pid = 0;
        rot_session_result claim = rot_session_claim_at(NULL, init_phase, opts->geometry, &session, &conflict_pid);
        if (claim == ROT_SESSION_OK) {
            char ok = 'O';
            ssize_t ignored = write(ready_write_fd, &ok, 1U);
            (void)ignored;
            close(ready_write_fd);
            int rc = rot_cmd_scroll_foreground(opts, cfg, &session);
            rot_store_sweep(cfg);
            _exit(rc);
        }
        if (claim == ROT_SESSION_CONFLICT) {
            rot_session_result sig_res = rot_session_signal_at(NULL, SIGUSR1, NULL);
            if (sig_res == ROT_SESSION_OK) {
                char tog = 'T';
                ssize_t ignored = write(ready_write_fd, &tog, 1U);
                (void)ignored;
                close(ready_write_fd);
                _exit(0);
            }
            if (sig_res == ROT_SESSION_NONE) {
                continue;
            }
            break;
        }
        break;
    }
    char err = 'E';
    ssize_t ignored = write(ready_write_fd, &err, 1U);
    (void)ignored;
    close(ready_write_fd);
    _exit(2);
}

int rot_cmd_scroll_detached(const rot_cli_opts *opts, const rot_config *cfg) {
    if (opts->ready_file != NULL) {
        fprintf(stderr, "rotulus: --ready-file requires --foreground or --duration\n");
        return 2;
    }
    if (opts->no_session) {
        fprintf(stderr, "rotulus: --no-session requires --foreground or --duration\n");
        return 2;
    }
    if (opts->geometry != NULL) {
        rot_rect check_rect = {0};
        if (!rot_cli_parse_geometry(opts->geometry, &check_rect)) {
            fprintf(stderr, "rotulus: invalid geometry %s\n", opts->geometry);
            return 2;
        }
    }

    rot_session_result sig_res = rot_session_signal_at(NULL, SIGUSR1, NULL);
    if (sig_res == ROT_SESSION_OK) {
        return 0;
    }
    if (sig_res != ROT_SESSION_NONE) {
        fprintf(stderr, "rotulus: failed to inspect global scroll session\n");
        return 2;
    }

    int ready_fds[2] = {-1, -1};
    if (pipe(ready_fds) != 0) {
        fprintf(stderr, "rotulus: failed to create startup pipe\n");
        return 2;
    }
    pid_t child = fork();
    if (child < 0) {
        close(ready_fds[0]);
        close(ready_fds[1]);
        return 2;
    }
    if (child == 0) {
        close(ready_fds[0]);
        run_detached_child(opts, cfg, ready_fds[1]);
    }
    close(ready_fds[1]);

    char state = 'E';
    ssize_t got = -1;
    do {
        got = read(ready_fds[0], &state, 1U);
    } while (got < 0 && errno == EINTR);
    close(ready_fds[0]);
    if (got != 1) {
        return 2;
    }
    return (state == 'O' || state == 'T') ? 0 : 2;
}
