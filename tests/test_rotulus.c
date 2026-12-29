#define _GNU_SOURCE

#include "cli_opts.h"
#include "cli_output.h"
#include "cli_signals.h"
#include "config.h"
#include "engine/mark.h"
#include "engine/writer.h"
#include "overlay_geom.h"
#include "rotulus/rotulus.h"
#include "session.h"

#include <assert.h>
#include <dirent.h>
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

typedef struct mem_source {
    uint32_t width;
    uint32_t height;
    const uint8_t *rgba;
    const char *watch_file;
    uint32_t reads_before_watch;
    uint32_t reads_after_watch;
    int cancel_after_watch_reads;
    bool fail_after_watch;
} mem_source;

static bool file_exists(const char *path);

static const char *rotulus_bin_path(void) {
    const char *env = getenv("ROTULUS_BIN");
    return (env != NULL && env[0] != '\0') ? env : "./build/rotulus";
}

static rot_status mem_source_read(void *ctx, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    mem_source *m = ctx;
    if (y > m->height || rows > m->height - y) {
        return ROT_ERR_INVALID_ARG;
    }
    if (m->watch_file != NULL) {
        if (file_exists(m->watch_file)) {
            m->reads_after_watch += 1U;
            if (m->fail_after_watch) {
                return ROT_ERR_IO;
            }
            if (m->cancel_after_watch_reads > 0 && (int)m->reads_after_watch == m->cancel_after_watch_reads) {
                raise(SIGTERM);
            }
        } else {
            m->reads_before_watch += 1U;
        }
    }
    size_t row_bytes = (size_t)m->width * 4U;
    for (uint32_t r = 0U; r < rows; ++r) {
        memcpy(rgba + (size_t)r * stride, m->rgba + (size_t)(y + r) * row_bytes, row_bytes);
    }
    return ROT_OK;
}

static void fill_pattern_rows(uint8_t *rgba, uint32_t w, uint32_t y0, uint32_t h, uint32_t seed) {
    uint32_t st = seed;
    for (uint32_t y = 0U; y < h; ++y) {
        uint8_t *row = rgba + (size_t)(y0 + y) * (size_t)w * 4U;
        bool gutter = (y % 48U) >= 36U;
        for (uint32_t x = 0U; x < w; ++x) {
            uint8_t v = 246U;
            if (!gutter && x >= 16U && x + 16U < w) {
                st = st * 1664525U + 1013904223U;
                v = ((st >> 24U) & 7U) == 0U ? 24U : 246U;
            }
            row[(size_t)x * 4U + 0U] = v;
            row[(size_t)x * 4U + 1U] = v;
            row[(size_t)x * 4U + 2U] = v;
            row[(size_t)x * 4U + 3U] = 255U;
        }
    }
}

static void sleep_ms(long ms) {
    struct timespec req = {
        .tv_sec = ms / 1000L,
        .tv_nsec = (ms % 1000L) * 1000000L,
    };
    nanosleep(&req, NULL);
}

static void write_text_file(const char *path, const char *content) {
    FILE *fp = fopen(path, "w");
    assert(fp != NULL);
    assert(fputs(content, fp) >= 0);
    assert(fclose(fp) == 0);
}

static void read_text_file(const char *path, char *buf, size_t cap) {
    FILE *fp = fopen(path, "r");
    assert(fp != NULL);
    size_t n = fread(buf, 1U, cap - 1U, fp);
    fclose(fp);
    buf[n] = '\0';
}

static bool file_exists(const char *path) {
    struct stat st = {0};
    return stat(path, &st) == 0;
}

static void read_fd_into_buf(int fd, char *buf, size_t cap) {
    if (cap == 0U) {
        return;
    }
    size_t total = 0U;
    while (total + 1U < cap) {
        ssize_t n = read(fd, buf + total, cap - 1U - total);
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
    buf[total] = '\0';
}

static int run_rotulus_cli_env(const char *xdg_dir, const char *cache_dir, const char *path_override,
                               const char *const argv[], char *out_buf, size_t out_cap, char *err_buf, size_t err_cap) {
    char out_tmpl[] = "/tmp/rotulus-cli-out-XXXXXX";
    char err_tmpl[] = "/tmp/rotulus-cli-err-XXXXXX";
    int out_fd = mkstemp(out_tmpl);
    int err_fd = mkstemp(err_tmpl);
    assert(out_fd >= 0 && err_fd >= 0);

    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        char arg_storage[24][256];
        char *exec_argv[24] = {0};
        size_t argc = 0U;
        while (argv[argc] != NULL) {
            assert(argc + 1U < sizeof exec_argv / sizeof *exec_argv);
            int n = snprintf(arg_storage[argc], sizeof arg_storage[argc], "%s", argv[argc]);
            assert(n >= 0 && (size_t)n < sizeof arg_storage[argc]);
            exec_argv[argc] = arg_storage[argc];
            argc += 1U;
        }
        exec_argv[argc] = NULL;

        if (xdg_dir != NULL) {
            assert(setenv("XDG_RUNTIME_DIR", xdg_dir, 1) == 0);
            assert(setenv("XDG_CACHE_HOME", xdg_dir, 1) == 0);
            assert(setenv("XDG_CONFIG_HOME", xdg_dir, 1) == 0);
        }
        if (cache_dir != NULL) {
            assert(setenv("XDG_CACHE_HOME", cache_dir, 1) == 0);
        }
        unsetenv("WAYLAND_DISPLAY");
        unsetenv("HYPRLAND_INSTANCE_SIGNATURE");
        unsetenv("ROTULUS_CONFIG");
        if (path_override != NULL) {
            assert(setenv("PATH", path_override, 1) == 0);
        }
        assert(dup2(out_fd, STDOUT_FILENO) >= 0);
        assert(dup2(err_fd, STDERR_FILENO) >= 0);
        close(out_fd);
        close(err_fd);
        alarm(60);
        execv(rotulus_bin_path(), exec_argv);
        _exit(127);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }

    lseek(out_fd, 0, SEEK_SET);
    lseek(err_fd, 0, SEEK_SET);
    read_fd_into_buf(out_fd, out_buf, out_cap);
    read_fd_into_buf(err_fd, err_buf, err_cap);
    close(out_fd);
    close(err_fd);
    unlink(out_tmpl);
    unlink(err_tmpl);
    assert(WIFEXITED(status));
    return WEXITSTATUS(status);
}

static int run_rotulus_cli(const char *xdg_dir, const char *path_override, const char *const argv[], char *out_buf,
                           size_t out_cap, char *err_buf, size_t err_cap) {
    return run_rotulus_cli_env(xdg_dir, NULL, path_override, argv, out_buf, out_cap, err_buf, err_cap);
}

static void test_config_defaults_and_keys(void) {
    rot_config def = rot_config_default();
    assert(fabs(def.fps - 0.0) < 1e-6);
    assert(def.marks);
    assert(!def.select_slurp);
    assert(def.overlay_enabled);
    assert(def.overlay_color_rgba == 0xF6C177FFU);
    assert(def.overlay_width == 4U);
    assert(def.format == ROT_FMT_AUTO);

    char tmp_dir[] = "/tmp/rotulus-cfg-XXXXXX";
    assert(mkdtemp(tmp_dir) != NULL);
    char cfg_tmp[512];
    char missing_cfg[512];
    snprintf(cfg_tmp, sizeof cfg_tmp, "%s/config.toml", tmp_dir);
    snprintf(missing_cfg, sizeof missing_cfg, "%s/does-not-exist.toml", tmp_dir);

    write_text_file(cfg_tmp, "[capture]\nfps = 48\nmask_cursor = false\nconfidence = 0.5\nmin_shift = 8\n"
                             "[overlay]\nenabled = true\ncolor = \"#31748F80\" # accent\nwidth = 6\n"
                             "[output]\ndirectory = \"/tmp/a\\\"#b\" # keep hash inside quotes\n"
                             "marks = false\nformat = \"png\"\ncopy = \"none\"\nnotify = false\n");
    rot_config cfg = {0};
    char err_buf[128] = "";
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_OK);
    assert(fabs(cfg.fps - 48.0) < 1e-6);
    assert(!cfg.marks);
    assert(cfg.format == ROT_FMT_PNG);
    assert(strcmp(cfg.output_dir, "/tmp/a\"#b") == 0);
    assert(cfg.copy == ROT_COPY_NONE && !cfg.notify);
    assert(cfg.overlay_enabled && cfg.overlay_color_rgba == 0x31748F80U && cfg.overlay_width == 6U);

    assert(rot_config_load(missing_cfg, &cfg, err_buf, sizeof err_buf) == ROT_ERR_IO);
    assert(rot_config_load(tmp_dir, &cfg, err_buf, sizeof err_buf) == ROT_ERR_IO);

    write_text_file(cfg_tmp, "[select]\ntool = \"slurp\"\n");
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_OK && cfg.select_slurp);
    write_text_file(cfg_tmp, "[select]\ntool = \"own\"\n");
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_OK && !cfg.select_slurp);
    write_text_file(cfg_tmp, "[select]\ntool = \"other\"\n");
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_ERR_INVALID_ARG);

    assert(def.motion);
    write_text_file(cfg_tmp, "[interface]\nmotion = false\n");
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_OK && !cfg.motion);
    write_text_file(cfg_tmp, "[interface]\nmotion = \"slow\"\n");
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_ERR_INVALID_ARG);

    assert(!strcmp(def.shelf_size, "medium"));
    write_text_file(cfg_tmp, "[shelf]\nsize = \"large\"\n");
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_OK && !strcmp(cfg.shelf_size, "large"));
    write_text_file(cfg_tmp, "[shelf]\nsize = \"huge\"\n");
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_ERR_INVALID_ARG);
    char small[] = "small", bad[] = "tiny";
    assert(rot_config_apply(&cfg, "shelf.size", small) && !strcmp(cfg.shelf_size, "small"));
    assert(!rot_config_apply(&cfg, "shelf.size", bad) && !rot_config_apply(&cfg, "size", small));

    write_text_file(cfg_tmp, "[capture]\nfps = -5\n");
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_ERR_INVALID_ARG);
    write_text_file(cfg_tmp, "[output]\nmarks = maybe\n");
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_ERR_INVALID_ARG);

    /* Oversized output.directory (>511) and >1023-byte lines must be rejected, not silently truncated. */
    char long_dir[600];
    memset(long_dir, 'x', sizeof long_dir - 1U);
    long_dir[sizeof long_dir - 1U] = '\0';
    char long_cfg[1400];
    snprintf(long_cfg, sizeof long_cfg, "[output]\ndirectory = \"/%s\"\n", long_dir);
    write_text_file(cfg_tmp, long_cfg);
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_ERR_INVALID_ARG);

    char huge_line[1200];
    memset(huge_line, 'a', sizeof huge_line - 2U);
    huge_line[0] = '#';
    huge_line[sizeof huge_line - 2U] = '\n';
    huge_line[sizeof huge_line - 1U] = '\0';
    write_text_file(cfg_tmp, huge_line);
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_ERR_INVALID_ARG);

    /* Explicit --config missing returns CLI exit 2. */
    char out_buf[512];
    char cli_err[512];
    const char *bad_cfg_argv[] = {"rotulus", "status", "--config", missing_cfg, NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, bad_cfg_argv, out_buf, sizeof out_buf, cli_err, sizeof cli_err) == 2);

    unlink(cfg_tmp);
    rmdir(tmp_dir);
}

static void test_overlay_parsing_and_geometry(void) {
    assert(rot_overlay_strip_rgba(0xF6C17780U) == 0x8077C1F6U);

    uint32_t rgba = 0U;
    assert(rot_parse_hex_rgba("#F6C177", &rgba) && rgba == 0xF6C177FFU);
    assert(rot_parse_hex_rgba("31748F", &rgba) && rgba == 0x31748FFFU);
    assert(rot_parse_hex_rgba("#EB6F9280", &rgba) && rgba == 0xEB6F9280U);
    rgba = 0x12345678U;
    assert(!rot_parse_hex_rgba(NULL, &rgba) && rgba == 0x12345678U);
    assert(!rot_parse_hex_rgba("#12345", &rgba));
    assert(!rot_parse_hex_rgba("#GGGGGG", &rgba));

    uint32_t width = 0U;
    assert(rot_parse_overlay_width("1", &width) && width == 1U);
    assert(rot_parse_overlay_width("64", &width) && width == 64U);
    assert(!rot_parse_overlay_width("0", &width));
    assert(!rot_parse_overlay_width("65", &width));
    assert(!rot_parse_overlay_width("4px", &width));

    rot_rect geom = {0};
    assert(rot_cli_parse_geometry("-10,20 300x400", &geom));
    assert(geom.x == -10 && geom.y == 20 && geom.width == 300U && geom.height == 400U);
    assert(!rot_cli_parse_geometry("0,0 -100x200", &geom));
    assert(!rot_cli_parse_geometry("0,0 100x-200", &geom));
    assert(!rot_cli_parse_geometry("0,0 0x100", &geom));
    assert(!rot_cli_parse_geometry("0,0 4294967296x100", &geom));
    assert(!rot_cli_parse_geometry("0,0 100x200 extra", &geom));
    assert(!rot_cli_parse_geometry("999999999999,0 100x200", &geom));

    rot_overlay_rect rects[ROT_OVERLAY_STRIP_COUNT];
    rot_rect interior = {.x = 100, .y = 200, .width = 300, .height = 400};
    assert(rot_overlay_compute_rects(interior, 4U, rects));
    assert(rects[0].x == 95 && rects[0].y == 195 && rects[0].width == 310 && rects[0].height == 4);
    assert(rects[1].x == 95 && rects[1].y == 601 && rects[1].width == 310 && rects[1].height == 4);
    assert(rects[2].x == 95 && rects[2].y == 199 && rects[2].width == 4 && rects[2].height == 402);
    assert(rects[3].x == 401 && rects[3].y == 199 && rects[3].width == 4 && rects[3].height == 402);

    rot_rect origin = {.x = 0, .y = 0, .width = 100, .height = 80};
    assert(rot_overlay_compute_rects(origin, 4U, rects));
    assert(rects[0].x == -5 && rects[0].y == -5 && rects[0].width == 110 && rects[0].height == 4);
    assert(!rot_overlay_compute_rects(origin, 0U, rects));
    assert(!rot_overlay_compute_rects((rot_rect){.x = INT32_MIN, .y = 0, .width = 10U, .height = 10U}, 4U, rects));
}

static void test_capture_args(void) {
    char name[] = "rotulus", save[] = "--save", screen[] = "--screen", legacy[] = "snip", shot[] = "shot";
    char copy[] = "--copy", mode[] = "auto", typo[] = "shor", format[] = "--format", png[] = "png";
    char *bare[] = {name, NULL};
    char *options[] = {name, screen, save, copy, mode, NULL};
    char *alias[] = {name, legacy, NULL};
    char *plain[] = {name, shot, NULL};
    char *file[] = {name, shot, format, png, NULL};
    char *unknown[] = {name, typo, NULL};
    rot_cli_opts opts = {0};
    assert(rot_cli_parse_args(1, bare, &opts) == 0 && opts.recent_capture && opts.finish_if_active && !opts.help);
    assert(rot_cli_parse_args(5, options, &opts) == 0 && opts.recent_capture && opts.save && opts.screen);
    assert(!opts.finish_if_active && !strcmp(opts.copy, "auto"));
    assert(rot_cli_parse_args(2, alias, &opts) == 0 && opts.recent_capture && !opts.finish_if_active);
    assert(rot_cli_parse_args(2, plain, &opts) == 0 && opts.recent_capture && !opts.finish_if_active);
    assert(rot_cli_parse_args(4, file, &opts) == 0 && !opts.recent_capture && !opts.finish_if_active);
    assert(rot_cli_parse_args(2, unknown, &opts) == 2);
}

static void test_format_selection_and_cli_args(void) {
    rot_row_source small_alpha = {.width = 400U, .height = 400U, .has_unseen = true};
    rot_row_source wide_alpha = {.width = 1200U, .height = 1000U, .has_unseen = true};
    rot_row_source med_opaque = {.width = 2000U, .height = 10000U, .has_unseen = false};
    rot_row_source huge_opaque = {.width = 2560U, .height = 30000U, .has_unseen = false};

    assert(rot_picture_format(NULL, ROT_FMT_AUTO, &small_alpha) == ROT_FMT_JXL);
    assert(rot_picture_format(NULL, ROT_FMT_AUTO, &wide_alpha) == ROT_FMT_JXL);
    assert(rot_picture_format(NULL, ROT_FMT_AUTO, &med_opaque) == ROT_FMT_JXL);
    assert(rot_picture_format(NULL, ROT_FMT_AUTO, &huge_opaque) == ROT_FMT_JXL);

    rot_image_format fmt = ROT_FMT_AUTO;
    assert(rot_cli_choose_format(ROT_FMT_AUTO, "out.png", &small_alpha, &fmt) == ROT_OK && fmt == ROT_FMT_PNG);
    assert(rot_cli_choose_format(ROT_FMT_AUTO, "out.jxl", &huge_opaque, &fmt) == ROT_OK && fmt == ROT_FMT_JXL);
    assert(rot_cli_choose_format(ROT_FMT_AUTO, "-", &small_alpha, &fmt) == ROT_OK && fmt == ROT_FMT_PNG);
    assert(rot_cli_choose_format(ROT_FMT_JXL, "-", &small_alpha, &fmt) == ROT_ERR_UNSUPPORTED);
    assert(rot_cli_choose_format(ROT_FMT_AUTO, NULL, &wide_alpha, &fmt) == ROT_OK && fmt == ROT_FMT_JXL);

    char a0[] = "rotulus";
    char a1[] = "scroll";
    char a2[] = "--foreground";
    char a3[] = "--no-marks";
    char a4[] = "--fps";
    char a5[] = "30";
    char a6[] = "--mask-cursor";
    char a7[] = "--copy";
    char a8[] = "none";
    char *argv_ok[] = {a0, a1, a2, a3, a4, a5, a6, a7, a8, NULL};
    rot_cli_opts opts = {0};
    assert(rot_cli_parse_args(9, argv_ok, &opts) == 0);
    assert(opts.foreground && opts.marks_set && !opts.marks && opts.fps_set && fabs(opts.fps - 30.0) < 1e-6);

    char b3[] = "-1";
    char *argv_bad[] = {a0, a1, a4, b3, NULL};
    assert(rot_cli_parse_args(4, argv_bad, &opts) == 2);

    /* Per-subcommand flag validation and -- positional delimiter. */
    char c_shot[] = "shot";
    char c_dur[] = "--duration";
    char c_5[] = "5";
    char *argv_shot_dur[] = {a0, c_shot, c_dur, c_5, NULL};
    assert(rot_cli_parse_args(4, argv_shot_dur, &opts) == 2);

    char c_status[] = "status";
    char *argv_status_fps[] = {a0, c_status, a4, a5, NULL};
    assert(rot_cli_parse_args(4, argv_status_fps, &opts) == 2);

    char c_unmark[] = "unmark";
    char c_json[] = "--json";
    char c_in[] = "-weird.png";
    char c_dash[] = "--";
    char c_o[] = "-o";
    char c_out[] = "out.png";
    char *argv_unmark_json[] = {a0, c_unmark, c_out, c_o, c_out, c_json, NULL};
    assert(rot_cli_parse_args(6, argv_unmark_json, &opts) == 2);

    char *argv_unmark_dash[] = {a0, c_unmark, c_o, c_out, c_dash, c_in, NULL};
    assert(rot_cli_parse_args(6, argv_unmark_dash, &opts) == 0);
    assert(strcmp(opts.positional, "-weird.png") == 0 && strcmp(opts.output, "out.png") == 0);

    /* Missing slurp binary exits 2, not 130. */
    char empty_dir[] = "/tmp/rotulus-noslurp-XXXXXX";
    assert(mkdtemp(empty_dir) != NULL);
    char out_buf[256];
    char err_buf[256];
    const char *shot_argv[] = {"rotulus", "shot", NULL};
    assert(run_rotulus_cli(empty_dir, empty_dir, shot_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 2);
    assert(strstr(err_buf, "slurp not found") != NULL);
    rmdir(empty_dir);
}

static void test_exclusive_default_filename_race(void) {
    char dir_tmpl[] = "/tmp/rotulus-uniq-XXXXXX";
    assert(mkdtemp(dir_tmpl) != NULL);

    int go_pipe[2] = {-1, -1};
    int res_a[2] = {-1, -1};
    int res_b[2] = {-1, -1};
    assert(pipe(go_pipe) == 0 && pipe(res_a) == 0 && pipe(res_b) == 0);

    pid_t pids[2] = {-1, -1};
    int res_fds[2] = {res_a[1], res_b[1]};
    for (int i = 0; i < 2; ++i) {
        pids[i] = fork();
        assert(pids[i] >= 0);
        if (pids[i] == 0) {
            close(go_pipe[1]);
            close(res_a[0]);
            close(res_b[0]);
            close(res_fds[1 - i]);
            char ch = 0;
            assert(read(go_pipe[0], &ch, 1U) == 1);
            close(go_pipe[0]);
            char path[4096] = "";
            rot_status st = rot_cli_reserve_output_path(dir_tmpl, "shot", "png", path, sizeof path);
            assert(st == ROT_OK);
            size_t len = strlen(path) + 1U;
            assert(write(res_fds[i], path, len) == (ssize_t)len);
            close(res_fds[i]);
            _exit(0);
        }
    }
    close(go_pipe[0]);
    close(res_a[1]);
    close(res_b[1]);
    assert(write(go_pipe[1], "GG", 2U) == 2);
    close(go_pipe[1]);

    char path_a[4096] = "";
    char path_b[4096] = "";
    read_fd_into_buf(res_a[0], path_a, sizeof path_a);
    read_fd_into_buf(res_b[0], path_b, sizeof path_b);
    close(res_a[0]);
    close(res_b[0]);
    for (int i = 0; i < 2; ++i) {
        int st = 0;
        while (waitpid(pids[i], &st, 0) < 0 && errno == EINTR) {
        }
        assert(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }

    assert(path_a[0] != '\0' && path_b[0] != '\0');
    const char *name_a = strrchr(path_a, '/');
    assert(name_a != NULL && strncmp(name_a, "/rotulus-", 9U) == 0);
    const char *name_b = strrchr(path_b, '/');
    assert(name_b != NULL && strncmp(name_b, "/rotulus-", 9U) == 0);
    assert(strcmp(path_a, path_b) != 0);
    assert(file_exists(path_a) && file_exists(path_b));
    unlink(path_a);
    unlink(path_b);
    rmdir(dir_tmpl);
}

static uint8_t *build_marked_two_part_image(uint32_t w, uint32_t p0_h, uint32_t p1_h, uint32_t *out_mark_h,
                                            uint32_t *out_total_h) {
    uint32_t mark_h = rot_mark_height(w, 1.0);
    uint32_t total_h = p0_h + mark_h + p1_h;
    uint8_t *rgba = calloc((size_t)w * total_h, 4U);
    assert(rgba != NULL);
    fill_pattern_rows(rgba, w, 0U, p0_h, 111U);
    rot_mark mk = {.break_number = 1U, .break_count = 1U, .lost_frames = 2U, .rows_above = p0_h};
    assert(rot_mark_draw(&mk, w, 1.0, rgba + (size_t)p0_h * w * 4U, (size_t)w * 4U) == ROT_OK);
    fill_pattern_rows(rgba, w, p0_h + mark_h, p1_h, 222U);
    *out_mark_h = mark_h;
    *out_total_h = total_h;
    return rgba;
}

static void verify_strips_contain_no_marks(const char *strips_dir, size_t strip_count) {
    assert(strip_count >= 2U);
    for (size_t i = 1U; i <= strip_count; ++i) {
        char spath[640];
        snprintf(spath, sizeof spath, "%s/strip-%04zu.png", strips_dir, i);
        assert(file_exists(spath));
        rot_picture *spic = NULL;
        rot_row_source ssrc = {0};
        assert(rot_picture_open(spath, &spic, &ssrc) == ROT_OK);
        rot_mark_found *found = NULL;
        size_t fcount = 0U;
        assert(rot_marks_find(&ssrc, &found, &fcount) == ROT_OK);
        assert(fcount == 0U);
        rot_marks_free(found);
        rot_picture_close(spic);
        unlink(spath);
    }
}

static void test_commit_strips_before_picture_and_json(void) {
    char tmp_dir[] = "/tmp/rotulus-commit-XXXXXX";
    assert(mkdtemp(tmp_dir) != NULL);

    uint32_t w = 320U;
    uint32_t p0_h = 200U;
    uint32_t p1_h = 220U;
    uint32_t mark_h = 0U;
    uint32_t total_h = 0U;
    uint8_t *rgba = build_marked_two_part_image(w, p0_h, p1_h, &mark_h, &total_h);

    char out_img[512];
    char strips_dir[512];
    char res_json[512];
    char strips_manifest[640];
    snprintf(out_img, sizeof out_img, "%s/page.png", tmp_dir);
    snprintf(strips_dir, sizeof strips_dir, "%s/strips", tmp_dir);
    snprintf(res_json, sizeof res_json, "%s/result.json", tmp_dir);
    snprintf(strips_manifest, sizeof strips_manifest, "%s/strips.json", strips_dir);

    mem_source ms = {.width = w, .height = total_h, .rgba = rgba, .watch_file = strips_manifest};
    rot_row_source src = {.width = w, .height = total_h, .has_unseen = false, .context = &ms, .read = mem_source_read};

    rot_cli_opts opts = {
        .cmd = "scroll",
        .output = out_img,
        .strips_dir = strips_dir,
        .result_json = res_json,
        .strip_max_height = 250U,
    };
    rot_config cfg = rot_config_default();
    rot_cli_part parts[2] = {
        {.x = 0U, .y = 0U, .width = w, .height = p0_h, .averaged = false},
        {.x = 0U, .y = p0_h + mark_h, .width = w, .height = p1_h, .averaged = false},
    };
    rot_cli_gap gap = {
        .after_y = p0_h - 1U, .rejected_frames = 2U, .mark_y = p0_h, .mark_height = mark_h, .reason = "tracking-lost"};
    rot_cli_capture_stats cstats = {.attempted_frames = 10U,
                                    .accepted_frames = 7U,
                                    .duplicate_frames = 1U,
                                    .rejected_frames = 2U,
                                    .document_height = p0_h + p1_h,
                                    .document_travel = 120U,
                                    .frames = 10U,
                                    .same = 1U,
                                    .exact = 7U,
                                    .lost = 2U,
                                    .fixed_cells = 4U,
                                    .memory_bytes = 1024U};
    rot_cli_result res = {.geometry = "0,0 320x200",
                          .parts = parts,
                          .part_count = 2U,
                          .gaps = &gap,
                          .gap_count = 1U,
                          .capture = &cstats,
                          .error_status = ROT_ERR_NO_SPACE,
                          .error_message = "no space left on disk during capture"};

    assert(rot_cli_commit_capture(&opts, &cfg, &src, &res, ROT_FMT_PNG, "scroll") == 4);
    assert(file_exists(out_img) && file_exists(res_json) && file_exists(strips_manifest));
    assert(ms.reads_before_watch > 0U && ms.reads_after_watch > 0U);
    verify_strips_contain_no_marks(strips_dir, res.strip_count);

    char jbuf[4096];
    read_text_file(res_json, jbuf, sizeof jbuf);
    assert(strstr(jbuf, "\"schema\": \"rotulus/capture-1\"") != NULL);
    assert(strstr(jbuf, "\"unseen\": false") != NULL && strstr(jbuf, "\"mark_y\": 200") != NULL);
    assert(strstr(jbuf, "\"fixed_cells\": 4") != NULL);
    assert(strstr(jbuf, "\"error\": {\"code\": \"no-space\"") != NULL);

    /* Clean capture with unseen areas omits error and exits 0. */
    char clean_img[512];
    char clean_json[512];
    snprintf(clean_img, sizeof clean_img, "%s/clean.png", tmp_dir);
    snprintf(clean_json, sizeof clean_json, "%s/clean.json", tmp_dir);
    rot_row_source unseen_src = src;
    unseen_src.has_unseen = true;
    rot_cli_opts clean_opts = {
        .cmd = "scroll", .output = clean_img, .result_json = clean_json, .strip_max_height = 2400U};
    rot_cli_result clean_res = {.geometry = "0,0 320x200", .parts = parts, .part_count = 1U, .capture = &cstats};
    assert(rot_cli_commit_capture(&clean_opts, &cfg, &unseen_src, &clean_res, ROT_FMT_PNG, "scroll") == 0);
    read_text_file(clean_json, jbuf, sizeof jbuf);
    assert(strstr(jbuf, "\"unseen\": true") != NULL && strstr(jbuf, "\"error\"") == NULL);

    unlink(clean_img);
    unlink(clean_json);
    unlink(strips_manifest);
    rmdir(strips_dir);
    unlink(out_img);
    unlink(res_json);
    rmdir(tmp_dir);
    free(rgba);
}

static void test_commit_cancel_preserves_explicit_files(void) {
    char tmp_dir[] = "/tmp/rotulus-cancel-XXXXXX";
    assert(mkdtemp(tmp_dir) != NULL);

    uint32_t w = 320U;
    uint32_t h = 240U;
    uint8_t *rgba = calloc((size_t)w * h, 4U);
    assert(rgba != NULL);
    fill_pattern_rows(rgba, w, 0U, h, 333U);

    char out_img[512];
    char strips_dir[512];
    char res_json[512];
    char strips_manifest[640];
    char strip1[640];
    snprintf(out_img, sizeof out_img, "%s/existing.png", tmp_dir);
    snprintf(strips_dir, sizeof strips_dir, "%s/strips", tmp_dir);
    snprintf(res_json, sizeof res_json, "%s/existing.json", tmp_dir);
    snprintf(strips_manifest, sizeof strips_manifest, "%s/strips.json", strips_dir);
    snprintf(strip1, sizeof strip1, "%s/strip-0001.png", strips_dir);

    write_text_file(out_img, "ORIGINAL-IMAGE");
    write_text_file(res_json, "ORIGINAL-JSON");

    mem_source ms = {
        .width = w,
        .height = h,
        .rgba = rgba,
        .watch_file = strips_manifest,
        .cancel_after_watch_reads = 1,
    };
    rot_row_source src = {.width = w, .height = h, .has_unseen = false, .context = &ms, .read = mem_source_read};
    rot_cli_part part = {.x = 0U, .y = 0U, .width = w, .height = h};
    rot_cli_opts opts = {
        .cmd = "shot", .output = out_img, .strips_dir = strips_dir, .result_json = res_json, .strip_max_height = 240U};
    rot_config cfg = rot_config_default();
    rot_cli_result res = {.geometry = "0,0 320x240", .parts = &part, .part_count = 1U};

    rot_sig_install();
    assert(rot_cli_commit_capture(&opts, &cfg, &src, &res, ROT_FMT_PNG, "shot") == 130);
    rot_sig_close();

    char check[64];
    read_text_file(out_img, check, sizeof check);
    assert(strcmp(check, "ORIGINAL-IMAGE") == 0);
    read_text_file(res_json, check, sizeof check);
    assert(strcmp(check, "ORIGINAL-JSON") == 0);
    assert(file_exists(strips_manifest) && file_exists(strip1));

    /* A complete set of strips outlives the picture. */
    ms.cancel_after_watch_reads = 0;
    ms.fail_after_watch = true;
    rot_cli_result fail_res = {.geometry = "0,0 320x240", .parts = &part, .part_count = 1U};
    assert(rot_cli_commit_capture(&opts, &cfg, &src, &fail_res, ROT_FMT_PNG, "shot") == 2);
    assert(file_exists(strips_manifest) && file_exists(strip1));
    read_text_file(out_img, check, sizeof check);
    assert(strcmp(check, "ORIGINAL-IMAGE") == 0);

    rmdir(strips_dir);
    unlink(out_img);
    unlink(res_json);
    rmdir(tmp_dir);
    free(rgba);
}

/* A picture that can be written outlives a failure to write its strips or its record. */
static void test_commit_side_output_failure_keeps_picture(void) {
    char tmp_dir[] = "/tmp/rotulus-side-XXXXXX";
    assert(mkdtemp(tmp_dir) != NULL);

    uint32_t w = 320U;
    uint32_t h = 240U;
    uint8_t *rgba = calloc((size_t)w * h, 4U);
    assert(rgba != NULL);
    fill_pattern_rows(rgba, w, 0U, h, 444U);
    mem_source ms = {.width = w, .height = h, .rgba = rgba};
    rot_row_source src = {.width = w, .height = h, .has_unseen = false, .context = &ms, .read = mem_source_read};
    rot_cli_part part = {.x = 0U, .y = 0U, .width = w, .height = h};

    char json_as_dir[512];
    char strips_as_file[512];
    char res_json[512];
    snprintf(json_as_dir, sizeof json_as_dir, "%s/taken", tmp_dir);
    snprintf(strips_as_file, sizeof strips_as_file, "%s/not-a-dir", tmp_dir);
    snprintf(res_json, sizeof res_json, "%s/result.json", tmp_dir);
    assert(mkdir(json_as_dir, 0700) == 0);
    write_text_file(strips_as_file, "ORIGINAL");

    rot_config cfg = rot_config_default();
    snprintf(cfg.output_dir, sizeof cfg.output_dir, "%s/pictures", tmp_dir);

    rot_cli_opts json_opts = {.cmd = "scroll", .result_json = json_as_dir, .strip_max_height = 240U};
    rot_cli_result json_res = {.geometry = "0,0 320x240", .parts = &part, .part_count = 1U};
    assert(rot_cli_commit_capture(&json_opts, &cfg, &src, &json_res, ROT_FMT_PNG, "first") == 4);

    rot_cli_opts strip_opts = {
        .cmd = "scroll", .strips_dir = strips_as_file, .result_json = res_json, .strip_max_height = 240U};
    rot_cli_result strip_res = {.geometry = "0,0 320x240", .parts = &part, .part_count = 1U};
    assert(rot_cli_commit_capture(&strip_opts, &cfg, &src, &strip_res, ROT_FMT_PNG, "second") == 4);

    char jbuf[4096];
    read_text_file(res_json, jbuf, sizeof jbuf);
    assert(strstr(jbuf, "\"strips\": []") != NULL && strstr(jbuf, "\"error\": {\"code\": ") != NULL);
    read_text_file(strips_as_file, jbuf, sizeof jbuf);
    assert(strcmp(jbuf, "ORIGINAL") == 0);

    /* Strips that cannot be written leave the earlier set and its record. */
    char old_set[512];
    char old_record[640];
    char blocked[640];
    snprintf(old_set, sizeof old_set, "%s/old", tmp_dir);
    snprintf(old_record, sizeof old_record, "%s/strips.json", old_set);
    snprintf(blocked, sizeof blocked, "%s/strip-0001.png", old_set);
    assert(mkdir(old_set, 0700) == 0 && mkdir(blocked, 0700) == 0);
    write_text_file(old_record, "ORIGINAL");
    rot_cli_opts set_opts = {.cmd = "scroll", .strips_dir = old_set, .strip_max_height = 240U};
    rot_cli_result set_res = {.geometry = "0,0 320x240", .parts = &part, .part_count = 1U};
    assert(rot_cli_commit_capture(&set_opts, &cfg, &src, &set_res, ROT_FMT_PNG, "third") == 4);
    read_text_file(old_record, jbuf, sizeof jbuf);
    assert(strcmp(jbuf, "ORIGINAL") == 0);
    assert(unlink(old_record) == 0 && rmdir(blocked) == 0 && rmdir(old_set) == 0);

    DIR *dir = opendir(cfg.output_dir);
    assert(dir != NULL);
    size_t pictures = 0U;
    for (struct dirent *e = readdir(dir); e != NULL; e = readdir(dir)) {
        if (e->d_name[0] == '.') {
            continue;
        }
        char path[1024];
        struct stat st = {0};
        snprintf(path, sizeof path, "%s/%s", cfg.output_dir, e->d_name);
        assert(stat(path, &st) == 0 && st.st_size > 0);
        assert(unlink(path) == 0);
        pictures += 1U;
    }
    closedir(dir);
    assert(pictures == 3U);

    rmdir(cfg.output_dir);
    rmdir(json_as_dir);
    unlink(strips_as_file);
    unlink(res_json);
    rmdir(tmp_dir);
    free(rgba);
}

static uint8_t *build_two_mark_fixture(uint32_t w, uint32_t h0, uint32_t h1, uint32_t h2, uint32_t *out_mh,
                                       uint8_t **out_expected) {
    uint32_t mh = rot_mark_height(w, 1.0);
    uint32_t total_h = h0 + mh + h1 + mh + h2;
    uint32_t clean_h = h0 + h1 + h2;
    uint8_t *marked = calloc((size_t)w * total_h, 4U);
    uint8_t *expected = calloc((size_t)w * clean_h, 4U);
    assert(marked != NULL && expected != NULL);

    fill_pattern_rows(expected, w, 0U, h0, 10U);
    fill_pattern_rows(expected, w, h0, h1, 20U);
    fill_pattern_rows(expected, w, h0 + h1, h2, 30U);

    memcpy(marked, expected, (size_t)h0 * w * 4U);
    rot_mark m1 = {.break_number = 1U, .break_count = 2U, .lost_frames = 3U, .rows_above = h0};
    assert(rot_mark_draw(&m1, w, 1.0, marked + (size_t)h0 * w * 4U, (size_t)w * 4U) == ROT_OK);
    memcpy(marked + (size_t)(h0 + mh) * w * 4U, expected + (size_t)h0 * w * 4U, (size_t)h1 * w * 4U);
    rot_mark m2 = {.break_number = 2U, .break_count = 2U, .lost_frames = 1U, .rows_above = h0 + h1};
    assert(rot_mark_draw(&m2, w, 1.0, marked + (size_t)(h0 + mh + h1) * w * 4U, (size_t)w * 4U) == ROT_OK);
    memcpy(marked + (size_t)(h0 + mh + h1 + mh) * w * 4U, expected + (size_t)(h0 + h1) * w * 4U, (size_t)h2 * w * 4U);

    *out_mh = mh;
    *out_expected = expected;
    return marked;
}

static void test_unmark_cli(void) {
    assert(access(rotulus_bin_path(), X_OK) == 0);
    char tmp_dir[] = "/tmp/rotulus-unmark-XXXXXX";
    assert(mkdtemp(tmp_dir) != NULL);

    uint32_t w = 360U;
    uint32_t h0 = 120U;
    uint32_t h1 = 140U;
    uint32_t h2 = 100U;
    uint32_t mh = 0U;
    uint8_t *expected = NULL;
    uint8_t *marked = build_two_mark_fixture(w, h0, h1, h2, &mh, &expected);
    uint32_t total_h = h0 + mh + h1 + mh + h2;
    uint32_t clean_h = h0 + h1 + h2;

    char in_png[512];
    char in_jxl[512];
    char out_png[512];
    char out_clean[512];
    char sym_in[512];
    char hard_in[512];
    char only_mark_png[512];
    snprintf(in_png, sizeof in_png, "%s/marked.png", tmp_dir);
    snprintf(in_jxl, sizeof in_jxl, "%s/marked.jxl", tmp_dir);
    snprintf(out_png, sizeof out_png, "%s/unmarked.png", tmp_dir);
    snprintf(out_clean, sizeof out_clean, "%s/already-clean.png", tmp_dir);
    snprintf(sym_in, sizeof sym_in, "%s/link.png", tmp_dir);
    snprintf(hard_in, sizeof hard_in, "%s/hard.png", tmp_dir);
    snprintf(only_mark_png, sizeof only_mark_png, "%s/only-mark.png", tmp_dir);

    mem_source ms = {.width = w, .height = total_h, .rgba = marked};
    rot_row_source msrc = {.width = w, .height = total_h, .has_unseen = false, .context = &ms, .read = mem_source_read};
    assert(rot_picture_write(in_png, ROT_FMT_PNG, &msrc) == ROT_OK);
    assert(rot_picture_write(in_jxl, ROT_FMT_JXL, &msrc) == ROT_OK);
    assert(symlink(in_png, sym_in) == 0);
    assert(link(in_png, hard_in) == 0);

    char out_buf[2048];
    char err_buf[2048];
    const char *same_argv[] = {"rotulus", "unmark", in_png, "-o", in_png, NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, same_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 2);
    assert(strstr(err_buf, "refusing to overwrite") != NULL);
    const char *sym_argv[] = {"rotulus", "unmark", in_png, "-o", sym_in, NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, sym_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 2);
    const char *hard_argv[] = {"rotulus", "unmark", in_png, "-o", hard_in, NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, hard_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 2);

    const char *unmark_jxl[] = {"rotulus", "unmark", in_jxl, "-o", out_png, NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, unmark_jxl, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(strcmp(out_buf, "removed 2 break marks\n") == 0);

    rot_image decoded = {0};
    assert(rot_png_read(out_png, &decoded) == ROT_OK);
    assert(decoded.width == w && decoded.height == clean_h);
    assert(memcmp(decoded.rgba, expected, (size_t)w * clean_h * 4U) == 0);
    rot_image_free(&decoded);

    const char *unmark_clean[] = {"rotulus", "unmark", out_png, "-o", out_clean, NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, unmark_clean, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(strcmp(out_buf, "removed 0 break marks\n") == 0);

    const char *unmark_stdout[] = {"rotulus", "unmark", in_png, "-o", "-", NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, unmark_stdout, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(strcmp(err_buf, "removed 2 break marks\n") == 0);
    assert((unsigned char)out_buf[0] == 0x89U && out_buf[1] == 'P' && out_buf[2] == 'N' && out_buf[3] == 'G');

    const char *unmark_missing[] = {"rotulus", "unmark", in_png, NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, unmark_missing, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 2);
    mem_source oms = {.width = w, .height = mh, .rgba = marked + (size_t)h0 * w * 4U};
    rot_row_source osrc = {.width = w, .height = mh, .has_unseen = false, .context = &oms, .read = mem_source_read};
    assert(rot_picture_write(only_mark_png, ROT_FMT_PNG, &osrc) == ROT_OK);
    const char *unmark_empty[] = {"rotulus", "unmark", only_mark_png, "-o", out_clean, NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, unmark_empty, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 2);
    assert(strstr(err_buf, "nothing left") != NULL);

    unlink(only_mark_png);
    unlink(hard_in);
    unlink(sym_in);
    unlink(in_png);
    unlink(in_jxl);
    unlink(out_png);
    unlink(out_clean);
    rmdir(tmp_dir);
    free(marked);
    free(expected);
}

static void test_doctor_and_help_cli(void) {
    assert(access(rotulus_bin_path(), X_OK) == 0);
    char tmp_dir[] = "/tmp/rotulus-doc-XXXXXX";
    assert(mkdtemp(tmp_dir) != NULL);

    char out_buf[8192];
    char err_buf[2048];
    const char *bad_strip_h[] = {"rotulus", "shot", "--strip-max-height", "63", NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, bad_strip_h, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 2);
    const char *help_argv[] = {"rotulus", "--help", NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, help_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(strstr(out_buf, "unmark IMAGE -o OUT") != NULL && strstr(out_buf, "--no-marks") != NULL);

    assert(strstr(out_buf, "finish a running scroll") && !strstr(out_buf, "snip"));
    const char *short_help[] = {"rotulus", "--config", "missing-config", "-h", NULL};
    const char *version[] = {"rotulus", "--config", "missing-config", "--version", NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, short_help, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(strstr(out_buf, "usage: rotulus"));
    assert(run_rotulus_cli(tmp_dir, NULL, version, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(!strncmp(out_buf, "rotulus ", 8));

    char cache_ok_dir[512];
    char cache_bad_dir[512];
    char blocker[640];
    char custom_cfg[512];
    snprintf(cache_ok_dir, sizeof cache_ok_dir, "%s/cache-ok", tmp_dir);
    snprintf(cache_bad_dir, sizeof cache_bad_dir, "%s/cache-bad", tmp_dir);
    snprintf(blocker, sizeof blocker, "%s/rotulus", cache_bad_dir);
    snprintf(custom_cfg, sizeof custom_cfg, "%s/custom.toml", tmp_dir);
    assert(mkdir(cache_ok_dir, 0700) == 0 && mkdir(cache_bad_dir, 0700) == 0);
    write_text_file(blocker, "not a directory\n");
    write_text_file(custom_cfg, "[capture]\nfps = 30\n");

    const char *doc_cfg_argv[] = {"rotulus", "doctor", "--config", custom_cfg, NULL};
    assert(run_rotulus_cli_env(tmp_dir, cache_ok_dir, NULL, doc_cfg_argv, out_buf, sizeof out_buf, err_buf,
                               sizeof err_buf) == 1);
    assert(strstr(out_buf, custom_cfg) != NULL);
    assert(strstr(out_buf, "zwlr-layer-shell-v1") != NULL);
    assert(strstr(out_buf, "cache: ok") != NULL);
    assert(strstr(out_buf, "\nok       libcrypto.so.") != NULL);
    assert(strstr(out_buf, "cjxl") == NULL);

    const char *doc_argv[] = {"rotulus", "doctor", NULL};
    assert(run_rotulus_cli_env(tmp_dir, cache_bad_dir, NULL, doc_argv, out_buf, sizeof out_buf, err_buf,
                               sizeof err_buf) == 1);
    assert(strstr(out_buf, "cache: unwritable") != NULL);

    unlink(custom_cfg);
    unlink(blocker);
    rmdir(cache_bad_dir);
    rmdir(cache_ok_dir);
    rmdir(tmp_dir);
}

static volatile sig_atomic_t g_test_last_sig = 0;

static void test_on_signal(int sig) {
    g_test_last_sig = sig;
}

typedef struct fake_session_child {
    pid_t pid;
    int sig_fd;
} fake_session_child;

static fake_session_child spawn_fake_session_child(const char *rot_dir, bool claim_json, const char *phase,
                                                   const char *geometry) {
    int ready_pipe[2] = {-1, -1};
    int sig_pipe[2] = {-1, -1};
    assert(pipe(ready_pipe) == 0);
    assert(pipe(sig_pipe) == 0);

    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        close(ready_pipe[0]);
        close(sig_pipe[0]);
        g_test_last_sig = 0;
        struct sigaction sa = {0};
        sa.sa_handler = test_on_signal;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGUSR1, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);

        rot_session_handle h = {0};
        if (claim_json) {
            assert(rot_session_claim_at(rot_dir, phase, geometry, &h, NULL) == ROT_SESSION_OK);
        }
        char ok = '1';
        assert(write(ready_pipe[1], &ok, 1U) == 1);
        close(ready_pipe[1]);

        while (g_test_last_sig == 0) {
            pause();
        }
        int received = (int)g_test_last_sig;
        assert(write(sig_pipe[1], &received, sizeof received) == (ssize_t)sizeof received);
        close(sig_pipe[1]);
        if (claim_json) {
            rot_session_release(&h);
        }
        _exit(0);
    }

    close(ready_pipe[1]);
    close(sig_pipe[1]);
    char ok = 0;
    assert(read(ready_pipe[0], &ok, 1U) == 1 && ok == '1');
    close(ready_pipe[0]);
    return (fake_session_child){.pid = pid, .sig_fd = sig_pipe[0]};
}

static int reap_fake_session_child(fake_session_child *child) {
    int received = 0;
    ssize_t n = read(child->sig_fd, &received, sizeof received);
    close(child->sig_fd);
    child->sig_fd = -1;
    assert(n == (ssize_t)sizeof received);
    int status = 0;
    while (waitpid(child->pid, &status, 0) < 0 && errno == EINTR) {
    }
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return received;
}

static void cleanup_session_dir(const char *rot_dir) {
    char path[4096];
    snprintf(path, sizeof path, "%s/session.json", rot_dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/session.pid", rot_dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/session.lock", rot_dir);
    unlink(path);
    rmdir(rot_dir);
}

static void test_session_json_and_lifecycle(void) {
    rot_session_info src = {
        .pid = 4242,
        .phase = "capturing",
        .geometry = "100,200 800x600",
        .has_geometry = true,
        .started_at_ms = 1797804430000LL,
        .proc_start_ticks = 987654ULL,
        .has_proc_start = true,
    };
    char buf[512];
    FILE *fp = fmemopen(buf, sizeof buf, "w");
    assert(fp != NULL);
    rot_session_write_json(fp, &src);
    assert(fclose(fp) == 0);

    rot_session_info parsed = {0};
    assert(rot_session_parse_json(buf, strlen(buf), &parsed));
    assert(parsed.pid == 4242 && strcmp(parsed.phase, "capturing") == 0);
    assert(parsed.has_geometry && strcmp(parsed.geometry, "100,200 800x600") == 0);
    assert(parsed.has_proc_start && parsed.proc_start_ticks == 987654ULL);

    /* Forward compatibility: unknown additive JSON keys are skipped cleanly. */
    const char *ext_json = "{\"schema\":\"rotulus/session-1\",\"pid\":42,\"phase\":\"capturing\","
                           "\"extra_arr\":[1,true,null,{\"k\":\"v\"}],\"extra_num\":-3.5e+2}";
    assert(rot_session_parse_json(ext_json, strlen(ext_json), &parsed));
    assert(parsed.pid == 42 && !parsed.has_proc_start);

    char xdg_tmpl[] = "/tmp/rotulus-sess-life-XXXXXX";
    assert(mkdtemp(xdg_tmpl) != NULL);
    char rot_dir[512];
    snprintf(rot_dir, sizeof rot_dir, "%s/rotulus", xdg_tmpl);

    rot_session_info info = {0};
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_NONE);
    assert(!file_exists(rot_dir));

    rot_session_handle h = {0};
    assert(rot_session_claim_at(rot_dir, "selecting", NULL, &h, NULL) == ROT_SESSION_OK);
    assert(rot_session_update(&h, "capturing", "10,20 300x400", "excluded") == ROT_SESSION_OK);
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_OK);
    assert(strcmp(info.phase, "capturing") == 0 && info.has_geometry && info.has_proc_start);
    assert(strcmp(info.layers, "excluded") == 0);

    /* Mismatched starttime for our own live PID is detected as PID reuse and cleaned as stale. */
    char json_path[640];
    snprintf(json_path, sizeof json_path, "%s/session.json", rot_dir);
    char reused[256];
    snprintf(reused, sizeof reused,
             "{\"schema\":\"rotulus/session-1\",\"pid\":%ld,\"phase\":\"capturing\",\"starttime\":1}\n",
             (long)getpid());
    write_text_file(json_path, reused);
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_NONE);
    assert(!file_exists(json_path));

    /* Non-private directory permissions (0755) must be rejected. */
    assert(chmod(rot_dir, 0755) == 0);
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_ERR_IO);
    assert(chmod(rot_dir, 0700) == 0);

    rot_session_release(&h);
    cleanup_session_dir(rot_dir);
    rmdir(xdg_tmpl);
}

static void test_session_esrch_cleanup(void) {
    char xdg_tmpl[] = "/tmp/rotulus-sess-esrch-XXXXXX";
    assert(mkdtemp(xdg_tmpl) != NULL);
    char rot_dir[512];
    char json_path[640];
    char pid_path[640];
    snprintf(rot_dir, sizeof rot_dir, "%s/rotulus", xdg_tmpl);
    assert(mkdir(rot_dir, 0700) == 0);
    snprintf(json_path, sizeof json_path, "%s/session.json", rot_dir);
    snprintf(pid_path, sizeof pid_path, "%s/session.pid", rot_dir);

    /* Spawn a child that exits immediately so its PID is definitely dead. */
    pid_t dead_pid = fork();
    assert(dead_pid >= 0);
    if (dead_pid == 0) {
        _exit(0);
    }
    int st = 0;
    while (waitpid(dead_pid, &st, 0) < 0 && errno == EINTR) {
    }

    char payload[256];
    snprintf(payload, sizeof payload, "{\"schema\":\"rotulus/session-1\",\"pid\":%ld,\"phase\":\"capturing\"}\n",
             (long)dead_pid);
    write_text_file(json_path, payload);
    snprintf(payload, sizeof payload, "%ld\n", (long)dead_pid);
    write_text_file(pid_path, payload);

    assert(rot_session_signal_at(rot_dir, SIGUSR1, NULL) == ROT_SESSION_NONE);
    assert(!file_exists(json_path) && !file_exists(pid_path));

    cleanup_session_dir(rot_dir);
    rmdir(xdg_tmpl);
}

/* A record that names another process, or none, must not lend its credit to the PID beside it. */
static void test_session_pid_needs_its_record(void) {
    char xdg_tmpl[] = "/tmp/rotulus-sess-pid-XXXXXX";
    assert(mkdtemp(xdg_tmpl) != NULL);
    char rot_dir[512], json_path[640], pid_path[640];
    snprintf(rot_dir, sizeof rot_dir, "%s/rotulus", xdg_tmpl);
    snprintf(json_path, sizeof json_path, "%s/session.json", rot_dir);
    snprintf(pid_path, sizeof pid_path, "%s/session.pid", rot_dir);
    assert(mkdir(rot_dir, 0700) == 0);

    char long_key[200];
    memset(long_key, 'x', sizeof long_key - 1U);
    long_key[sizeof long_key - 1U] = '\0';
    char own_pid[32], reused[640], live[640];
    snprintf(own_pid, sizeof own_pid, "%ld\n", (long)getpid());
    snprintf(reused, sizeof reused,
             "{\"schema\":\"rotulus/session-1\",\"pid\":%ld,\"phase\":\"capturing\",\"starttime\":1,\"%s\":123}",
             (long)getpid(), long_key);
    snprintf(live, sizeof live, "{\"schema\":\"rotulus/session-1\",\"%s\":[],\"pid\":%ld,\"phase\":\"capturing\"}",
             long_key, (long)getpid());

    struct sigaction sa = {0}, old = {0};
    sa.sa_handler = test_on_signal;
    sigemptyset(&sa.sa_mask);
    assert(sigaction(SIGUSR1, &sa, &old) == 0);
    g_test_last_sig = 0;
    const char *stale[] = {reused, "{\"schema\":\"rotulus/session-1\",\"pid\":", "", "{}"};
    for (size_t i = 0U; i < sizeof stale / sizeof *stale; ++i) {
        write_text_file(json_path, stale[i]);
        write_text_file(pid_path, own_pid);
        assert(rot_session_signal_at(rot_dir, SIGUSR1, NULL) == ROT_SESSION_NONE);
        assert(g_test_last_sig == 0 && !file_exists(json_path) && !file_exists(pid_path));
    }
    /* The record stays as long as the PID beside it does. */
    char inside[700];
    snprintf(inside, sizeof inside, "%s/file", pid_path);
    write_text_file(json_path, reused);
    assert(mkdir(pid_path, 0700) == 0);
    write_text_file(inside, own_pid);
    assert(rot_session_signal_at(rot_dir, SIGUSR1, NULL) != ROT_SESSION_OK && g_test_last_sig == 0);
    assert(file_exists(json_path) && unlink(inside) == 0 && rmdir(pid_path) == 0);

    write_text_file(json_path, live);
    rot_session_info info = {0};
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_OK && info.pid == getpid());
    assert(unlink(json_path) == 0);

    /* The PID alone still stands for a session. */
    write_text_file(pid_path, own_pid);
    assert(rot_session_signal_at(rot_dir, SIGUSR1, NULL) == ROT_SESSION_OK && g_test_last_sig == SIGUSR1);
    assert(sigaction(SIGUSR1, &old, NULL) == 0);

    cleanup_session_dir(rot_dir);
    rmdir(xdg_tmpl);
}

/* None of these may wait for a writer, least of all while the session lock is held. */
static void test_named_pipes_never_block(void) {
    char tmp_dir[] = "/tmp/rotulus-fifo-XXXXXX";
    assert(mkdtemp(tmp_dir) != NULL);
    char rot_dir[512], path[640], out[1024], err[1024];
    snprintf(rot_dir, sizeof rot_dir, "%s/rotulus", tmp_dir);
    assert(mkdir(rot_dir, 0700) == 0);

    const char *status[] = {"rotulus", "status", NULL};
    const char *names[] = {"session.json", "session.pid"};
    for (size_t i = 0U; i < sizeof names / sizeof *names; ++i) {
        snprintf(path, sizeof path, "%s/%s", rot_dir, names[i]);
        assert(mkfifo(path, 0600) == 0);
        assert(run_rotulus_cli(tmp_dir, NULL, status, out, sizeof out, err, sizeof err) == 2);
        assert(unlink(path) == 0);
    }

    snprintf(path, sizeof path, "%s/settings", tmp_dir);
    assert(mkfifo(path, 0600) == 0);
    const char *get[] = {"rotulus", "config", "get", "capture.fps", "--config", path, NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, get, out, sizeof out, err, sizeof err) == 2);
    assert(strstr(err, "not a regular file") != NULL);
    const char *set[] = {"rotulus", "config", "set", "capture.fps", "20", "--config", path, NULL};
    assert(run_rotulus_cli(tmp_dir, NULL, set, out, sizeof out, err, sizeof err) == 2);
    assert(unlink(path) == 0);

    /* An empty name is a mistake, not a wish for the defaults. */
    get[5] = "";
    set[6] = "";
    assert(run_rotulus_cli(tmp_dir, NULL, get, out, sizeof out, err, sizeof err) == 2 && !*out);
    assert(run_rotulus_cli(tmp_dir, NULL, set, out, sizeof out, err, sizeof err) == 2);
    snprintf(path, sizeof path, "%s/config.toml", rot_dir);
    assert(!file_exists(path));

    cleanup_session_dir(rot_dir);
    rmdir(tmp_dir);
}

/* Runs a shell command with $R as the program and private folders below dir. */
static int run_shell(const char *dir, const char *command) {
    char line[2048];
    int n = snprintf(line, sizeof line,
                     "unset WAYLAND_DISPLAY HYPRLAND_INSTANCE_SIGNATURE ROTULUS_CONFIG; R=$(realpath '%s'); cd '%s' && "
                     "export XDG_RUNTIME_DIR=$PWD XDG_CACHE_HOME=$PWD XDG_CONFIG_HOME=$PWD; %s",
                     rotulus_bin_path(), dir, command);
    assert(n > 0 && (size_t)n < sizeof line);
    int status = system(line);
    assert(WIFEXITED(status));
    return WEXITSTATUS(status);
}

static void test_failed_standard_output(void) {
    char tmp_dir[] = "/tmp/rotulus-full-XXXXXX";
    assert(mkdtemp(tmp_dir) != NULL);
    char rot_dir[512];
    snprintf(rot_dir, sizeof rot_dir, "%s/rotulus", tmp_dir);
    fake_session_child child = spawn_fake_session_child(rot_dir, true, "capturing", NULL);
    const char *printing[] = {"status", "--version", "--help", "doctor", "config get capture.fps"};
    for (size_t i = 0U; i < sizeof printing / sizeof *printing; ++i) {
        char command[256], err[512], err_path[512];
        snprintf(command, sizeof command, "\"$R\" %s >/dev/full 2>err", printing[i]);
        assert(run_shell(tmp_dir, command) == 2);
        snprintf(err_path, sizeof err_path, "%s/err", tmp_dir);
        read_text_file(err_path, err, sizeof err);
        assert(strcmp(err, "rotulus: failed writing standard output\n") == 0);
    }
    /* The same when the reader of a pipe has left. */
    assert(run_shell(tmp_dir, "{ sleep 0.1; \"$R\" --version 2>err; echo $? >code; } | :; "
                              "test $(cat code) = 2 && grep -q 'failed writing' err && rm code") == 0);
    /* A command with nothing to print does not need its output. */
    assert(run_shell(tmp_dir, "\"$R\" finish >&-") == 0);
    assert(reap_fake_session_child(&child) == SIGUSR1);
    assert(run_shell(tmp_dir, "\"$R\" finish >/dev/full 2>err; test $? = 2 && rm err") == 0);
    cleanup_session_dir(rot_dir);
    assert(rmdir(tmp_dir) == 0);
}

static void test_file_size_limit(void) {
    char tmp_dir[] = "/tmp/rotulus-limit-XXXXXX";
    assert(mkdtemp(tmp_dir) != NULL);
    enum { SIDE = 200 };
    uint8_t *rgba = calloc((size_t)SIDE * SIDE, 4U);
    assert(rgba != NULL);
    fill_pattern_rows(rgba, SIDE, 0U, SIDE, 555U);
    mem_source ms = {.width = SIDE, .height = SIDE, .rgba = rgba};
    rot_row_source src = {.width = SIDE, .height = SIDE, .context = &ms, .read = mem_source_read};
    char path[512], text[256];
    snprintf(path, sizeof path, "%s/in.png", tmp_dir);
    assert(rot_picture_write(path, ROT_FMT_PNG, &src) == ROT_OK);
    free(rgba);

    /* The limit is one block. The write fails, and what was written so far goes away. */
    assert(run_shell(tmp_dir, "mkdir out; ulimit -c 0; ulimit -f 1; \"$R\" unmark in.png -o out/x.png 2>/dev/null") ==
           2);
    assert(run_shell(tmp_dir, "rmdir out") == 0);

    /* A started program must not inherit an ignored signal. */
    snprintf(path, sizeof path, "%s/slurp", tmp_dir);
    write_text_file(path, "#!/bin/sh\ngrep SigIgn /proc/self/status >\"$XDG_CONFIG_HOME/ignored\"\nexit 1\n");
    assert(chmod(path, 0755) == 0);
    assert(run_shell(tmp_dir, "PATH=$PWD:$PATH \"$R\" shot 2>/dev/null") == 130);
    snprintf(path, sizeof path, "%s/ignored", tmp_dir);
    read_text_file(path, text, sizeof text);
    unsigned long long ignored = 0U;
    assert(sscanf(text, "SigIgn: %llx", &ignored) == 1 &&
           (ignored & (1ULL << (SIGXFSZ - 1) | 1ULL << (SIGPIPE - 1))) == 0U);
    assert(run_shell(tmp_dir, "rm -r in.png slurp ignored rotulus 2>/dev/null; rmdir \"$PWD\"") == 0);
}

static void test_meeting_destinations(void) {
    char tmp_dir[] = "/tmp/rotulus-meet-XXXXXX";
    assert(mkdtemp(tmp_dir) != NULL);
    assert(run_shell(tmp_dir, "mkdir -p real/deep; ln -s real link; ln -s real/deep down; ln -s a.png b.png") == 0);
    const char *meeting[] = {
        "shot -o same.png --result-json ./same.png",
        "shot -o real/same.png --result-json link/same.png",
        "shot -o real/same.png --result-json down/../same.png",
        "shot -o new/x/../same.png --result-json new/same.png",
        "shot -o new/strips.json --strips-dir new",
        "shot -o link/strip-0001.png --strips-dir real/",
        "shot -o a.png --result-json link/strip-12345.png --strips-dir down/..",
        "shot -o new --strips-dir new",
        "shot -o new --strips-dir new/strips",
        "shot -o new --result-json new/result.json",
        "scroll --foreground -o a.png --ready-file $PWD/a.png",
        "scroll --duration 1 --result-json a --ready-file a",
        "scroll -o a.png --result-json a.png",
    };
    const char *apart[] = {
        "shot -o a.png --result-json b.png",
        "shot -o real/a.png --result-json link/a.json --strips-dir real",
        "shot -o new/strip-1.png --result-json new/strips.json.bak --strips-dir new",
        "shot -o new/more/strips.json --strips-dir new",
        "shot -o news --strips-dir new",
        "scroll --foreground -o - --result-json ./-",
    };
    char command[512], err[1024], err_path[512];
    snprintf(err_path, sizeof err_path, "%s/err", tmp_dir);
    for (size_t i = 0U; i < sizeof meeting / sizeof *meeting; ++i) {
        snprintf(command, sizeof command, "\"$R\" %s --geometry '0,0 9x9' 2>err", meeting[i]);
        assert(run_shell(tmp_dir, command) == 2);
        read_text_file(err_path, err, sizeof err);
        assert(strstr(err, "get in each other's way") != NULL);
    }
    for (size_t i = 0U; i < sizeof apart / sizeof *apart; ++i) {
        snprintf(command, sizeof command, "\"$R\" %s --geometry '0,0 9x9' 2>err", apart[i]);
        assert(run_shell(tmp_dir, command) == 2);
        read_text_file(err_path, err, sizeof err);
        assert(strcmp(err, "rotulus: could not connect to Wayland display\n") == 0);
    }
    /* Nothing is created on the way to a refusal. */
    assert(run_shell(tmp_dir, "test ! -e new") == 0);
    assert(run_shell(tmp_dir, "rm -r real link down b.png err rotulus; rmdir \"$PWD\"") == 0);
}

static void test_picture_to_standard_output(void) {
    char tmp_dir[] = "/tmp/rotulus-stdout-XXXXXX";
    assert(mkdtemp(tmp_dir) != NULL);
    char err[1024], err_path[512];
    snprintf(err_path, sizeof err_path, "%s/err", tmp_dir);
    assert(run_shell(tmp_dir, "\"$R\" scroll -o - --format png --geometry '0,0 9x9' 2>err") == 2);
    read_text_file(err_path, err, sizeof err);
    assert(strstr(err, "-o - requires --foreground or --duration") != NULL);
    assert(run_shell(tmp_dir, "test ! -e rotulus") == 0); /* no session was claimed */
    assert(run_shell(tmp_dir, "\"$R\" scroll --foreground -o - --format jxl --geometry '0,0 9x9' 2>err") == 2);
    read_text_file(err_path, err, sizeof err);
    assert(strstr(err, "only supports PNG") != NULL);
    assert(run_shell(tmp_dir, "rm err; rmdir \"$PWD\"") == 0);
}

/* The marker of an earlier capture is gone before the selection opens, and stays gone after a cancel. */
static void test_ready_file_before_capture(void) {
    char tmp_dir[] = "/tmp/rotulus-ready-XXXXXX";
    assert(mkdtemp(tmp_dir) != NULL);
    char path[512];
    snprintf(path, sizeof path, "%s/slurp", tmp_dir);
    write_text_file(path,
                    "#!/bin/sh\ncd \"$XDG_CONFIG_HOME\"; echo ran >ran; test -e ready && echo stale >ran\nexit 1\n");
    assert(chmod(path, 0755) == 0);
    assert(run_shell(tmp_dir, "echo old >ready; PATH=$PWD:$PATH \"$R\" scroll --foreground --ready-file ready -o a.png "
                              "2>/dev/null") == 130);
    assert(run_shell(tmp_dir, "test \"$(cat ran)\" = ran && test ! -e ready && rm ran") == 0);

    /* One that cannot go stops the capture before anybody draws a box. */
    assert(run_shell(tmp_dir, "mkdir ready; PATH=$PWD:$PATH \"$R\" scroll --foreground --ready-file ready -o a.png "
                              "2>err") == 2);
    assert(run_shell(tmp_dir, "grep -q 'could not remove ready file ready' err && test ! -e ran") == 0);
    assert(run_shell(tmp_dir, "\"$R\" status >/dev/null") == 1);
    assert(run_shell(tmp_dir, "rm -r ready slurp err rotulus; rmdir \"$PWD\"") == 0);
}

static void test_session_cli_commands(void) {
    assert(access(rotulus_bin_path(), X_OK) == 0);

    char xdg_tmpl[] = "/tmp/rotulus-sess-cli-XXXXXX";
    assert(mkdtemp(xdg_tmpl) != NULL);
    char rot_dir[512];
    snprintf(rot_dir, sizeof rot_dir, "%s/rotulus", xdg_tmpl);

    char out_buf[1024];
    char err_buf[1024];
    const char *status_argv[] = {"rotulus", "status", NULL};
    const char *finish_argv[] = {"rotulus", "finish", NULL};
    const char *cancel_argv[] = {"rotulus", "cancel", NULL};
    const char *toggle_argv[] = {"rotulus", "scroll", NULL};

    assert(run_rotulus_cli(xdg_tmpl, NULL, status_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 1);
    assert(strcmp(out_buf, "no active scroll capture\n") == 0);
    assert(run_rotulus_cli(xdg_tmpl, NULL, finish_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 1);
    assert(run_rotulus_cli(xdg_tmpl, NULL, cancel_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 1);

    const char *bad_no_sess[] = {"rotulus", "scroll", "--no-session", NULL};
    assert(run_rotulus_cli(xdg_tmpl, NULL, bad_no_sess, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 2);

    fake_session_child fg1 = spawn_fake_session_child(rot_dir, true, "capturing", "100,200 800x600");
    assert(run_rotulus_cli(xdg_tmpl, NULL, status_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    rot_session_info parsed = {0};
    assert(rot_session_parse_json(out_buf, strlen(out_buf), &parsed));
    assert(parsed.pid == fg1.pid && strcmp(parsed.phase, "capturing") == 0);

    const char *fg_conflict[] = {"rotulus", "scroll", "--foreground", "--geometry", "0,0 100x100", NULL};
    assert(run_rotulus_cli(xdg_tmpl, NULL, fg_conflict, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 3);

    assert(run_rotulus_cli(xdg_tmpl, NULL, toggle_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(reap_fake_session_child(&fg1) == SIGUSR1);

    const char *bare[] = {"rotulus", NULL};
    const char *typo[] = {"rotulus", "shor", NULL};
    const char *legacy[] = {"rotulus", "snip", NULL};
    const char *shot[] = {"rotulus", "shot", NULL};
    const char *phases[] = {"selecting", "starting", "capturing", "assembling"};
    for (size_t i = 0; i < sizeof phases / sizeof *phases; i++) {
        fake_session_child child = spawn_fake_session_child(rot_dir, true, phases[i], NULL);
        assert(run_rotulus_cli(xdg_tmpl, xdg_tmpl, typo, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 2);
        assert(strstr(err_buf, "unknown subcommand"));
        assert(run_rotulus_cli(xdg_tmpl, xdg_tmpl, legacy, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 2);
        assert(strstr(err_buf, "slurp not found"));
        assert(run_rotulus_cli(xdg_tmpl, xdg_tmpl, shot, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 2);
        assert(strstr(err_buf, "slurp not found"));
        assert(run_rotulus_cli(xdg_tmpl, xdg_tmpl, bare, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
        assert(!*out_buf && !*err_buf && reap_fake_session_child(&child) == SIGUSR1);
    }

    /* Detached scroll claims session before parent exits and cancels cleanly. */
    char bin_dir[512];
    char slurp_path[640];
    char slurp_pid_path[640];
    snprintf(bin_dir, sizeof bin_dir, "%s/bin", xdg_tmpl);
    snprintf(slurp_path, sizeof slurp_path, "%s/slurp", bin_dir);
    snprintf(slurp_pid_path, sizeof slurp_pid_path, "%s/slurp.pid", xdg_tmpl);
    assert(mkdir(bin_dir, 0700) == 0);
    char slurp_script[1024];
    snprintf(slurp_script, sizeof slurp_script, "#!/bin/sh\necho $$ > '%s'\nexec sleep 30\n", slurp_pid_path);
    write_text_file(slurp_path, slurp_script);
    assert(chmod(slurp_path, 0755) == 0);

    const char *orig_path = getenv("PATH");
    char custom_path[4096];
    snprintf(custom_path, sizeof custom_path, "%s:%s", bin_dir, orig_path != NULL ? orig_path : "/usr/bin:/bin");
    assert(run_rotulus_cli(xdg_tmpl, custom_path, toggle_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(run_rotulus_cli(xdg_tmpl, custom_path, status_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(rot_session_parse_json(out_buf, strlen(out_buf), &parsed) && strcmp(parsed.phase, "selecting") == 0);
    for (int i = 0; i < 100 && !file_exists(slurp_pid_path); ++i) {
        sleep_ms(10);
    }
    assert(run_rotulus_cli(xdg_tmpl, custom_path, cancel_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    int idle_rc = 0;
    for (int i = 0; i < 200; ++i) {
        idle_rc = run_rotulus_cli(xdg_tmpl, custom_path, status_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf);
        if (idle_rc == 1) {
            break;
        }
        sleep_ms(10);
    }
    assert(idle_rc == 1);
    unlink(slurp_pid_path);
    unlink(slurp_path);
    rmdir(bin_dir);
    cleanup_session_dir(rot_dir);
    rmdir(xdg_tmpl);
}

int main(void) {
    test_config_defaults_and_keys();
    test_overlay_parsing_and_geometry();
    test_capture_args();
    test_format_selection_and_cli_args();
    test_exclusive_default_filename_race();
    test_commit_strips_before_picture_and_json();
    test_commit_cancel_preserves_explicit_files();
    test_commit_side_output_failure_keeps_picture();
    test_unmark_cli();
    test_doctor_and_help_cli();
    test_session_json_and_lifecycle();
    test_session_esrch_cleanup();
    test_session_pid_needs_its_record();
    test_named_pipes_never_block();
    test_failed_standard_output();
    test_file_size_limit();
    test_meeting_destinations();
    test_picture_to_standard_output();
    test_ready_file_before_capture();
    test_session_cli_commands();
    puts("test_rotulus: OK");
    return 0;
}
