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

#include "cli_output.h"
#include "cli_signals.h"
#include "engine/page.h"
#include "overlay.h"
#include "screen_stream.h"
#include "wayland_capture.h"

enum {
    ROT_NS_PER_MS = 1000000,
    ROT_NS_PER_SEC = 1000000000,
    ROT_INITIAL_GRAB_TIMEOUT_MS = 2000,
};

static const uint32_t ROT_LOST_BORDER_RGBA = UINT32_C(0xEB6F92FF);

typedef struct scroll_loop_state {
    bool locked;
    uint32_t trailing_lost;
    rot_status error_status;
    bool error_from_stream;
} scroll_loop_state;

static int64_t monotonic_ns(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * (int64_t)ROT_NS_PER_SEC + (int64_t)ts.tv_nsec;
}

static bool touch_atomic(const char *path) {
    if (!rot_cli_ensure_parent_dir(path)) {
        return false;
    }
    char tmp[4096];
    int n = snprintf(tmp, sizeof tmp, "%s.%ld.tmp", path, (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof tmp) {
        return false;
    }
    FILE *fp = fopen(tmp, "w");
    if (fp == NULL) {
        return false;
    }
    fputs("ready\n", fp);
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
        if (n > 0 && (size_t)n < sizeof candidate && access(candidate, X_OK) == 0) {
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

int rot_cmd_doctor(const rot_config *cfg) {
    (void)cfg;
    rot_wl_capture *wl = NULL;
    rot_wl_caps caps = {0};
    bool wl_ok = rot_wl_open(&wl) == ROT_OK;
    if (wl_ok) {
        caps = rot_wl_capabilities(wl);
        rot_wl_close(wl);
    }
    char cfg_path[4096];
    rot_default_config_path(cfg_path, sizeof cfg_path);
    char cache_dir[4096] = "";
    bool cache_ok = rot_cli_resolve_cache_dir(cache_dir, sizeof cache_dir) && probe_dir_writable(cache_dir);

    printf("config: %s\n", cfg_path);
    printf("cache: %s (%s)\n", cache_ok ? "ok" : "unwritable", cache_dir[0] != '\0' ? cache_dir : "unresolved");
    printf("wayland: %s (outputs=%u)\n", wl_ok ? "ok" : "unavailable", caps.output_count);
    printf("%-8s ext-image-copy-capture-v1\n", caps.has_ext_image_copy ? "ok" : "optional");
    printf("%-8s zwlr-screencopy-manager-v1\n", caps.has_wlr_screencopy ? "ok" : "optional");
    printf("%-8s zxdg-output-manager-v1\n", caps.has_xdg_output ? "ok" : "optional");
    printf("%-8s slurp\n", tool_in_path("slurp") ? "ok" : "optional");
    printf("%-8s libjxl (built-in)\n", "ok");
    return (wl_ok && (caps.has_ext_image_copy || caps.has_wlr_screencopy) && cache_ok) ? 0 : 1;
}

int rot_cmd_signal(int sig) {
    rot_session_result res = rot_session_signal_at(NULL, sig, NULL);
    if (res == ROT_SESSION_NONE) {
        puts("no active scroll capture");
        return 1;
    }
    return (res == ROT_SESSION_OK) ? 0 : 1;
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

int rot_cmd_shot(const rot_cli_opts *opts, const rot_config *cfg) {
    rot_sig_install();
    int rc = 2;
    char geom_buf[128] = "";
    rot_rect rect = {0};
    if (opts->geometry != NULL) {
        snprintf(geom_buf, sizeof geom_buf, "%s", opts->geometry);
        if (!rot_cli_parse_geometry(geom_buf, &rect)) {
            fprintf(stderr, "rotulus: invalid geometry %s\n", geom_buf);
            goto done;
        }
    } else if (!rot_cli_resolve_slurp(geom_buf, sizeof geom_buf, &rect)) {
        fprintf(stderr, "rotulus: region selection cancelled\n");
        rc = 130;
        goto done;
    }

    rot_wl_capture *wl = NULL;
    if (rot_wl_open(&wl) != ROT_OK) {
        fprintf(stderr, "rotulus: could not connect to Wayland display\n");
        goto done;
    }
    rot_screen_stream_config scfg = {.region = rect, .max_fps = 0.0};
    rot_screen_stream *stream = NULL;
    rot_status st = rot_screen_stream_open(wl, &scfg, &stream);
    if (st == ROT_ERR_MIXED_SCALE) {
        fprintf(stderr, "rotulus: region spans monitors with different scales\n");
        rot_wl_close(wl);
        goto done;
    }
    if (st != ROT_OK) {
        fprintf(stderr, "rotulus: capture setup failed (%s)\n", rot_status_name(st));
        rot_wl_close(wl);
        goto done;
    }

    rot_frame frame = {0};
    st = rot_screen_stream_next(stream, ROT_INITIAL_GRAB_TIMEOUT_MS, &frame);
    if (st == ROT_ERR_CANCELLED || rot_sig_cancel_requested()) {
        rc = 130;
    } else if (st != ROT_OK) {
        fprintf(stderr, "rotulus: capture failed (%s)\n", rot_status_name(st));
    } else {
        rot_row_source src = rot_cli_frame_row_source(&frame);
        rot_cli_part part = {.x = 0U, .y = 0U, .width = frame.width, .height = frame.height, .averaged = false};
        rot_cli_result res = {
            .geometry = geom_buf,
            .parts = &part,
            .part_count = 1U,
        };
        rot_image_format req_fmt = resolve_requested_format(opts, cfg);
        rc = rot_cli_commit_capture(opts, cfg, &src, &res, req_fmt, "screenshot");
    }
    rot_screen_stream_close(stream);
    rot_wl_close(wl);
done:
    rot_sig_close();
    return rc;
}

static const char *capture_error_message(rot_status st, bool from_stream) {
    if (from_stream) {
        switch (st) {
        case ROT_ERR_UNSUPPORTED:
            return "output mode or scale changed during capture";
        case ROT_ERR_WAYLAND:
            return "Wayland display connection error during capture";
        case ROT_ERR_NO_MEMORY:
            return "out of memory while receiving frames";
        default:
            return "capture stream error";
        }
    }
    switch (st) {
    case ROT_ERR_IO:
        return "disk full or cache I/O error during capture";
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
    int64_t deadline_ns =
        opts->has_duration ? (monotonic_ns() + (int64_t)(opts->duration * (double)ROT_NS_PER_SEC)) : 0;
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
        int pr = poll(pfds, nfds, wait_ms);
        if (pr < 0 && errno != EINTR) {
            rot_overlay_finish_poll(ov, 0);
            rot_frame unused = {0};
            (void)rot_screen_stream_finish_poll(stream, 0, &unused);
            state->error_status = ROT_ERR_WAYLAND;
            state->error_from_stream = true;
            break;
        }
        if (pr > 0 && sig_idx != (nfds_t)-1 && (pfds[sig_idx].revents & POLLIN) != 0) {
            rot_sig_drain();
        }
        short ov_rev = (pr > 0 && ov_idx != (nfds_t)-1) ? pfds[ov_idx].revents : 0;
        rot_overlay_finish_poll(ov, ov_rev);

        short stream_rev =
            (pr > 0 && !rot_sig_finish_requested() && !rot_sig_cancel_requested()) ? pfds[stream_idx].revents : 0;
        rot_frame frame = {0};
        rot_status fst = rot_screen_stream_finish_poll(stream, stream_rev, &frame);
        if (rot_sig_finish_requested() || rot_sig_cancel_requested()) {
            break;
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
                                   rot_page *page, double scale, uint32_t init_h, const scroll_loop_state *loop_st) {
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
        .parts = cli_parts,
        .part_count = part_count,
        .gaps = cli_gaps,
        .gap_count = gap_count,
        .capture = &cstats,
        .error_status = loop_st->error_status,
        .error_message = err_msg,
    };
    rot_image_format req_fmt = resolve_requested_format(opts, cfg);
    int rc = rot_cli_commit_capture(opts, cfg, &source, &res, req_fmt, "scrollshot");
    free(cli_parts);
    free(cli_gaps);
    return rc;
}

static rot_status open_scroll_pipeline(const rot_cli_opts *opts, const rot_config *cfg, rot_rect rect,
                                       rot_wl_capture **out_wl, rot_screen_stream **out_stream, rot_page **out_page,
                                       rot_overlay **out_ov, uint32_t *out_init_h) {
    rot_wl_capture *wl = NULL;
    rot_status st = rot_wl_open(&wl);
    if (st != ROT_OK) {
        fprintf(stderr, "rotulus: could not connect to Wayland display\n");
        return st;
    }
    char out_name[64] = "";
    rot_rect local_rect = {0};
    st = rot_wl_resolve_output(wl, rect, out_name, sizeof out_name, &local_rect);
    if (st == ROT_ERR_MIXED_SCALE) {
        fprintf(stderr, "rotulus: region spans monitors with different scales\n");
        rot_wl_close(wl);
        return st;
    }

    rot_screen_stream_config scfg = {
        .region = rect,
        .max_fps = opts->fps_set ? opts->fps : cfg->fps,
    };
    rot_screen_stream *stream = NULL;
    st = rot_screen_stream_open(wl, &scfg, &stream);
    if (st != ROT_OK) {
        fprintf(stderr, "rotulus: failed to open capture stream (%s)\n", rot_status_name(st));
        rot_wl_close(wl);
        return st;
    }

    rot_frame first = {0};
    st = rot_screen_stream_next(stream, ROT_INITIAL_GRAB_TIMEOUT_MS, &first);
    if (st != ROT_OK) {
        if (st != ROT_ERR_CANCELLED) {
            fprintf(stderr, "rotulus: initial capture failed (%s)\n", rot_status_name(st));
        }
        rot_screen_stream_close(stream);
        rot_wl_close(wl);
        return st;
    }

    rot_page *page = NULL;
    rot_page_config pcfg = {0};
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
    bool use_overlay = opts->overlay_set ? opts->overlay : cfg->overlay_enabled;
    if (use_overlay) {
        rot_status ov_st = rot_overlay_open(out_name, local_rect, cfg->overlay_width, cfg->overlay_color_rgba,
                                            ROT_LOST_BORDER_RGBA, &ov);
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
    char geom_buf[128] = "";
    rot_rect rect = {0};
    if (opts->geometry != NULL) {
        snprintf(geom_buf, sizeof geom_buf, "%s", opts->geometry);
        if (!rot_cli_parse_geometry(geom_buf, &rect)) {
            fprintf(stderr, "rotulus: invalid geometry %s\n", geom_buf);
            rot_session_release(preclaimed);
            return 2;
        }
    }

    rot_sig_install();
    rot_session_handle local_session = {0};
    rot_session_handle *session = NULL;
    int claim_rc = claim_foreground_session(opts, preclaimed, &local_session, &session);
    if (claim_rc != 0) {
        rot_sig_close();
        return claim_rc;
    }

    int rc = 2;
    bool ready_armed = false;
    if (opts->geometry == NULL) {
        if (rot_sig_cancel_requested() || rot_sig_finish_requested() ||
            !rot_cli_resolve_slurp(geom_buf, sizeof geom_buf, &rect)) {
            fprintf(stderr, "rotulus: region selection cancelled\n");
            rc = 130;
            goto cleanup;
        }
    }
    if (rot_sig_cancel_requested()) {
        rc = 130;
        goto cleanup;
    }
    if (opts->ready_file != NULL) {
        (void)unlink(opts->ready_file);
        ready_armed = true;
    }

    rot_wl_capture *wl = NULL;
    rot_screen_stream *stream = NULL;
    rot_page *page = NULL;
    rot_overlay *ov = NULL;
    uint32_t init_h = 0U;
    rot_status st = open_scroll_pipeline(opts, cfg, rect, &wl, &stream, &page, &ov, &init_h);
    if (st != ROT_OK) {
        rc = (st == ROT_ERR_CANCELLED || rot_sig_cancel_requested()) ? 130 : 2;
        goto cleanup;
    }

    if (session != NULL && rot_session_update(session, "capturing", geom_buf) != ROT_SESSION_OK) {
        fprintf(stderr, "rotulus: warning: failed to update session phase to capturing\n");
    }
    if (opts->ready_file != NULL) {
        (void)touch_atomic(opts->ready_file);
    }

    scroll_loop_state loop_st = {.locked = true};
    run_scroll_loop(stream, page, ov, opts, &loop_st);
    double scale = rot_screen_stream_scale(stream);

    rot_overlay_close(ov);
    rot_screen_stream_close(stream);
    rot_wl_close(wl);
    if (ready_armed && opts->ready_file != NULL) {
        (void)unlink(opts->ready_file);
        ready_armed = false;
    }
    if (rot_sig_cancel_requested()) {
        rot_page_close(page);
        rc = 130;
        goto cleanup;
    }

    if (session != NULL && rot_session_update(session, "assembling", geom_buf) != ROT_SESSION_OK) {
        fprintf(stderr, "rotulus: warning: failed to update session phase to assembling\n");
    }
    rc = finish_and_write_scroll(opts, cfg, geom_buf, page, scale, init_h, &loop_st);
    rot_page_close(page);

cleanup:
    if (ready_armed && opts->ready_file != NULL) {
        (void)unlink(opts->ready_file);
    }
    rot_session_release(session);
    rot_sig_close();
    return rc;
}

static void run_detached_child(const rot_cli_opts *opts, const rot_config *cfg, int ready_write_fd) {
    setsid();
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
            _exit(rc);
        }
        if (claim == ROT_SESSION_CONFLICT) {
            if (kill(conflict_pid, SIGUSR1) == 0) {
                char tog = 'T';
                ssize_t ignored = write(ready_write_fd, &tog, 1U);
                (void)ignored;
                close(ready_write_fd);
                _exit(0);
            }
            if (errno == ESRCH) {
                continue;
            }
            char fail = 'F';
            ssize_t ignored = write(ready_write_fd, &fail, 1U);
            (void)ignored;
            close(ready_write_fd);
            _exit(1);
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

    rot_session_info existing = {0};
    rot_session_result rd = rot_session_read_at(NULL, &existing);
    if (rd == ROT_SESSION_OK) {
        if (kill(existing.pid, SIGUSR1) == 0) {
            return 0;
        }
        if (errno != ESRCH) {
            return 1;
        }
    } else if (rd != ROT_SESSION_NONE) {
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
    if (state == 'O' || state == 'T') {
        return 0;
    }
    return (state == 'F') ? 1 : 2;
}
