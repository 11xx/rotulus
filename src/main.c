#define _POSIX_C_SOURCE 200809L

#include "config.h"
#include "cursor.h"
#include "overlay.h"
#include "rotulus/rotulus.h"
#include "session.h"
#include "wayland_capture.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_finish_requested = 0;
static volatile sig_atomic_t g_cancel_requested = 0;

static void on_sigusr1(int sig) {
    (void)sig;
    g_finish_requested = 1;
}

static void on_sigterm(int sig) {
    (void)sig;
    g_cancel_requested = 1;
}

static void install_signal_handlers(void) {
    struct sigaction sa_fin = {0};
    sa_fin.sa_handler = on_sigusr1;
    sigemptyset(&sa_fin.sa_mask);
    sigaction(SIGUSR1, &sa_fin, NULL);

    struct sigaction sa_can = {0};
    sa_can.sa_handler = on_sigterm;
    sigemptyset(&sa_can.sa_mask);
    sigaction(SIGTERM, &sa_can, NULL);
    sigaction(SIGINT, &sa_can, NULL);
}

static double mono_seconds(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void sleep_seconds(double secs) {
    if (secs <= 0.0) {
        return;
    }
    struct timespec req = {
        .tv_sec = (time_t)secs,
        .tv_nsec = (long)((secs - floor(secs)) * 1e9),
    };
    nanosleep(&req, NULL);
}

static bool parse_geometry(const char *s, rot_rect *out) {
    if (s == NULL || out == NULL) {
        return false;
    }
    int32_t x = 0;
    int32_t y = 0;
    uint32_t w = 0;
    uint32_t h = 0;
    if (sscanf(s, "%d,%d %ux%u", &x, &y, &w, &h) != 4 || w == 0U || h == 0U) {
        return false;
    }
    *out = (rot_rect){.x = x, .y = y, .width = w, .height = h};
    return true;
}

static bool resolve_geometry_slurp(char *buf, size_t cap, rot_rect *out) {
    if (buf == NULL || cap < 2U || out == NULL) {
        return false;
    }
    int pipe_fds[2] = {-1, -1};
    if (pipe(pipe_fds) != 0) {
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return false;
    }
    if (pid == 0) {
        close(pipe_fds[0]);
        if (dup2(pipe_fds[1], STDOUT_FILENO) < 0) {
            _exit(127);
        }
        close(pipe_fds[1]);
        execlp("slurp", "slurp", "-f", "%x,%y %wx%h", (char *)NULL);
        _exit(127);
    }
    close(pipe_fds[1]);
    size_t total = 0U;
    bool overflow = false;
    bool interrupted = false;
    for (;;) {
        if (g_cancel_requested || g_finish_requested) {
            interrupted = true;
            break;
        }
        if (total + 1U >= cap) {
            overflow = true;
            break;
        }
        ssize_t n = read(pipe_fds[0], buf + total, cap - 1U - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }
    close(pipe_fds[0]);
    if (interrupted || overflow) {
        (void)kill(pid, SIGTERM);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (interrupted || overflow || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        buf[0] = '\0';
        return false;
    }
    buf[total] = '\0';
    while (total > 0U && (buf[total - 1U] == '\n' || buf[total - 1U] == '\r')) {
        buf[total - 1U] = '\0';
        total -= 1U;
    }
    return parse_geometry(buf, out);
}

static void mkdir_p(const char *dir) {
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s", dir);
    for (char *p = tmp + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static void ensure_parent_dir(const char *path) {
    char copy[4096];
    snprintf(copy, sizeof copy, "%s", path);
    char *slash = strrchr(copy, '/');
    if (slash != NULL && slash != copy) {
        *slash = '\0';
        mkdir_p(copy);
    }
}

static bool touch_atomic(const char *path) {
    ensure_parent_dir(path);
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s.%d.tmp", path, (int)getpid());
    FILE *fp = fopen(tmp, "w");
    if (fp == NULL) {
        return false;
    }
    fputs("ready\n", fp);
    fclose(fp);
    return rename(tmp, path) == 0;
}

static void write_json_escaped(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const char *p = s; *p != '\0'; ++p) {
        if (*p == '"' || *p == '\\') {
            fputc('\\', fp);
            fputc(*p, fp);
        } else if (*p == '\n') {
            fputs("\\n", fp);
        } else {
            fputc(*p, fp);
        }
    }
    fputc('"', fp);
}

static void emit_result_json(FILE *fp, const char *out_path, const char *fmt_name, const char *geom_str,
                             const rot_image *img, const rot_gap *gaps, size_t gap_count, const rot_strip *strips,
                             const char *strips_dir, size_t strip_count, const rot_tracker_stats *stats) {
    fputs("{\n  \"schema\": \"rotulus/capture-1\",\n  \"path\": ", fp);
    if (out_path != NULL && strcmp(out_path, "-") != 0) {
        write_json_escaped(fp, out_path);
    } else {
        fputs("null", fp);
    }
    fprintf(fp, ",\n  \"format\": \"%s\",\n  \"geometry\": ", fmt_name);
    write_json_escaped(fp, geom_str);
    fprintf(fp, ",\n  \"height\": %u,\n  \"width\": %u,\n  \"gaps\": [", img->height, img->width);
    for (size_t i = 0; i < gap_count; ++i) {
        fprintf(fp, "%s{\"after_y\": %u, \"reason\": \"%s\", \"rejected_frames\": %u}", i > 0U ? ", " : "",
                gaps[i].after_y, gaps[i].reason, gaps[i].rejected_frames);
    }
    fputs("],\n  \"strips\": [", fp);
    for (size_t i = 0; i < strip_count; ++i) {
        char spath[4096];
        snprintf(spath, sizeof spath, "%s/strip-%04u.png", strips_dir, strips[i].index);
        fprintf(fp, "%s{\"index\": %u, \"path\": ", i > 0U ? ", " : "", strips[i].index);
        write_json_escaped(fp, spath);
        fprintf(fp, ", \"y_start\": %u, \"y_end\": %u, \"height\": %u, \"cut_kind\": \"%s\"}", strips[i].y_start,
                strips[i].y_end, strips[i].y_end - strips[i].y_start, rot_cut_kind_name(strips[i].cut_kind));
    }
    fputs("]", fp);
    if (stats != NULL) {
        fprintf(fp,
                ",\n  \"capture\": {\"attempted_frames\": %u, \"accepted_frames\": %u, "
                "\"duplicate_frames\": %u, \"rejected_frames\": %u, \"document_height\": %u, "
                "\"document_travel\": %u, \"sticky_top\": %u, \"sticky_bottom\": %u}",
                stats->attempted_frames, stats->accepted_frames, stats->duplicate_frames, stats->rejected_frames,
                stats->document_height, stats->document_travel, stats->sticky_top, stats->sticky_bottom);
    }
    fputs("\n}\n", fp);
}

static rot_status write_strips_dir(const rot_image *img, const char *strips_dir, uint32_t max_height,
                                   rot_strip **out_strips, size_t *out_count) {
    mkdir_p(strips_dir);
    rot_strip *items = NULL;
    size_t count = 0;
    rot_status st = rot_cut_strips(img, max_height, 280U, 64U, &items, &count);
    if (st != ROT_OK) {
        return st;
    }
    for (size_t i = 0; i < count; ++i) {
        if (g_cancel_requested) {
            free(items);
            return ROT_ERR_CANCELLED;
        }
        uint32_t h = items[i].y_end - items[i].y_start;
        rot_image slice = {
            .width = img->width,
            .height = h,
            .stride = img->stride,
            .rgba = img->rgba + (size_t)items[i].y_start * img->stride,
        };
        char spath[4096];
        snprintf(spath, sizeof spath, "%s/strip-%04u.png", strips_dir, items[i].index);
        st = rot_png_write(spath, &slice);
        if (st != ROT_OK) {
            free(items);
            return st;
        }
    }
    *out_strips = items;
    *out_count = count;
    return ROT_OK;
}

static void cleanup_partial(const char *out_path, const char *strips_dir, size_t strip_count, const char *res_json) {
    if (out_path != NULL && strcmp(out_path, "-") != 0) {
        unlink(out_path);
    }
    if (strips_dir != NULL) {
        for (size_t i = 1U; i <= strip_count + 4U; ++i) {
            char spath[4096];
            snprintf(spath, sizeof spath, "%s/strip-%04zu.png", strips_dir, i);
            unlink(spath);
        }
    }
    if (res_json != NULL) {
        unlink(res_json);
    }
}

typedef struct cli_opts {
    const char *cmd;
    const char *config_path;
    const char *geometry;
    const char *output;
    const char *format_str;
    const char *strips_dir;
    const char *result_json;
    const char *ready_file;
    uint32_t strip_max_height;
    double duration;
    bool has_duration;
    bool foreground;
    bool no_session;
    bool print_json;
    bool notify_set;
    bool notify;
    bool overlay_set;
    bool overlay;
    const char *overlay_color_str;
    const char *overlay_width_str;
    bool fps_set;
    double fps;
} cli_opts;

static const char *resolve_fmt_name(rot_image_format fmt, const char *out_path) {
    if (out_path != NULL) {
        size_t len = strlen(out_path);
        if (len > 4U && strcmp(out_path + len - 4U, ".png") == 0) {
            return "png";
        }
        if (len > 4U && strcmp(out_path + len - 4U, ".jxl") == 0) {
            return "jxl";
        }
    }
    if (fmt == ROT_FMT_PNG) {
        return "png";
    }
    if (fmt == ROT_FMT_JXL) {
        return "jxl";
    }
    return rot_cjxl_available() ? "jxl" : "png";
}

static void default_output_path(const rot_config *cfg, const char *kind, const char *ext, char *buf, size_t cap) {
    time_t now = time(NULL);
    struct tm tm_now = {0};
    localtime_r(&now, &tm_now);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm_now);
    if (cfg->output_dir[0] != '\0') {
        snprintf(buf, cap, "%s/%s-%s.%s", cfg->output_dir, stamp, kind, ext);
    } else {
        const char *home = getenv("HOME");
        snprintf(buf, cap, "%s/Pictures/Screenshots/%s-%s.%s", home != NULL ? home : ".", stamp, kind, ext);
    }
}

static int commit_and_describe(const cli_opts *opts, const rot_image *img, const char *out_path, rot_image_format fmt,
                               const char *fmt_name, const char *geom_str, const rot_gap *gaps, size_t gap_count,
                               const rot_tracker_stats *stats) {
    if (g_cancel_requested) {
        cleanup_partial(out_path, opts->strips_dir, 0U, opts->result_json);
        return 130;
    }
    if (strcmp(out_path, "-") != 0) {
        ensure_parent_dir(out_path);
    }
    if (rot_image_write(out_path, img, fmt) != ROT_OK) {
        fprintf(stderr, "rotulus: failed to write output image %s\n", out_path);
        return 2;
    }
    if (g_cancel_requested) {
        cleanup_partial(out_path, opts->strips_dir, 0U, opts->result_json);
        return 130;
    }

    rot_strip *strips = NULL;
    size_t strip_count = 0;
    if (opts->strips_dir != NULL) {
        rot_status st = write_strips_dir(img, opts->strips_dir, opts->strip_max_height, &strips, &strip_count);
        if (st == ROT_ERR_CANCELLED || g_cancel_requested) {
            cleanup_partial(out_path, opts->strips_dir, strip_count, opts->result_json);
            free(strips);
            return 130;
        }
        if (st != ROT_OK) {
            fprintf(stderr, "rotulus: failed writing strips (%s)\n", rot_status_name(st));
            free(strips);
            return 2;
        }
    }

    if (opts->result_json != NULL) {
        ensure_parent_dir(opts->result_json);
        char tmp[4096];
        snprintf(tmp, sizeof tmp, "%s.%d.tmp", opts->result_json, (int)getpid());
        FILE *fp = fopen(tmp, "w");
        if (fp == NULL) {
            free(strips);
            return 2;
        }
        emit_result_json(fp, out_path, fmt_name, geom_str, img, gaps, gap_count, strips, opts->strips_dir, strip_count,
                         stats);
        fclose(fp);
        if (g_cancel_requested) {
            unlink(tmp);
            cleanup_partial(out_path, opts->strips_dir, strip_count, opts->result_json);
            free(strips);
            return 130;
        }
        rename(tmp, opts->result_json);
    }

    if (opts->print_json) {
        emit_result_json(stdout, out_path, fmt_name, geom_str, img, gaps, gap_count, strips, opts->strips_dir,
                         strip_count, stats);
    } else if (strcmp(out_path, "-") != 0) {
        puts(out_path);
    }
    free(strips);
    return 0;
}

static int cmd_doctor(const rot_config *cfg) {
    rot_wl_capture *wl = NULL;
    rot_wl_caps caps = {0};
    bool wl_ok = rot_wl_open(&wl) == ROT_OK;
    if (wl_ok) {
        caps = rot_wl_capabilities(wl);
        rot_wl_close(wl);
    }
    char cfg_path[4096];
    rot_default_config_path(cfg_path, sizeof cfg_path);
    printf("config: %s\n", cfg_path);
    printf("wayland: %s (outputs=%u)\n", wl_ok ? "ok" : "unavailable", caps.output_count);
    printf("%-8s ext-image-copy-capture-v1\n", caps.has_ext_image_copy ? "ok" : "optional");
    printf("%-8s zwlr-screencopy-manager-v1\n", caps.has_wlr_screencopy ? "ok" : "optional");
    printf("%-8s zxdg-output-manager-v1\n", caps.has_xdg_output ? "ok" : "optional");
    printf("%-8s cjxl\n", rot_cjxl_available() ? "ok" : (cfg->format == ROT_FMT_JXL ? "missing" : "optional"));
    return (wl_ok && (caps.has_ext_image_copy || caps.has_wlr_screencopy)) ? 0 : 1;
}

static int cmd_shot(const cli_opts *opts, const rot_config *cfg) {
    char geom_buf[128] = "";
    rot_rect rect = {0};
    if (opts->geometry != NULL) {
        snprintf(geom_buf, sizeof geom_buf, "%s", opts->geometry);
        if (!parse_geometry(geom_buf, &rect)) {
            fprintf(stderr, "rotulus: invalid geometry %s\n", geom_buf);
            return 2;
        }
    } else if (!resolve_geometry_slurp(geom_buf, sizeof geom_buf, &rect)) {
        fprintf(stderr, "rotulus: region selection cancelled\n");
        return 130;
    }

    rot_wl_capture *wl = NULL;
    if (rot_wl_open(&wl) != ROT_OK) {
        fprintf(stderr, "rotulus: could not connect to Wayland display\n");
        return 2;
    }
    rot_image img = {0};
    rot_status st = rot_wl_grab(wl, rect, &img);
    rot_wl_close(wl);
    if (st == ROT_ERR_MIXED_SCALE) {
        fprintf(stderr, "rotulus: region spans monitors with different scales (unsupported in v1)\n");
        return 2;
    }
    if (st != ROT_OK) {
        fprintf(stderr, "rotulus: capture failed (%s)\n", rot_status_name(st));
        return 2;
    }

    rot_image_format fmt = cfg->format;
    if (opts->format_str != NULL) {
        if (strcmp(opts->format_str, "png") == 0) {
            fmt = ROT_FMT_PNG;
        } else if (strcmp(opts->format_str, "jxl") == 0) {
            fmt = ROT_FMT_JXL;
        } else {
            fmt = ROT_FMT_AUTO;
        }
    }
    const char *fmt_name = resolve_fmt_name(fmt, opts->output);
    char auto_path[4096];
    const char *out_path = opts->output;
    if (out_path == NULL) {
        default_output_path(cfg, "screenshot", fmt_name, auto_path, sizeof auto_path);
        out_path = auto_path;
    }
    int rc = commit_and_describe(opts, &img, out_path, fmt, fmt_name, geom_buf, NULL, 0U, NULL);
    rot_image_free(&img);
    return rc;
}

static int cmd_scroll_foreground(const cli_opts *opts, const rot_config *cfg, rot_session_handle *preclaimed) {
    char geom_buf[128] = "";
    rot_rect rect = {0};
    if (opts->geometry != NULL) {
        snprintf(geom_buf, sizeof geom_buf, "%s", opts->geometry);
        if (!parse_geometry(geom_buf, &rect)) {
            fprintf(stderr, "rotulus: invalid geometry %s\n", geom_buf);
            rot_session_release(preclaimed);
            return 2;
        }
    }

    install_signal_handlers();

    rot_session_handle local_session = {0};
    rot_session_handle *session = preclaimed;
    if (session == NULL && !opts->no_session) {
        pid_t conflict_pid = 0;
        const char *init_phase = (opts->geometry == NULL) ? "selecting" : "starting";
        rot_session_result claim =
            rot_session_claim_at(NULL, init_phase, opts->geometry, &local_session, &conflict_pid);
        if (claim == ROT_SESSION_CONFLICT) {
            fprintf(stderr, "rotulus: scroll capture already active (pid %ld)\n", (long)conflict_pid);
            return 3;
        }
        if (claim != ROT_SESSION_OK) {
            fprintf(stderr, "rotulus: failed to claim global scroll session\n");
            return 2;
        }
        session = &local_session;
    }

    int rc = 2;
    bool ready_armed = false;

    if (opts->geometry == NULL) {
        if (g_cancel_requested || g_finish_requested || !resolve_geometry_slurp(geom_buf, sizeof geom_buf, &rect)) {
            fprintf(stderr, "rotulus: region selection cancelled\n");
            rc = 130;
            goto cleanup;
        }
    }
    if (g_cancel_requested) {
        rc = 130;
        goto cleanup;
    }

    if (opts->ready_file != NULL) {
        unlink(opts->ready_file);
        ready_armed = true;
    }

    rot_wl_capture *wl = NULL;
    if (rot_wl_open(&wl) != ROT_OK) {
        fprintf(stderr, "rotulus: could not connect to Wayland display\n");
        rc = 2;
        goto cleanup;
    }
    char out_name[64] = "";
    rot_rect local_rect = {0};
    rot_status st = rot_wl_resolve_output(wl, rect, out_name, sizeof out_name, &local_rect);
    if (st == ROT_ERR_MIXED_SCALE) {
        rot_wl_close(wl);
        fprintf(stderr, "rotulus: region spans monitors with different scales (unsupported in v1)\n");
        rc = 2;
        goto cleanup;
    }

    rot_tracker_config tcfg = rot_tracker_config_default();
    tcfg.min_confidence = cfg->confidence;
    tcfg.min_shift = cfg->min_shift;
    rot_tracker *tr = NULL;
    if (rot_tracker_open(&tcfg, &tr) != ROT_OK) {
        rot_wl_close(wl);
        rc = 2;
        goto cleanup;
    }

    bool use_overlay = opts->overlay_set ? opts->overlay : cfg->overlay_enabled;
    double fps = opts->fps_set ? opts->fps : cfg->fps;
    double interval = (fps > 0.0) ? (1.0 / fps) : 0.066;

    rot_cursor_watcher cursor_watcher = {0};
    rot_cursor_watcher_init(&cursor_watcher);

    if (g_cancel_requested) {
        rot_tracker_close(tr);
        rot_wl_close(wl);
        rc = 130;
        goto cleanup;
    }

    rot_cursor_pos init_samples[2] = {0};
    init_samples[0] = rot_cursor_watcher_sample(&cursor_watcher);
    rot_image first = {0};
    st = rot_wl_grab(wl, rect, &first);
    if (st != ROT_OK) {
        rot_tracker_close(tr);
        rot_wl_close(wl);
        fprintf(stderr, "rotulus: initial capture failed (%s)\n", rot_status_name(st));
        rc = 2;
        goto cleanup;
    }
    init_samples[1] = rot_cursor_watcher_sample(&cursor_watcher);
    uint32_t init_dmg_y0 = 0U;
    uint32_t init_dmg_y1 = 0U;
    (void)rot_cursor_damaged_band(rect, first.height, init_samples, 2U, &init_dmg_y0, &init_dmg_y1);
    rot_tracker_push_masked(tr, &first, init_dmg_y0, init_dmg_y1);
    rot_image_free(&first);

    rot_overlay *ov = NULL;
    if (use_overlay) {
        rot_status ov_st =
            rot_overlay_open(out_name, local_rect, cfg->overlay_width, cfg->overlay_color_rgba, 0xEB6F92FFU, &ov);
        if (ov_st != ROT_OK) {
            fprintf(stderr, "rotulus: warning: overlay disabled (%s)\n", rot_status_name(ov_st));
        }
    }
    if (session != NULL && rot_session_update(session, "capturing", geom_buf) != ROT_SESSION_OK) {
        fprintf(stderr, "rotulus: warning: failed to update session phase to capturing\n");
    }
    if (opts->ready_file != NULL) {
        touch_atomic(opts->ready_file);
    }

    double deadline = opts->has_duration ? (mono_seconds() + opts->duration) : 0.0;
    while (!g_finish_requested && !g_cancel_requested) {
        if (opts->has_duration && mono_seconds() >= deadline) {
            break;
        }
        double t0 = mono_seconds();
        rot_cursor_pos samples[2] = {0};
        samples[0] = rot_cursor_watcher_sample(&cursor_watcher);
        rot_image frame = {0};
        if (rot_wl_grab(wl, rect, &frame) == ROT_OK) {
            samples[1] = rot_cursor_watcher_sample(&cursor_watcher);
            uint32_t dmg_y0 = 0U;
            uint32_t dmg_y1 = 0U;
            (void)rot_cursor_damaged_band(rect, frame.height, samples, 2U, &dmg_y0, &dmg_y1);
            rot_tracker_push_masked(tr, &frame, dmg_y0, dmg_y1);
            rot_image_free(&frame);
            if (ov != NULL) {
                rot_overlay_set_locked(ov, rot_tracker_is_locked(tr));
                rot_overlay_poll(ov);
            }
        }
        double rem = interval - (mono_seconds() - t0);
        if (rem > 0.0 && !g_finish_requested && !g_cancel_requested) {
            sleep_seconds(rem);
        }
    }

    rot_overlay_close(ov);
    rot_wl_close(wl);
    if (ready_armed && opts->ready_file != NULL) {
        unlink(opts->ready_file);
        ready_armed = false;
    }
    if (g_cancel_requested) {
        rot_tracker_close(tr);
        rc = 130;
        goto cleanup;
    }

    if (session != NULL && rot_session_update(session, "assembling", geom_buf) != ROT_SESSION_OK) {
        fprintf(stderr, "rotulus: warning: failed to update session phase to assembling\n");
    }

    rot_image assembled = {0};
    rot_gap *gaps = NULL;
    size_t gap_count = 0;
    rot_tracker_stats stats = {0};
    st = rot_tracker_assemble(tr, &assembled, &gaps, &gap_count, &stats);
    rot_tracker_close(tr);
    if (st != ROT_OK) {
        fprintf(stderr, "rotulus: assembly failed (%s)\n", rot_status_name(st));
        rc = 2;
        goto cleanup;
    }

    rot_image_format fmt = cfg->format;
    if (opts->format_str != NULL) {
        if (strcmp(opts->format_str, "png") == 0) {
            fmt = ROT_FMT_PNG;
        } else if (strcmp(opts->format_str, "jxl") == 0) {
            fmt = ROT_FMT_JXL;
        } else {
            fmt = ROT_FMT_AUTO;
        }
    }
    const char *fmt_name = resolve_fmt_name(fmt, opts->output);
    char auto_path[4096];
    const char *out_path = opts->output;
    if (out_path == NULL) {
        default_output_path(cfg, "scrollshot", fmt_name, auto_path, sizeof auto_path);
        out_path = auto_path;
    }
    rc = commit_and_describe(opts, &assembled, out_path, fmt, fmt_name, geom_buf, gaps, gap_count, &stats);
    free(gaps);
    rot_image_free(&assembled);

cleanup:
    if (ready_armed && opts->ready_file != NULL) {
        unlink(opts->ready_file);
    }
    rot_session_release(session);
    return rc;
}

static int cmd_signal_session(int sig) {
    rot_session_result res = rot_session_signal_at(NULL, sig, NULL);
    if (res == ROT_SESSION_NONE) {
        puts("no active scroll capture");
        return 1;
    }
    if (res != ROT_SESSION_OK) {
        return 1;
    }
    return 0;
}

static int cmd_status(void) {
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

static void print_usage(void) {
    puts("usage: rotulus <shot|scroll|finish|cancel|status|doctor> [options]\n"
         "  --geometry \"X,Y WxH\"   logical Wayland region\n"
         "  -o, --output PATH      output image path or '-' for PNG stdout\n"
         "  --format auto|png|jxl  output image format\n"
         "  --strips-dir DIR       write blank-row-cut PNG strips into DIR\n"
         "  --strip-max-height PX  maximum strip height (>= 64, default 2400)\n"
         "  --result-json FILE     write rotulus/capture-1 JSON atomically\n"
         "  --ready-file FILE      create FILE when initial frame is captured\n"
         "  --foreground           run scroll synchronously (SIGUSR1 finish, SIGTERM cancel)\n"
         "  --duration SEC         capture scroll for fixed duration\n"
         "  --no-session           skip global session tracking (--foreground or --duration)\n"
         "  --overlay / --no-overlay  enable or disable the capture border overlay\n"
         "  --overlay-color HEX    border color (#RRGGBB or #RRGGBBAA)\n"
         "  --overlay-width PX     border width in pixels (1..64)\n"
         "  --json                 print rotulus/capture-1 JSON to stdout");
}

int main(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        print_usage();
        return argc < 2 ? 2 : 0;
    }
    cli_opts opts = {
        .cmd = argv[1],
        .strip_max_height = 2400U,
    };

    for (int i = 2; i < argc; ++i) {
        const char *a = argv[i];
        if ((strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0)) {
            print_usage();
            return 0;
        } else if (strcmp(a, "--config") == 0 && i + 1 < argc) {
            opts.config_path = argv[++i];
        } else if (strcmp(a, "--geometry") == 0 && i + 1 < argc) {
            opts.geometry = argv[++i];
        } else if ((strcmp(a, "-o") == 0 || strcmp(a, "--output") == 0) && i + 1 < argc) {
            opts.output = argv[++i];
        } else if (strcmp(a, "--format") == 0 && i + 1 < argc) {
            opts.format_str = argv[++i];
        } else if (strcmp(a, "--strips-dir") == 0 && i + 1 < argc) {
            opts.strips_dir = argv[++i];
        } else if (strcmp(a, "--strip-max-height") == 0 && i + 1 < argc) {
            long v = strtol(argv[++i], NULL, 10);
            if (v < 64) {
                fprintf(stderr, "rotulus: --strip-max-height must be at least 64 pixels\n");
                return 2;
            }
            opts.strip_max_height = (uint32_t)v;
        } else if (strcmp(a, "--result-json") == 0 && i + 1 < argc) {
            opts.result_json = argv[++i];
        } else if (strcmp(a, "--ready-file") == 0 && i + 1 < argc) {
            opts.ready_file = argv[++i];
        } else if (strcmp(a, "--duration") == 0 && i + 1 < argc) {
            opts.duration = strtod(argv[++i], NULL);
            opts.has_duration = true;
        } else if (strcmp(a, "--fps") == 0 && i + 1 < argc) {
            opts.fps = strtod(argv[++i], NULL);
            opts.fps_set = true;
        } else if (strcmp(a, "--foreground") == 0) {
            opts.foreground = true;
        } else if (strcmp(a, "--no-session") == 0) {
            opts.no_session = true;
        } else if (strcmp(a, "--json") == 0) {
            opts.print_json = true;
        } else if (strcmp(a, "--notify") == 0) {
            opts.notify_set = true;
            opts.notify = true;
        } else if (strcmp(a, "--no-notify") == 0) {
            opts.notify_set = true;
            opts.notify = false;
        } else if (strcmp(a, "--overlay") == 0) {
            opts.overlay_set = true;
            opts.overlay = true;
        } else if (strcmp(a, "--no-overlay") == 0) {
            opts.overlay_set = true;
            opts.overlay = false;
        } else if (strcmp(a, "--overlay-color") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "rotulus: --overlay-color requires a hex color\n");
                return 2;
            }
            opts.overlay_color_str = argv[++i];
        } else if (strcmp(a, "--overlay-width") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "rotulus: --overlay-width requires an integer width\n");
                return 2;
            }
            opts.overlay_width_str = argv[++i];
        } else if ((strcmp(a, "--copy") == 0 || strcmp(a, "--storage") == 0 || strcmp(a, "--memory-limit-mib") == 0 ||
                    strcmp(a, "--polarity") == 0 || strcmp(a, "--confidence") == 0 || strcmp(a, "--min-shift") == 0) &&
                   i + 1 < argc) {
            ++i;
        }
    }

    if (opts.foreground && opts.has_duration) {
        fprintf(stderr, "rotulus: --foreground and --duration cannot be used together\n");
        return 2;
    }
    if (opts.output != NULL && strcmp(opts.output, "-") == 0 && opts.print_json) {
        fprintf(stderr, "rotulus: --json cannot share standard output with the image\n");
        return 2;
    }

    rot_config cfg = {0};
    char err_buf[256] = "";
    if (rot_config_load(opts.config_path, &cfg, err_buf, sizeof err_buf) != ROT_OK) {
        fprintf(stderr, "rotulus: %s\n", err_buf[0] != '\0' ? err_buf : "config error");
        return 2;
    }
    if (opts.overlay_color_str != NULL && !rot_parse_hex_rgba(opts.overlay_color_str, &cfg.overlay_color_rgba)) {
        fprintf(stderr, "rotulus: invalid --overlay-color: %s\n", opts.overlay_color_str);
        return 2;
    }
    if (opts.overlay_width_str != NULL && !rot_parse_overlay_width(opts.overlay_width_str, &cfg.overlay_width)) {
        fprintf(stderr, "rotulus: invalid --overlay-width: %s (expected 1..64)\n", opts.overlay_width_str);
        return 2;
    }

    if (strcmp(opts.cmd, "doctor") == 0) {
        return cmd_doctor(&cfg);
    }
    if (strcmp(opts.cmd, "shot") == 0) {
        return cmd_shot(&opts, &cfg);
    }
    if (strcmp(opts.cmd, "finish") == 0) {
        return cmd_signal_session(SIGUSR1);
    }
    if (strcmp(opts.cmd, "cancel") == 0) {
        return cmd_signal_session(SIGTERM);
    }
    if (strcmp(opts.cmd, "status") == 0) {
        return cmd_status();
    }
    if (strcmp(opts.cmd, "scroll") == 0) {
        if (opts.foreground || opts.has_duration) {
            return cmd_scroll_foreground(&opts, &cfg, NULL);
        }
        if (opts.ready_file != NULL) {
            fprintf(stderr, "rotulus: --ready-file requires --foreground or --duration\n");
            return 2;
        }
        if (opts.no_session) {
            fprintf(stderr, "rotulus: --no-session requires --foreground or --duration\n");
            return 2;
        }
        if (opts.geometry != NULL) {
            rot_rect check_rect = {0};
            if (!parse_geometry(opts.geometry, &check_rect)) {
                fprintf(stderr, "rotulus: invalid geometry %s\n", opts.geometry);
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
            setsid();
            install_signal_handlers();
            const char *init_phase = (opts.geometry == NULL) ? "selecting" : "starting";
            for (int attempt = 0; attempt < 3; ++attempt) {
                rot_session_handle session = {0};
                pid_t conflict_pid = 0;
                rot_session_result claim =
                    rot_session_claim_at(NULL, init_phase, opts.geometry, &session, &conflict_pid);
                if (claim == ROT_SESSION_OK) {
                    char ok_byte = 'O';
                    (void)write(ready_fds[1], &ok_byte, 1U);
                    close(ready_fds[1]);
                    int rc = cmd_scroll_foreground(&opts, &cfg, &session);
                    _exit(rc);
                }
                if (claim == ROT_SESSION_CONFLICT) {
                    if (kill(conflict_pid, SIGUSR1) == 0) {
                        char toggle_byte = 'T';
                        (void)write(ready_fds[1], &toggle_byte, 1U);
                        close(ready_fds[1]);
                        _exit(0);
                    }
                    if (errno == ESRCH) {
                        continue;
                    }
                    char fail_byte = 'F';
                    (void)write(ready_fds[1], &fail_byte, 1U);
                    close(ready_fds[1]);
                    _exit(1);
                }
                break;
            }
            char err_byte = 'E';
            (void)write(ready_fds[1], &err_byte, 1U);
            close(ready_fds[1]);
            _exit(2);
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
        if (state == 'F') {
            return 1;
        }
        return 2;
    }
    fprintf(stderr, "rotulus: unknown subcommand %s\n", opts.cmd);
    return 2;
}
