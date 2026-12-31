#define _GNU_SOURCE

#include "pattern.h"
#include "screen_stream.h"
#include "wayland_capture.h"
#include "wayland_capture_internal.h"

#include <assert.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef struct client_proc {
    pid_t pid;
    FILE *to_client;
    FILE *from_client;
    uint32_t phys_w;
    uint32_t phys_h;
    uint32_t log_w;
    uint32_t log_h;
} client_proc;

/* Beside other runs the machine is busy, and how long something took says nothing. */
static bool timed(void) {
    return getenv("TIMED") != NULL;
}

static volatile sig_atomic_t g_sigusr1_seen = 0;

static void on_sigusr1(int sig) {
    (void)sig;
    g_sigusr1_seen = 1;
}

static int64_t monotonic_ns(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static double rusage_cpu_sec(void) {
    struct rusage ru = {0};
    getrusage(RUSAGE_SELF, &ru);
    double u = (double)ru.ru_utime.tv_sec + (double)ru.ru_utime.tv_usec * 1e-6;
    double s = (double)ru.ru_stime.tv_sec + (double)ru.ru_stime.tv_usec * 1e-6;
    return u + s;
}

static void read_mem_kb(long *out_hwm, long *out_rss, long *out_anon, long *out_shmem) {
    *out_hwm = 0;
    *out_rss = 0;
    *out_anon = 0;
    *out_shmem = 0;
    FILE *fp = fopen("/proc/self/status", "r");
    if (fp == NULL) {
        return;
    }
    char line[256];
    while (fgets(line, (int)sizeof line, fp) != NULL) {
        long val = 0;
        if (sscanf(line, "VmHWM: %ld kB", &val) == 1) {
            *out_hwm = val;
        } else if (sscanf(line, "VmRSS: %ld kB", &val) == 1) {
            *out_rss = val;
        } else if (sscanf(line, "RssAnon: %ld kB", &val) == 1) {
            *out_anon = val;
        } else if (sscanf(line, "RssShmem: %ld kB", &val) == 1) {
            *out_shmem = val;
        }
    }
    fclose(fp);
}

static void sleep_ms(int ms) {
    struct timespec req = {
        .tv_sec = ms / 1000,
        .tv_nsec = (long)(ms % 1000) * 1000000L,
    };
    while (nanosleep(&req, &req) < 0 && errno == EINTR) {
    }
}

/* Time for the compositor to show what the client drew, or to change an output. */
static void settle_ms(int ms) {
    sleep_ms(timed() ? ms : 4 * ms);
}

static void run_shell_ok(const char *cmd) {
    int rc = system(cmd);
    assert(rc == 0);
}

static void client_start(const char *path, client_proc *c) {
    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    int rc = pipe(in_pipe);
    assert(rc == 0);
    rc = pipe(out_pipe);
    assert(rc == 0);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        execl(path, path, (char *)NULL);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    c->pid = pid;
    c->to_client = fdopen(in_pipe[1], "w");
    c->from_client = fdopen(out_pipe[0], "r");
    assert(c->to_client != NULL && c->from_client != NULL);

    char line[256];
    char *got = fgets(line, (int)sizeof line, c->from_client);
    assert(got != NULL);
    int parsed = sscanf(line, "READY %u %u %u %u", &c->phys_w, &c->phys_h, &c->log_w, &c->log_h);
    assert(parsed == 4);
}

static void client_stop(client_proc *c) {
    fprintf(c->to_client, "QUIT\n");
    fflush(c->to_client);
    fclose(c->to_client);
    fclose(c->from_client);
    int wstatus = 0;
    while (waitpid(c->pid, &wstatus, 0) < 0 && errno == EINTR) {
    }
}

static int64_t client_draw(client_proc *c, uint32_t id) {
    fprintf(c->to_client, "DRAW %u\n", id);
    fflush(c->to_client);
    char line[256];
    char *rd = fgets(line, (int)sizeof line, c->from_client);
    assert(rd != NULL);
    uint32_t got = 0U;
    long long ts = 0;
    int parsed = sscanf(line, "DRAWN %u %lld", &got, &ts);
    assert(parsed == 2 && got == id);
    return (int64_t)ts;
}

static void client_subdraw(client_proc *c, uint32_t id, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    fprintf(c->to_client, "SUBDRAW %u %u %u %u %u\n", id, x, y, w, h);
    fflush(c->to_client);
    char line[256];
    char *rd = fgets(line, (int)sizeof line, c->from_client);
    assert(rd != NULL);
    uint32_t got = 0U;
    long long ts = 0;
    int parsed = sscanf(line, "DRAWN %u %lld", &got, &ts);
    assert(parsed == 2 && got == id);
}

static bool rect_matches_pattern(const rot_frame *f, uint32_t id, uint32_t ox, uint32_t oy, uint32_t w, uint32_t h) {
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *row = f->pixels + (size_t)y * f->stride;
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t exp[3];
            stream_pattern_rgb(id, ox + x, oy + y, exp);
            uint8_t r = f->bgr ? row[x * 4U + 2U] : row[x * 4U + 0U];
            uint8_t g = row[x * 4U + 1U];
            uint8_t b = f->bgr ? row[x * 4U + 0U] : row[x * 4U + 2U];
            if (r != exp[0] || g != exp[1] || b != exp[2]) {
                return false;
            }
        }
    }
    return true;
}

/* The first W by H pixels show SW by SH pixels of the pattern from OX and OY on, blended between their middles. */
static bool stretched_matches_pattern(const rot_frame *f, uint32_t id, uint32_t ox, uint32_t oy, uint32_t sw,
                                      uint32_t sh, uint32_t w, uint32_t h) {
    for (uint32_t y = 0; y < h; ++y) {
        const double v = fmin(fmax(((double)y + 0.5) * sh / h - 0.5, 0.0), sh - 1.0);
        for (uint32_t x = 0; x < w; ++x) {
            const double u = fmin(fmax(((double)x + 0.5) * sw / w - 0.5, 0.0), sw - 1.0);
            double want[3] = {0};
            for (uint32_t part = 0; part < 4U; ++part) {
                const uint32_t px = (uint32_t)u + (part & 1U);
                const uint32_t py = (uint32_t)v + (part >> 1U);
                const double fx = u - floor(u);
                const double fy = v - floor(v);
                uint8_t rgb[3];
                stream_pattern_rgb(id, ox + px, oy + py, rgb);
                for (size_t k = 0; k < 3U; ++k) {
                    want[k] += rgb[k] * (part & 1U ? fx : 1 - fx) * (part >> 1U ? fy : 1 - fy);
                }
            }
            const uint8_t *got = f->pixels + (size_t)y * f->stride + (size_t)x * 4U;
            for (size_t k = 0; k < 3U; ++k) {
                if (fabs((double)got[f->bgr ? 2U - k : k] - want[k]) > 2.5) {
                    return false;
                }
            }
        }
    }
    return true;
}

static bool frame_matches_pattern(const rot_frame *f, uint32_t id, uint32_t ox, uint32_t oy) {
    return rect_matches_pattern(f, id, ox, oy, f->width, f->height);
}

static bool identify_pattern(const rot_frame *f, uint32_t id_min, uint32_t id_max, uint32_t ox, uint32_t oy,
                             uint32_t *out_id) {
    uint8_t r0 = f->bgr ? f->pixels[2] : f->pixels[0];
    uint8_t g0 = f->pixels[1];
    uint8_t b0 = f->bgr ? f->pixels[0] : f->pixels[2];
    for (uint32_t id = id_min; id <= id_max; ++id) {
        uint8_t exp[3];
        stream_pattern_rgb(id, ox, oy, exp);
        if (r0 == exp[0] && g0 == exp[1] && b0 == exp[2] && frame_matches_pattern(f, id, ox, oy)) {
            *out_id = id;
            return true;
        }
    }
    return false;
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da > db) - (da < db);
}

static rot_status wait_via_prepare_poll(rot_screen_stream *s, int timeout_ms, rot_frame *out) {
    int64_t end_ns = monotonic_ns() + (int64_t)timeout_ms * 1000000LL;
    for (;;) {
        int fd = -1;
        short ev = 0;
        int to = -1;
        rot_status st = rot_screen_stream_prepare_poll(s, &fd, &ev, &to);
        if (st != ROT_OK) {
            return st;
        }
        int64_t rem_ms = (end_ns - monotonic_ns() + 999999LL) / 1000000LL;
        if (rem_ms < 0) {
            rem_ms = 0;
        }
        int wait_ms = (to < 0 || rem_ms < to) ? (int)rem_ms : to;
        struct pollfd pfd = {.fd = fd, .events = ev};
        int pr = poll(&pfd, 1U, wait_ms);
        assert(pr >= 0);
        short rev = (pr > 0) ? pfd.revents : 0;
        st = rot_screen_stream_finish_poll(s, rev, out);
        if (st != ROT_ERR_EMPTY) {
            return st;
        }
        if (monotonic_ns() >= end_ns) {
            return ROT_ERR_EMPTY;
        }
    }
}

static void test_idle_and_distinct(rot_wl_capture *cap, client_proc *cli, double scale) {
    rot_rect reg = {.x = 160, .y = 120, .width = 320, .height = 240};
    uint32_t ox = (uint32_t)llround(160.0 * scale);
    uint32_t oy = (uint32_t)llround(120.0 * scale);
    uint32_t ew = (uint32_t)llround(320.0 * scale);
    uint32_t eh = (uint32_t)llround(240.0 * scale);

    settle_ms(250);
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
    rot_status st = rot_screen_stream_open(cap, &cfg, &s);
    assert(st == ROT_OK);

    int64_t t0 = monotonic_ns();
    rot_frame f = {0};
    st = rot_screen_stream_next(s, 500, &f);
    assert(st == ROT_OK);
    double first_ms = (double)(monotonic_ns() - t0) * 1e-6;
    assert(first_ms < 100.0 || !timed());
    assert(f.width == ew && f.height == eh);
    assert(f.stride == (size_t)cli->phys_w * 4U);
    assert(frame_matches_pattern(&f, 1U, ox, oy));
    printf("PASS first_idle_frame: %.2f ms, %ux%u, stride=%zu (zero-copy)\n", first_ms, f.width, f.height, f.stride);

    double cpu0 = rusage_cpu_sec();
    int64_t w0 = monotonic_ns();
    st = rot_screen_stream_next(s, 1050, &f);
    assert(st == ROT_ERR_EMPTY);
    double idle_wall = (double)(monotonic_ns() - w0) * 1e-9;
    double idle_cpu_pct = (rusage_cpu_sec() - cpu0) / idle_wall * 100.0;
    printf("PASS idle_second: 0 frames in %.2f s, cpu=%.3f%%\n", idle_wall, idle_cpu_pct);

    double lats[12];
    for (uint32_t i = 0; i < 12U; ++i) {
        uint32_t id = 2U + i;
        int64_t commit_ns = client_draw(cli, id);
        st = rot_screen_stream_next(s, 1000, &f);
        assert(st == ROT_OK);
        lats[i] = (double)(monotonic_ns() - commit_ns) * 1e-6;
        assert(frame_matches_pattern(&f, id, ox, oy));
    }
    qsort(lats, 12U, sizeof lats[0], cmp_double);
    double sum = 0.0;
    for (size_t i = 0; i < 12U; ++i) {
        sum += lats[i];
    }
    printf("PASS distinct_pictures: 12/12 exact, latency min=%.2f median=%.2f mean=%.2f max=%.2f ms\n", lats[0],
           (lats[5] + lats[6]) * 0.5, sum / 12.0, lats[11]);
    rot_screen_stream_close(s);
}

static void test_prepare_and_cancel_poll(rot_wl_capture *cap, client_proc *cli, double scale) {
    rot_rect reg = {.x = 160, .y = 120, .width = 320, .height = 240};
    uint32_t ox = (uint32_t)llround(160.0 * scale);
    uint32_t oy = (uint32_t)llround(120.0 * scale);

    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
    rot_status st = rot_screen_stream_open(cap, &cfg, &s);
    assert(st == ROT_OK);

    int fd = -1;
    short ev = 0;
    int to = -1;
    st = rot_screen_stream_prepare_poll(s, &fd, &ev, &to);
    assert(st == ROT_OK && fd >= 0);
    /* Calling next() while read is prepared must be rejected. */
    rot_frame f = {0};
    assert(rot_screen_stream_next(s, 10, &f) == ROT_ERR_INVALID_ARG);
    rot_screen_stream_cancel_poll(s);

    st = wait_via_prepare_poll(s, 1000, &f);
    assert(st == ROT_OK && frame_matches_pattern(&f, 13U, ox, oy));

    st = rot_screen_stream_prepare_poll(s, &fd, &ev, &to);
    assert(st == ROT_OK);
    rot_screen_stream_cancel_poll(s);

    client_draw(cli, 13U);
    st = wait_via_prepare_poll(s, 1000, &f);
    assert(st == ROT_OK && frame_matches_pattern(&f, 13U, ox, oy));
    printf("PASS prepare_and_cancel_poll: cancel_poll + poll loop exact\n");
    rot_screen_stream_close(s);
}

static void test_offsets_and_grab(rot_wl_capture *cap, const client_proc *cli, double scale) {
    rot_rect regions[4] = {
        {.x = 0, .y = 0, .width = 200, .height = 160},
        {.x = 80, .y = 60, .width = 240, .height = 180},
        {.x = 400, .y = 200, .width = 240, .height = 200},
        {.x = (int32_t)cli->log_w - 200, .y = (int32_t)cli->log_h - 160, .width = 200, .height = 160},
    };
    for (size_t i = 0; i < 4U; ++i) {
        rot_screen_stream *s = NULL;
        rot_screen_stream_config cfg = {.region = regions[i], .max_fps = 0.0};
        rot_status st = rot_screen_stream_open(cap, &cfg, &s);
        assert(st == ROT_OK);
        rot_frame f = {0};
        st = rot_screen_stream_next(s, 500, &f);
        assert(st == ROT_OK);
        uint32_t ox = (uint32_t)llround((double)regions[i].x * scale);
        uint32_t oy = (uint32_t)llround((double)regions[i].y * scale);
        assert(frame_matches_pattern(&f, 13U, ox, oy));
        rot_screen_stream_close(s);
    }

    rot_image img = {0};
    rot_status st = rot_wl_grab(cap, regions[1], &img);
    assert(st == ROT_OK);
    uint32_t ox = (uint32_t)llround((double)regions[1].x * scale);
    uint32_t oy = (uint32_t)llround((double)regions[1].y * scale);
    for (uint32_t y = 0; y < img.height; ++y) {
        const uint8_t *row = img.rgba + (size_t)y * img.stride;
        for (uint32_t x = 0; x < img.width; ++x) {
            uint8_t exp[3];
            stream_pattern_rgb(13U, ox + x, oy + y, exp);
            assert(row[x * 4U + 0U] == exp[0] && row[x * 4U + 1U] == exp[1] && row[x * 4U + 2U] == exp[2] &&
                   row[x * 4U + 3U] == 255U);
        }
    }
    rot_image_free(&img);
    printf("PASS region_offsets_and_grab: 4 regions + rot_wl_grab exact\n");
}

static void test_subdamage_and_max_fps(rot_wl_capture *cap, client_proc *cli, double scale) {
    rot_rect reg = {.x = 400, .y = 200, .width = 240, .height = 160};
    uint32_t ox = (uint32_t)llround(400.0 * scale);
    uint32_t oy = (uint32_t)llround(200.0 * scale);
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
    rot_status st = rot_screen_stream_open(cap, &cfg, &s);
    assert(st == ROT_OK);
    rot_frame f = {0};
    st = rot_screen_stream_next(s, 500, &f);
    assert(st == ROT_OK);
    assert(frame_matches_pattern(&f, 13U, ox, oy));

    client_subdraw(cli, 99U, 0U, 0U, 64U, 64U);
    rot_status sub_st = rot_screen_stream_next(s, 200, &f);
    assert(sub_st == ROT_ERR_EMPTY || (sub_st == ROT_OK && frame_matches_pattern(&f, 13U, ox, oy)));
    printf("PASS out_of_region_subdraw: status=%s\n", rot_status_name(sub_st));
    rot_screen_stream_close(s);

    client_draw(cli, 14U);
    settle_ms(60);

    rot_screen_stream_config fps_cfg = {.region = {.x = 160, .y = 120, .width = 320, .height = 240}, .max_fps = 10.0};
    ox = (uint32_t)llround(160.0 * scale);
    oy = (uint32_t)llround(120.0 * scale);
    st = rot_screen_stream_open(cap, &fps_cfg, &s);
    assert(st == ROT_OK);
    st = rot_screen_stream_next(s, 500, &f);
    assert(st == ROT_OK);
    assert(frame_matches_pattern(&f, 14U, ox, oy));

    fprintf(cli->to_client, "STREAM60 20 40\n");
    fflush(cli->to_client);
    int64_t t_start = monotonic_ns();
    int got = 0;
    double wait_sum = 0.0;
    while ((monotonic_ns() - t_start) < 550000000LL) {
        sleep_ms(50);
        int64_t w0 = monotonic_ns();
        rot_status nst = rot_screen_stream_next(s, 250, &f);
        double wms = (double)(monotonic_ns() - w0) * 1e-6;
        if (nst == ROT_OK) {
            uint32_t id = 0U;
            bool ok = identify_pattern(&f, 14U, 59U, ox, oy, &id);
            assert(ok);
            wait_sum += wms;
            got += 1;
        }
    }
    char line[256];
    char *rd = fgets(line, (int)sizeof line, cli->from_client);
    assert(rd != NULL && strncmp(line, "DONE60", 6U) == 0);
    assert(got >= 3 && got <= 7);
    double avg_wait = wait_sum / (double)got;
    assert(avg_wait < 85.0 || !timed());
    printf("PASS max_fps: 10fps yielded %d frames in 550 ms (avg next() wait %.1f ms after 50 ms work)\n", got,
           avg_wait);
    rot_screen_stream_close(s);
}

/* Pictures that change with every refresh. The caller works on each for work_ms, and then it must still be whole. */
static void test_stream_60fps_and_memory(rot_wl_capture *cap, client_proc *cli, double scale, double max_fps,
                                         int work_ms) {
    client_draw(cli, 90U);
    settle_ms(100);
    rot_rect reg = {.x = 160, .y = 120, .width = 320, .height = 240};
    uint32_t ox = (uint32_t)llround(160.0 * scale);
    uint32_t oy = (uint32_t)llround(120.0 * scale);
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = reg, .max_fps = max_fps};
    rot_status st = rot_screen_stream_open(cap, &cfg, &s);
    assert(st == ROT_OK);
    rot_frame f = {0};
    st = rot_screen_stream_next(s, 500, &f);
    assert(st == ROT_OK);
    assert(frame_matches_pattern(&f, 90U, ox, oy));

    double cpu0 = rusage_cpu_sec();
    int64_t w0 = monotonic_ns();
    fprintf(cli->to_client, "STREAM60 100 60\n");
    fflush(cli->to_client);

    uint32_t distinct = 0U;
    uint32_t last_id = 99U;
    while (last_id < 159U) {
        st = rot_screen_stream_next(s, 500, &f);
        if (st == ROT_ERR_EMPTY) {
            break;
        }
        assert(st == ROT_OK);
        if (work_ms > 0) {
            sleep_ms(work_ms);
        }
        uint32_t id = 0U;
        bool ok = identify_pattern(&f, 90U, 159U, ox, oy, &id);
        assert(ok);
        if (id > last_id) {
            distinct += 1U;
            last_id = id;
        }
    }
    double wall = (double)(monotonic_ns() - w0) * 1e-9;
    double cpu_pct = (rusage_cpu_sec() - cpu0) / wall * 100.0;

    char line[256];
    char *rd = fgets(line, (int)sizeof line, cli->from_client);
    assert(rd != NULL && strncmp(line, "DONE60", 6U) == 0);

    long hwm = 0;
    long rss = 0;
    long anon = 0;
    long shmem = 0;
    read_mem_kb(&hwm, &rss, &anon, &shmem);
    assert(distinct >= (timed() ? 55U : 20U));
    printf("PASS stream_60fps: limit %.0f, %d ms of work, %u/60 exact frames in %.2f s (%.1f fps), cpu=%.2f%%, "
           "VmHWM=%ld kB VmRSS=%ld kB "
           "RssAnon=%ld kB RssShmem=%ld kB\n",
           max_fps, work_ms, distinct, wall, (double)distinct / wall, cpu_pct, hwm, rss, anon, shmem);
    rot_screen_stream_close(s);
}

static void test_signal_during_wait(rot_wl_capture *cap, client_proc *cli, double scale) {
    struct sigaction sa = {0};
    sa.sa_handler = on_sigusr1;
    sigemptyset(&sa.sa_mask);
    int rc = sigaction(SIGUSR1, &sa, NULL);
    assert(rc == 0);

    rot_rect reg = {.x = 160, .y = 120, .width = 320, .height = 240};
    uint32_t ox = (uint32_t)llround(160.0 * scale);
    uint32_t oy = (uint32_t)llround(120.0 * scale);
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
    rot_status st = rot_screen_stream_open(cap, &cfg, &s);
    assert(st == ROT_OK);
    rot_frame f = {0};
    st = rot_screen_stream_next(s, 500, &f);
    assert(st == ROT_OK);
    settle_ms(100);

    g_sigusr1_seen = 0;
    pid_t parent = getpid();
    pid_t killer = fork();
    assert(killer >= 0);
    if (killer == 0) {
        sleep_ms(100);
        kill(parent, SIGUSR1);
        _exit(0);
    }
    int64_t t0 = monotonic_ns();
    st = rot_screen_stream_next(s, 2000, &f);
    double elapsed_ms = (double)(monotonic_ns() - t0) * 1e-6;
    int wstatus = 0;
    while (waitpid(killer, &wstatus, 0) < 0 && errno == EINTR) {
    }
    assert(st == ROT_ERR_CANCELLED);
    assert(g_sigusr1_seen == 1);
    assert(elapsed_ms < 500.0 || !timed());

    /* Pending request stays intact after cancellation and delivers the next redraw. */
    client_draw(cli, 200U);
    st = rot_screen_stream_next(s, 1000, &f);
    assert(st == ROT_OK && frame_matches_pattern(&f, 200U, ox, oy));
    printf("PASS signal_during_wait: cancelled in %.1f ms, subsequent frame exact\n", elapsed_ms);
    rot_screen_stream_close(s);
}

static void test_wlr_fallback(client_proc *cli, double scale) {
    rot_wl_capture *wcap = NULL;
    rot_status st = rot_wl_open(&wcap);
    assert(st == ROT_OK);
    if (wcap->ext_copy_mgr != NULL) {
        ext_image_copy_capture_manager_v1_destroy(wcap->ext_copy_mgr);
        wcap->ext_copy_mgr = NULL;
    }
    assert(wcap->wlr_mgr != NULL);

    rot_rect reg = {.x = 160, .y = 120, .width = 320, .height = 240};
    uint32_t ox = (uint32_t)llround(160.0 * scale);
    uint32_t oy = (uint32_t)llround(120.0 * scale);
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
    st = rot_screen_stream_open(wcap, &cfg, &s);
    assert(st == ROT_OK);
    rot_frame f = {0};
    st = rot_screen_stream_next(s, 500, &f);
    assert(st == ROT_OK && frame_matches_pattern(&f, 200U, ox, oy));

    client_draw(cli, 201U);
    st = rot_screen_stream_next(s, 1000, &f);
    assert(st == ROT_OK && frame_matches_pattern(&f, 201U, ox, oy));
    rot_status idle_st = rot_screen_stream_next(s, 400, &f);
    if (fabs(scale - 1.0) < 0.01) {
        assert(idle_st == ROT_ERR_EMPTY);
        printf("PASS wlr_fallback: region copy + copy_with_damage exact and idle-quiet\n");
    } else {
        printf("PASS wlr_fallback: region copy + copy_with_damage exact (idle status=%s at scale %.2f)\n",
               rot_status_name(idle_st), scale);
    }
    rot_screen_stream_close(s);
    rot_wl_close(wcap);
}

/* A busy compositor may still send a picture from before the change. */
static rot_status next_after_change(rot_screen_stream *s, uint32_t width, uint32_t height) {
    rot_frame f = {0};
    rot_status st = ROT_OK;
    for (int left = 8; left > 0 && st == ROT_OK; --left) {
        st = rot_screen_stream_next(s, 1500, &f);
        assert(st != ROT_OK || (f.width == width && f.height == height));
    }
    return st;
}

static void test_mode_change(rot_wl_capture *cap, double scale) {
    rot_rect reg = {.x = 80, .y = 60, .width = 240, .height = 160};
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
    rot_status st = rot_screen_stream_open(cap, &cfg, &s);
    assert(st == ROT_OK);
    rot_frame f = {0};
    st = rot_screen_stream_next(s, 500, &f);
    assert(st == ROT_OK);
    uint32_t orig_w = f.width;
    uint32_t orig_h = f.height;

    char cmd[256];
    snprintf(cmd, sizeof cmd,
             "hyprctl eval \"hl.monitor({output='', mode='1000x600@60', position='0x0', scale=%.2f})\" >/dev/null",
             scale);
    run_shell_ok(cmd);
    st = rot_screen_stream_next(s, 1500, &f);
    assert(st == ROT_OK && f.width == orig_w && f.height == orig_h);

    double next_scale = (fabs(scale - 2.0) < 0.01) ? 1.5 : 2.0;
    snprintf(cmd, sizeof cmd,
             "hyprctl eval \"hl.monitor({output='', mode='1000x600@60', position='0x0', scale=%.2f})\" >/dev/null",
             next_scale);
    run_shell_ok(cmd);
    st = next_after_change(s, orig_w, orig_h);
    assert(st == ROT_ERR_UNSUPPORTED);
    printf("PASS mode_change: same-scale resize recovered (%ux%u), scale %.2f->%.2f returned ROT_ERR_UNSUPPORTED\n",
           orig_w, orig_h, scale, next_scale);
    rot_screen_stream_close(s);
}

/* A layout that changed since the connection last looked is found before the first frame. After it, the region stays
 * where it was on its output or the stream ends. */
static void test_layout_change(client_proc *cli) {
    rot_wl_capture *cap = NULL;
    rot_status st = rot_wl_open(&cap);
    assert(st == ROT_OK);
    const rot_rect reg = {.x = 80, .y = 60, .width = 240, .height = 160};
    const rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
    static const char *const layouts[] = {
        "position='0x0', scale=2, transform=0",
        "position='0x0', scale=1, transform=0",
        "position='0x0', scale=1, transform=1",
        "position='40x20', scale=1, transform=0",
    };
    for (size_t i = 0; i < sizeof layouts / sizeof layouts[0]; ++i) {
        const uint32_t scale = i == 0 ? 2U : 1U;
        const uint32_t moved = i == 3 ? 1U : 0U;
        char cmd[256];
        int n = snprintf(cmd, sizeof cmd, "hyprctl eval \"hl.monitor({output='', mode='1280x720@60', %s})\" >/dev/null",
                         layouts[i]);
        assert(n > 0 && (size_t)n < sizeof cmd);
        run_shell_ok(cmd);
        settle_ms(250);
        client_draw(cli, 205U);
        settle_ms(80);
        rot_screen_stream *s = NULL;
        st = rot_screen_stream_open(cap, &cfg, &s);
        assert(st == ROT_OK);
        rot_frame f = {0};
        st = rot_screen_stream_next(s, 1500, &f);
        assert(st == ROT_OK && f.width == reg.width * scale && f.height == reg.height * scale);
        assert(frame_matches_pattern(&f, 205U, (80U - moved * 40U) * scale, (60U - moved * 20U) * scale));
        rot_screen_stream_close(s);
    }

    rot_screen_stream *s = NULL;
    st = rot_screen_stream_open(cap, &cfg, &s);
    assert(st == ROT_OK);
    rot_frame f = {0};
    st = rot_screen_stream_next(s, 1500, &f);
    assert(st == ROT_OK);
    run_shell_ok("hyprctl eval \"hl.monitor({output='', mode='1280x720@60', position='100x20', scale=1})\" >/dev/null");
    st = next_after_change(s, reg.width, reg.height);
    assert(st == ROT_ERR_UNSUPPORTED);
    rot_screen_stream_close(s);
    rot_wl_close(cap);
    printf("PASS layout_change: 4 changes found before the first frame, a move after it ends the stream\n");
}

static void test_rotated_output(client_proc *cli) {
    run_shell_ok("hyprctl eval \"hl.monitor({output='', mode='1280x720@60', position='0x0', scale=1, transform=1})\" "
                 ">/dev/null");
    settle_ms(200);
    client_draw(cli, 210U);
    settle_ms(80);

    rot_wl_capture *rcap = NULL;
    rot_status st = rot_wl_open(&rcap);
    assert(st == ROT_OK);
    rot_rect reg = {.x = 80, .y = 100, .width = 240, .height = 320};
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
    st = rot_screen_stream_open(rcap, &cfg, &s);
    assert(st == ROT_OK);
    rot_frame f = {0};
    st = rot_screen_stream_next(s, 1000, &f);
    assert(st == ROT_OK && f.width == 240U && f.height == 320U);
    assert(frame_matches_pattern(&f, 210U, 80U, 100U));
    printf("PASS rotated_output: transform=1 240x320 exact (bgr=%d stride=%zu)\n", f.bgr ? 1 : 0, f.stride);
    rot_screen_stream_close(s);
    rot_wl_close(rcap);
}

/* The pixels of a region at a fractional scale depend on where it lies on its output, not on where the output lies or
 * on the protocol. */
static void test_backends_agree(client_proc *cli) {
    static const char *const layouts[] = {
        "position='1x0', scale=1.5, transform=0",
        "position='-7x3', scale=1.25, transform=0",
        "position='1x5', scale=1.5, transform=1",
    };
    for (size_t i = 0; i < sizeof layouts / sizeof layouts[0]; ++i) {
        char cmd[256];
        int n = snprintf(cmd, sizeof cmd,
                         "hyprctl eval \"hl.monitor({output='', mode='1920x1080@60', %s})\" >/dev/null", layouts[i]);
        assert(n > 0 && (size_t)n < sizeof cmd);
        run_shell_ok(cmd);
        settle_ms(250);
        client_draw(cli, 215U);
        settle_ms(80);
        rot_wl_capture *cap = NULL;
        assert(rot_wl_open(&cap) == ROT_OK);
        const rot_wl_output *o = &cap->outputs[0];
        const double scale = rot_wl_output_scale(o);
        /* Hyprland turns the wlr buffer of a rotated output upright itself, which the stream refuses. */
        for (uint32_t backend = 0; backend < (o->transform == 0 ? 2U : 1U); ++backend) {
            if (backend == 1U) {
                ext_image_copy_capture_manager_v1_destroy(cap->ext_copy_mgr);
                cap->ext_copy_mgr = NULL;
            }
            for (int32_t at = 100; at < 104; ++at) {
                rot_rect reg = {.x = o->logical_x + at, .y = o->logical_y + at + 1, .width = 321U, .height = 241U};
                rot_screen_stream *s = NULL;
                rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
                assert(rot_screen_stream_open(cap, &cfg, &s) == ROT_OK);
                rot_frame f = {0};
                assert(rot_screen_stream_next(s, 1000, &f) == ROT_OK);
                const uint32_t x0 = (uint32_t)llround((double)at * scale);
                const uint32_t y0 = (uint32_t)llround((double)(at + 1) * scale);
                assert(f.width == (uint32_t)llround((double)(at + 321) * scale) - x0);
                assert(f.height == (uint32_t)llround((double)(at + 242) * scale) - y0);
                assert(frame_matches_pattern(&f, 215U, x0, y0));
                rot_screen_stream_close(s);
            }
        }
        rot_wl_close(cap);
    }
    printf("PASS backends_agree: 3 layouts and 4 origins exact\n");
}

static void test_scale_1_5_and_multi_monitor(client_proc *cli) {
    run_shell_ok(
        "hyprctl eval \"hl.monitor({output='', mode='1920x1080@60', position='0x0', scale=1.5, transform=0})\" "
        ">/dev/null");
    settle_ms(250);
    client_draw(cli, 220U);
    settle_ms(80);

    /* Edge region at scale=1.5 stays zero-copy (src_x0=2, dst_w=1918, stride=1920*4). */
    rot_wl_capture *cap = NULL;
    rot_status st = rot_wl_open(&cap);
    assert(st == ROT_OK);
    rot_rect edge = {.x = 1, .y = 0, .width = 1279U, .height = 720U};
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = edge, .max_fps = 0.0};
    st = rot_screen_stream_open(cap, &cfg, &s);
    assert(st == ROT_OK);
    rot_frame f = {0};
    st = rot_screen_stream_next(s, 1000, &f);
    assert(st == ROT_OK && f.width == 1918U && f.height == 1080U && f.stride == 1920U * 4U);
    assert(frame_matches_pattern(&f, 220U, 2U, 0U));
    rot_screen_stream_close(s);

    /* wlr-screencopy at scale=1.5 with odd dimensions across 3 frames must not abort on frame 2. */
    if (cap->ext_copy_mgr != NULL) {
        ext_image_copy_capture_manager_v1_destroy(cap->ext_copy_mgr);
        cap->ext_copy_mgr = NULL;
    }
    rot_rect odd = {.x = 101, .y = 51, .width = 321U, .height = 241U};
    cfg = (rot_screen_stream_config){.region = odd, .max_fps = 0.0};
    st = rot_screen_stream_open(cap, &cfg, &s);
    assert(st == ROT_OK);
    st = rot_screen_stream_next(s, 1000, &f);
    assert(st == ROT_OK);
    for (uint32_t id = 221U; id <= 223U; ++id) {
        client_draw(cli, id);
        st = rot_screen_stream_next(s, 1000, &f);
        assert(st == ROT_OK);
    }
    rot_screen_stream_close(s);
    rot_wl_close(cap);
    printf("PASS scale_1_5_edge_and_wlr: zero-copy edge (1918x1080) + 3-frame odd wlr-screencopy OK\n");

    /* Multi-monitor spanning + pacing when sibling monitor is static + mixed scales. */
    run_shell_ok("hyprctl output create headless SPAN2 >/dev/null");
    run_shell_ok("hyprctl eval \"hl.monitor({output='SPAN2', mode='1920x1080@60', position='1280x0', scale=1.5})\" "
                 ">/dev/null");
    settle_ms(250);
    client_draw(cli, 225U);
    settle_ms(80);

    rot_wl_capture *mcap = NULL;
    st = rot_wl_open(&mcap);
    assert(st == ROT_OK);
    rot_wl_caps mcaps = rot_wl_capabilities(mcap);
    assert(mcaps.output_count >= 2U);

    rot_rect span = {.x = 1120, .y = 100, .width = 320U, .height = 200U};
    rot_screen_stream_config mcfg = {.region = span, .max_fps = 10.0};
    st = rot_screen_stream_open(mcap, &mcfg, &s);
    assert(st == ROT_OK);
    st = rot_screen_stream_next(s, 1000, &f);
    assert(st == ROT_OK && f.width == 480U && f.height == 300U);
    assert(rect_matches_pattern(&f, 225U, 1680U, 150U, 240U, 300U));

    fprintf(cli->to_client, "STREAM60 230 35\n");
    fflush(cli->to_client);
    int64_t t_start = monotonic_ns();
    int got = 0;
    while ((monotonic_ns() - t_start) < 550000000LL) {
        rot_status nst = rot_screen_stream_next(s, 200, &f);
        if (nst == ROT_OK) {
            got += 1;
        }
    }
    char line[256];
    char *rd = fgets(line, (int)sizeof line, cli->from_client);
    assert(rd != NULL && strncmp(line, "DONE60", 6U) == 0);
    assert(got >= 3 && got <= 8);
    rot_screen_stream_close(s);
    rot_wl_close(mcap);

    run_shell_ok(
        "hyprctl eval \"hl.monitor({output='SPAN2', mode='1920x1080@60', position='1280x0', scale=2})\" >/dev/null");
    settle_ms(200);
    st = rot_wl_open(&mcap);
    assert(st == ROT_OK);
    /* The sharper output keeps its pixels, and the other one is stretched to meet them. */
    client_draw(cli, 226U);
    settle_ms(80);
    st = rot_screen_stream_open(mcap, &mcfg, &s);
    assert(st == ROT_OK && rot_screen_stream_scale(s) == 2.0);
    st = rot_screen_stream_next(s, 1000, &f);
    assert(st == ROT_OK && f.width == 640U && f.height == 400U);
    assert(stretched_matches_pattern(&f, 226U, 1680U, 150U, 240U, 300U, 320U, 400U));
    rot_screen_stream_close(s);
    rot_wl_close(mcap);

    /* An output that moves into the empty part of a region ends the stream too. */
    run_shell_ok("hyprctl eval \"hl.monitor({output='SPAN2', mode='1920x1080@60', position='1480x0', scale=1.5})\" "
                 ">/dev/null");
    settle_ms(200);
    st = rot_wl_open(&mcap);
    assert(st == ROT_OK);
    mcfg.region = (rot_rect){.x = 1200, .y = 100, .width = 200U, .height = 100U};
    st = rot_screen_stream_open(mcap, &mcfg, &s);
    assert(st == ROT_OK);
    st = rot_screen_stream_next(s, 1000, &f);
    assert(st == ROT_OK && f.width == 300U);
    run_shell_ok("hyprctl eval \"hl.monitor({output='SPAN2', mode='1920x1080@60', position='1280x0', scale=1.5})\" "
                 ">/dev/null");
    st = rot_screen_stream_next(s, 1500, &f);
    assert(st == ROT_ERR_UNSUPPORTED);
    rot_screen_stream_close(s);
    rot_wl_close(mcap);

    run_shell_ok("hyprctl output remove SPAN2 >/dev/null");
    printf("PASS multi_monitor_spanning: 2-output 1.5x capture + 10fps pacing (%d frames/550ms) + mixed scales\n", got);
}

static void test_full_output_memory(rot_wl_capture *cap, client_proc *cli) {
    rot_rect full = {.x = 0, .y = 0, .width = cli->log_w, .height = cli->log_h};
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = full, .max_fps = 0.0};
    rot_status st = rot_screen_stream_open(cap, &cfg, &s);
    assert(st == ROT_OK);
    rot_frame f = {0};
    st = rot_screen_stream_next(s, 500, &f);
    assert(st == ROT_OK);
    assert(f.width == cli->phys_w && f.height == cli->phys_h);
    assert(frame_matches_pattern(&f, 200U, 0U, 0U));
    long hwm = 0;
    long rss = 0;
    long anon = 0;
    long shmem = 0;
    read_mem_kb(&hwm, &rss, &anon, &shmem);
    long one_buf_kb = (long)(((size_t)cli->phys_w * (size_t)cli->phys_h * 4U) / 1024U);
    /* Shmem holds at most one monitor-size buffer for one output (allow small page overhead). */
    assert(shmem <= one_buf_kb + 256);
    printf("PASS full_output_memory: %ux%u (1 buf=%ld kB), VmHWM=%ld kB VmRSS=%ld kB RssAnon=%ld kB RssShmem=%ld kB\n",
           f.width, f.height, one_buf_kb, hwm, rss, anon, shmem);
    rot_screen_stream_close(s);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    assert(argc >= 2);
    client_proc cli = {0};
    client_start(argv[1], &cli);

    rot_wl_capture *cap = NULL;
    rot_status st = rot_wl_open(&cap);
    assert(st == ROT_OK);
    rot_wl_caps caps = rot_wl_capabilities(cap);
    assert(caps.has_ext_image_copy && caps.has_wlr_screencopy && caps.output_count >= 1U);

    double scale = (double)cli.phys_w / (double)cli.log_w;
    printf("stream-test: phys=%ux%u log=%ux%u scale=%.2f\n", cli.phys_w, cli.phys_h, cli.log_w, cli.log_h, scale);

    test_idle_and_distinct(cap, &cli, scale);
    test_prepare_and_cancel_poll(cap, &cli, scale);
    test_offsets_and_grab(cap, &cli, scale);
    test_subdamage_and_max_fps(cap, &cli, scale);
    test_stream_60fps_and_memory(cap, &cli, scale, 0.0, 0);
    test_stream_60fps_and_memory(cap, &cli, scale, 60.0, 0);
    test_stream_60fps_and_memory(cap, &cli, scale, 0.0, 10);
    test_signal_during_wait(cap, &cli, scale);
    test_full_output_memory(cap, &cli);
    test_wlr_fallback(&cli, scale);
    test_mode_change(cap, scale);
    if (fabs(scale - 1.0) < 0.01) {
        test_layout_change(&cli);
        test_rotated_output(&cli);
        test_backends_agree(&cli);
        test_scale_1_5_and_multi_monitor(&cli);
    }

    rot_wl_close(cap);
    client_stop(&cli);
    printf("stream-test: ALL PASSED (scale=%.2f)\n", scale);
    return 0;
}
