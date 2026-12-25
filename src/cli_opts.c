#define _POSIX_C_SOURCE 200809L

#include "cli_opts.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cli_signals.h"

void rot_cli_print_usage(void) {
    puts("usage: rotulus <shot|scroll|finish|cancel|status|unmark|doctor> [options]\n"
         "  rotulus unmark IMAGE -o OUT  strip break bars from a lossless capture\n"
         "  --config PATH                configuration file path\n"
         "  --geometry \"X,Y WxH\"         logical Wayland region\n"
         "  -o, --output PATH            output image path or '-' for PNG stdout\n"
         "  --format auto|png|jxl        output image format (default auto)\n"
         "  --strips-dir DIR             write blank-row-cut PNG strips into DIR\n"
         "  --strip-max-height PX        maximum strip height (>= 64, default 2400)\n"
         "  --result-json FILE           write rotulus/capture-1 JSON atomically\n"
         "  --ready-file FILE            create FILE when initial frame is captured\n"
         "  --foreground                 run scroll synchronously (SIGUSR1 finish, SIGTERM cancel)\n"
         "  --duration SEC               capture scroll for fixed duration\n"
         "  --fps N                      upper frame-rate limit (default 60; 0 for every redraw)\n"
         "  --marks / --no-marks         include or omit break bars between parts (default on)\n"
         "  --no-session                 skip global session tracking (--foreground or --duration)\n"
         "  --overlay / --no-overlay     enable or disable the capture border overlay\n"
         "  --overlay-color HEX          border colour (#RRGGBB or #RRGGBBAA)\n"
         "  --overlay-width PX           border width in pixels (1..64)\n"
         "  --json                       print rotulus/capture-1 JSON to stdout");
}

bool rot_cli_parse_geometry(const char *s, rot_rect *out) {
    if (s == NULL || out == NULL) {
        return false;
    }
    int32_t x = 0;
    int32_t y = 0;
    uint32_t w = 0U;
    uint32_t h = 0U;
    char trail = '\0';
    if (sscanf(s, "%d,%d %ux%u %c", &x, &y, &w, &h, &trail) != 4 || w == 0U || h == 0U) {
        return false;
    }
    *out = (rot_rect){.x = x, .y = y, .width = w, .height = h};
    return true;
}

bool rot_cli_parse_format(const char *s, rot_image_format *out) {
    if (s == NULL || out == NULL) {
        return false;
    }
    if (strcmp(s, "auto") == 0) {
        *out = ROT_FMT_AUTO;
        return true;
    }
    if (strcmp(s, "png") == 0) {
        *out = ROT_FMT_PNG;
        return true;
    }
    if (strcmp(s, "jxl") == 0) {
        *out = ROT_FMT_JXL;
        return true;
    }
    return false;
}

static bool parse_double_strict(const char *s, double *out) {
    if (s == NULL || s[0] == '\0') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    double v = strtod(s, &end);
    if (errno != 0 || end == s || *end != '\0' || !isfinite(v)) {
        return false;
    }
    *out = v;
    return true;
}

static bool parse_u32_min(const char *s, uint32_t min_val, uint32_t *out) {
    if (s == NULL || s[0] == '\0') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < (long)min_val || v > (long)UINT32_MAX) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static bool is_legacy_value_flag(const char *a) {
    return strcmp(a, "--copy") == 0 || strcmp(a, "--storage") == 0 || strcmp(a, "--memory-limit-mib") == 0 ||
           strcmp(a, "--polarity") == 0 || strcmp(a, "--confidence") == 0 || strcmp(a, "--min-shift") == 0;
}

static int parse_value_option(const char *a, const char *val, rot_cli_opts *opts) {
    if (strcmp(a, "--config") == 0) {
        opts->config_path = val;
    } else if (strcmp(a, "--geometry") == 0) {
        opts->geometry = val;
    } else if (strcmp(a, "-o") == 0 || strcmp(a, "--output") == 0) {
        opts->output = val;
    } else if (strcmp(a, "--format") == 0) {
        rot_image_format check = ROT_FMT_AUTO;
        if (!rot_cli_parse_format(val, &check)) {
            fprintf(stderr, "rotulus: invalid --format: %s (expected auto, png, or jxl)\n", val);
            return 2;
        }
        opts->format_str = val;
    } else if (strcmp(a, "--strips-dir") == 0) {
        opts->strips_dir = val;
    } else if (strcmp(a, "--strip-max-height") == 0) {
        if (!parse_u32_min(val, 64U, &opts->strip_max_height)) {
            fprintf(stderr, "rotulus: --strip-max-height must be at least 64 pixels\n");
            return 2;
        }
    } else if (strcmp(a, "--result-json") == 0) {
        opts->result_json = val;
    } else if (strcmp(a, "--ready-file") == 0) {
        opts->ready_file = val;
    } else if (strcmp(a, "--duration") == 0) {
        if (!parse_double_strict(val, &opts->duration) || opts->duration <= 0.0) {
            fprintf(stderr, "rotulus: invalid --duration: %s\n", val);
            return 2;
        }
        opts->has_duration = true;
    } else if (strcmp(a, "--fps") == 0) {
        if (!parse_double_strict(val, &opts->fps) || opts->fps < 0.0) {
            fprintf(stderr, "rotulus: invalid --fps: %s\n", val);
            return 2;
        }
        opts->fps_set = true;
    } else if (strcmp(a, "--overlay-color") == 0 || strcmp(a, "--overlay-colour") == 0) {
        opts->overlay_color_str = val;
    } else if (strcmp(a, "--overlay-width") == 0) {
        opts->overlay_width_str = val;
    }
    return 0;
}

static bool option_takes_value(const char *a) {
    return strcmp(a, "--config") == 0 || strcmp(a, "--geometry") == 0 || strcmp(a, "-o") == 0 ||
           strcmp(a, "--output") == 0 || strcmp(a, "--format") == 0 || strcmp(a, "--strips-dir") == 0 ||
           strcmp(a, "--strip-max-height") == 0 || strcmp(a, "--result-json") == 0 || strcmp(a, "--ready-file") == 0 ||
           strcmp(a, "--duration") == 0 || strcmp(a, "--fps") == 0 || strcmp(a, "--overlay-color") == 0 ||
           strcmp(a, "--overlay-colour") == 0 || strcmp(a, "--overlay-width") == 0 || is_legacy_value_flag(a);
}

static bool parse_bool_option(const char *a, rot_cli_opts *opts) {
    if (strcmp(a, "--foreground") == 0) {
        opts->foreground = true;
    } else if (strcmp(a, "--no-session") == 0) {
        opts->no_session = true;
    } else if (strcmp(a, "--json") == 0) {
        opts->print_json = true;
    } else if (strcmp(a, "--notify") == 0) {
        opts->notify_set = true;
        opts->notify = true;
    } else if (strcmp(a, "--no-notify") == 0) {
        opts->notify_set = true;
        opts->notify = false;
    } else if (strcmp(a, "--overlay") == 0) {
        opts->overlay_set = true;
        opts->overlay = true;
    } else if (strcmp(a, "--no-overlay") == 0) {
        opts->overlay_set = true;
        opts->overlay = false;
    } else if (strcmp(a, "--marks") == 0) {
        opts->marks_set = true;
        opts->marks = true;
    } else if (strcmp(a, "--no-marks") == 0) {
        opts->marks_set = true;
        opts->marks = false;
    } else if (strcmp(a, "--mask-cursor") == 0 || strcmp(a, "--no-mask-cursor") == 0) {
        return true;
    } else {
        return false;
    }
    return true;
}

int rot_cli_parse_args(int argc, char **argv, rot_cli_opts *out) {
    if (out == NULL) {
        return 2;
    }
    rot_cli_opts opts = {.strip_max_height = 2400U};
    if (argc < 2) {
        opts.help = true;
        *out = opts;
        return 2;
    }
    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        opts.help = true;
        *out = opts;
        return 0;
    }
    opts.cmd = argv[1];

    for (int i = 2; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            opts.help = true;
            *out = opts;
            return 0;
        }
        if (option_takes_value(a)) {
            if (i + 1 >= argc) {
                fprintf(stderr, "rotulus: %s requires an argument\n", a);
                return 2;
            }
            const char *val = argv[++i];
            if (!is_legacy_value_flag(a) && parse_value_option(a, val, &opts) != 0) {
                return 2;
            }
            continue;
        }
        if (parse_bool_option(a, &opts)) {
            continue;
        }
        if (a[0] != '-' && opts.positional == NULL) {
            opts.positional = a;
            continue;
        }
        fprintf(stderr, "rotulus: unknown argument: %s\n", a);
        return 2;
    }

    if (opts.foreground && opts.has_duration) {
        fprintf(stderr, "rotulus: --foreground and --duration cannot be used together\n");
        return 2;
    }
    if (opts.output != NULL && strcmp(opts.output, "-") == 0 && opts.print_json) {
        fprintf(stderr, "rotulus: --json cannot share standard output with the image\n");
        return 2;
    }
    *out = opts;
    return 0;
}

bool rot_cli_resolve_slurp(char *buf, size_t cap, rot_rect *out) {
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
        if (rot_sig_cancel_requested() || rot_sig_finish_requested()) {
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
        buf[--total] = '\0';
    }
    return rot_cli_parse_geometry(buf, out);
}

bool rot_cli_mkdir_p(const char *dir) {
    if (dir == NULL || dir[0] == '\0') {
        return false;
    }
    char tmp[4096];
    int n = snprintf(tmp, sizeof tmp, "%s", dir);
    if (n <= 0 || (size_t)n >= sizeof tmp) {
        return false;
    }
    for (char *p = tmp + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                return false;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        return false;
    }
    struct stat st = {0};
    return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
}

bool rot_cli_ensure_parent_dir(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return false;
    }
    char copy[4096];
    int n = snprintf(copy, sizeof copy, "%s", path);
    if (n <= 0 || (size_t)n >= sizeof copy) {
        return false;
    }
    char *slash = strrchr(copy, '/');
    if (slash == NULL || slash == copy) {
        return true;
    }
    *slash = '\0';
    return rot_cli_mkdir_p(copy);
}

bool rot_cli_resolve_cache_dir(char *buf, size_t cap) {
    if (buf == NULL || cap == 0U) {
        return false;
    }
    const char *xdg = getenv("XDG_CACHE_HOME");
    int n = 0;
    if (xdg != NULL && xdg[0] != '\0') {
        n = snprintf(buf, cap, "%s/rotulus", xdg);
    } else {
        const char *home = getenv("HOME");
        if (home == NULL || home[0] == '\0') {
            return false;
        }
        n = snprintf(buf, cap, "%s/.cache/rotulus", home);
    }
    return n > 0 && (size_t)n < cap;
}
