#define _GNU_SOURCE

#include "pattern.h"
#include "screen_stream.h"
#include "wayland_capture.h"
#include "wayland_capture_internal.h"

#include <assert.h>
#include <errno.h>
#include <math.h>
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

static void client_start(const char *path, client_proc *c) {
    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    assert(pipe(in_pipe) == 0);
    assert(pipe(out_pipe) == 0);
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
    assert(fgets(line, (int)sizeof line, c->from_client) != NULL);
    assert(sscanf(line, "READY %u %u %u %u", &c->phys_w, &c->phys_h, &c->log_w, &c->log_h) == 4);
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
    assert(fgets(line, (int)sizeof line, c->from_client) != NULL);
    uint32_t got = 0U;
    long long ts = 0;
    assert(sscanf(line, "DRAWN %u %lld", &got, &ts) == 2 && got == id);
    return (int64_t)ts;
}

static void client_subdraw(client_proc *c, uint32_t id, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    fprintf(c->to_client, "SUBDRAW %u %u %u %u %u\n", id, x, y, w, h);
    fflush(c->to_client);
    char line[256];
    assert(fgets(line, (int)sizeof line, c->from_client) != NULL);
    uint32_t got = 0U;
    long long ts = 0;
    assert(sscanf(line, "DRAWN %u %lld", &got, &ts) == 2 && got == id);
}

static bool frame_matches_pattern(const rot_frame *f, uint32_t id, uint32_t ox, uint32_t oy) {
    for (uint32_t y = 0; y < f->height; ++y) {
        const uint8_t *row = f->pixels + (size_t)y * f->stride;
        for (uint32_t x = 0; x < f->width; ++x) {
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

static void test_idle_and_distinct(rot_wl_capture *cap, client_proc *cli, double scale) {
    rot_rect reg = {.x = 160, .y = 120, .width = 320, .height = 240};
    uint32_t ox = (uint32_t)llround(160.0 * scale);
    uint32_t oy = (uint32_t)llround(120.0 * scale);
    uint32_t ew = (uint32_t)llround(320.0 * scale);
    uint32_t eh = (uint32_t)llround(240.0 * scale);

    sleep_ms(250);
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
    assert(rot_screen_stream_open(cap, &cfg, &s) == ROT_OK);

    int64_t t0 = monotonic_ns();
    rot_frame f = {0};
    assert(rot_screen_stream_next(s, 500, &f) == ROT_OK);
    double first_ms = (double)(monotonic_ns() - t0) * 1e-6;
    assert(first_ms < 100.0);
    assert(f.width == ew && f.height == eh);
    assert(f.stride == (size_t)cli->phys_w * 4U);
    assert(frame_matches_pattern(&f, 1U, ox, oy));
    printf("PASS first_idle_frame: %.2f ms, %ux%u, stride=%zu (zero-copy)\n", first_ms, f.width, f.height, f.stride);

    double cpu0 = rusage_cpu_sec();
    int64_t w0 = monotonic_ns();
    assert(rot_screen_stream_next(s, 1050, &f) == ROT_ERR_EMPTY);
    double idle_wall = (double)(monotonic_ns() - w0) * 1e-9;
    double idle_cpu_pct = (rusage_cpu_sec() - cpu0) / idle_wall * 100.0;
    printf("PASS idle_second: 0 frames in %.2f s, cpu=%.3f%%\n", idle_wall, idle_cpu_pct);

    double lats[12];
    for (uint32_t i = 0; i < 12U; ++i) {
        uint32_t id = 2U + i;
        int64_t commit_ns = client_draw(cli, id);
        assert(rot_screen_stream_next(s, 1000, &f) == ROT_OK);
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
        assert(rot_screen_stream_open(cap, &cfg, &s) == ROT_OK);
        rot_frame f = {0};
        assert(rot_screen_stream_next(s, 500, &f) == ROT_OK);
        uint32_t ox = (uint32_t)llround((double)regions[i].x * scale);
        uint32_t oy = (uint32_t)llround((double)regions[i].y * scale);
        assert(frame_matches_pattern(&f, 13U, ox, oy));
        rot_screen_stream_close(s);
    }

    rot_image img = {0};
    assert(rot_wl_grab(cap, regions[1], &img) == ROT_OK);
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
    assert(rot_screen_stream_open(cap, &cfg, &s) == ROT_OK);
    rot_frame f = {0};
    assert(rot_screen_stream_next(s, 500, &f) == ROT_OK);
    assert(frame_matches_pattern(&f, 13U, ox, oy));

    client_subdraw(cli, 99U, 0U, 0U, 64U, 64U);
    rot_status sub_st = rot_screen_stream_next(s, 200, &f);
    printf("INFO out_of_region_subdraw: status=%s\n", rot_status_name(sub_st));
    rot_screen_stream_close(s);

    client_draw(cli, 14U);
    sleep_ms(60);

    rot_screen_stream_config fps_cfg = {.region = {.x = 160, .y = 120, .width = 320, .height = 240}, .max_fps = 10.0};
    ox = (uint32_t)llround(160.0 * scale);
    oy = (uint32_t)llround(120.0 * scale);
    assert(rot_screen_stream_open(cap, &fps_cfg, &s) == ROT_OK);
    assert(rot_screen_stream_next(s, 500, &f) == ROT_OK);
    assert(frame_matches_pattern(&f, 14U, ox, oy));

    fprintf(cli->to_client, "STREAM60 20 40\n");
    fflush(cli->to_client);
    int64_t t_start = monotonic_ns();
    int got = 0;
    double wait_sum = 0.0;
    while ((monotonic_ns() - t_start) < 550000000LL) {
        sleep_ms(50);
        int64_t w0 = monotonic_ns();
        rot_status st = rot_screen_stream_next(s, 250, &f);
        double wms = (double)(monotonic_ns() - w0) * 1e-6;
        if (st == ROT_OK) {
            uint32_t id = 0U;
            assert(identify_pattern(&f, 14U, 59U, ox, oy, &id));
            wait_sum += wms;
            got += 1;
        }
    }
    char line[256];
    assert(fgets(line, (int)sizeof line, cli->from_client) != NULL);
    assert(strncmp(line, "DONE60", 6U) == 0);
    assert(got >= 3 && got <= 7);
    double avg_wait = wait_sum / (double)got;
    assert(avg_wait < 85.0);
    printf("PASS max_fps: 10fps yielded %d frames in 550 ms (avg next() wait %.1f ms after 50 ms work)\n", got,
           avg_wait);
    rot_screen_stream_close(s);
}

static void test_stream_60fps_and_memory(rot_wl_capture *cap, client_proc *cli, double scale) {
    client_draw(cli, 90U);
    sleep_ms(100);
    rot_rect reg = {.x = 160, .y = 120, .width = 320, .height = 240};
    uint32_t ox = (uint32_t)llround(160.0 * scale);
    uint32_t oy = (uint32_t)llround(120.0 * scale);
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
    assert(rot_screen_stream_open(cap, &cfg, &s) == ROT_OK);
    rot_frame f = {0};
    assert(rot_screen_stream_next(s, 500, &f) == ROT_OK);
    assert(frame_matches_pattern(&f, 90U, ox, oy));

    double cpu0 = rusage_cpu_sec();
    int64_t w0 = monotonic_ns();
    fprintf(cli->to_client, "STREAM60 100 60\n");
    fflush(cli->to_client);

    uint32_t distinct = 0U;
    uint32_t last_id = 99U;
    while (last_id < 159U) {
        rot_status st = rot_screen_stream_next(s, 500, &f);
        if (st == ROT_ERR_EMPTY) {
            break;
        }
        assert(st == ROT_OK);
        uint32_t id = 0U;
        assert(identify_pattern(&f, 90U, 159U, ox, oy, &id));
        if (id > last_id) {
            distinct += 1U;
            last_id = id;
        }
    }
    double wall = (double)(monotonic_ns() - w0) * 1e-9;
    double cpu_pct = (rusage_cpu_sec() - cpu0) / wall * 100.0;

    char line[256];
    assert(fgets(line, (int)sizeof line, cli->from_client) != NULL);
    assert(strncmp(line, "DONE60", 6U) == 0);

    long hwm = 0;
    long rss = 0;
    long anon = 0;
    long shmem = 0;
    read_mem_kb(&hwm, &rss, &anon, &shmem);
    assert(distinct >= 55U);
    printf("PASS stream_60fps: %u/60 distinct exact frames in %.2f s (%.1f fps), cpu=%.2f%%, VmHWM=%ld kB VmRSS=%ld kB "
           "RssAnon=%ld kB RssShmem=%ld kB\n",
           distinct, wall, (double)distinct / wall, cpu_pct, hwm, rss, anon, shmem);
    rot_screen_stream_close(s);
}

static void test_signal_during_wait(rot_wl_capture *cap, client_proc *cli, double scale) {
    struct sigaction sa = {0};
    sa.sa_handler = on_sigusr1;
    sigemptyset(&sa.sa_mask);
    assert(sigaction(SIGUSR1, &sa, NULL) == 0);

    rot_rect reg = {.x = 160, .y = 120, .width = 320, .height = 240};
    uint32_t ox = (uint32_t)llround(160.0 * scale);
    uint32_t oy = (uint32_t)llround(120.0 * scale);
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
    assert(rot_screen_stream_open(cap, &cfg, &s) == ROT_OK);
    rot_frame f = {0};
    assert(rot_screen_stream_next(s, 500, &f) == ROT_OK);
    sleep_ms(100);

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
    rot_status st = rot_screen_stream_next(s, 2000, &f);
    double elapsed_ms = (double)(monotonic_ns() - t0) * 1e-6;
    int wstatus = 0;
    while (waitpid(killer, &wstatus, 0) < 0 && errno == EINTR) {
    }
    assert(st == ROT_ERR_CANCELLED);
    assert(g_sigusr1_seen == 1);
    assert(elapsed_ms < 500.0);

    /* Pending request stays intact after cancellation and delivers the next redraw. */
    client_draw(cli, 200U);
    assert(rot_screen_stream_next(s, 1000, &f) == ROT_OK);
    assert(frame_matches_pattern(&f, 200U, ox, oy));
    printf("PASS signal_during_wait: cancelled in %.1f ms, subsequent frame exact\n", elapsed_ms);
    rot_screen_stream_close(s);
}

static void test_wlr_fallback(client_proc *cli, double scale) {
    rot_wl_capture *wcap = NULL;
    assert(rot_wl_open(&wcap) == ROT_OK);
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
    assert(rot_screen_stream_open(wcap, &cfg, &s) == ROT_OK);
    rot_frame f = {0};
    assert(rot_screen_stream_next(s, 500, &f) == ROT_OK);
    assert(frame_matches_pattern(&f, 200U, ox, oy));

    client_draw(cli, 201U);
    assert(rot_screen_stream_next(s, 1000, &f) == ROT_OK);
    assert(frame_matches_pattern(&f, 201U, ox, oy));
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

static void test_mode_change(rot_wl_capture *cap, double scale) {
    rot_rect reg = {.x = 80, .y = 60, .width = 240, .height = 160};
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
    assert(rot_screen_stream_open(cap, &cfg, &s) == ROT_OK);
    rot_frame f = {0};
    assert(rot_screen_stream_next(s, 500, &f) == ROT_OK);
    uint32_t orig_w = f.width;
    uint32_t orig_h = f.height;

    char cmd[256];
    snprintf(cmd, sizeof cmd,
             "hyprctl eval \"hl.monitor({output='', mode='1000x600@60', position='0x0', scale=%.2f})\" >/dev/null",
             scale);
    assert(system(cmd) == 0);
    assert(rot_screen_stream_next(s, 1500, &f) == ROT_OK);
    assert(f.width == orig_w && f.height == orig_h);

    assert(system("hyprctl eval \"hl.monitor({output='', mode='1000x600@60', position='0x0', scale=2})\" >/dev/null") ==
           0);
    rot_status st = rot_screen_stream_next(s, 1500, &f);
    assert(st == ROT_ERR_UNSUPPORTED);
    printf("PASS mode_change: same-scale resize recovered (%ux%u), scale change returned ROT_ERR_UNSUPPORTED\n", orig_w,
           orig_h);
    rot_screen_stream_close(s);
}

static void test_rotated_output(client_proc *cli) {
    assert(system("hyprctl eval \"hl.monitor({output='', mode='1280x720@60', position='0x0', scale=1, transform=1})\" "
                  ">/dev/null") == 0);
    sleep_ms(200);
    client_draw(cli, 210U);
    sleep_ms(80);

    rot_wl_capture *rcap = NULL;
    assert(rot_wl_open(&rcap) == ROT_OK);
    rot_rect reg = {.x = 80, .y = 100, .width = 240, .height = 320};
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = reg, .max_fps = 0.0};
    assert(rot_screen_stream_open(rcap, &cfg, &s) == ROT_OK);
    rot_frame f = {0};
    assert(rot_screen_stream_next(s, 1000, &f) == ROT_OK);
    assert(f.width == 240U && f.height == 320U);
    assert(frame_matches_pattern(&f, 210U, 80U, 100U));
    printf("PASS rotated_output: transform=1 240x320 exact (bgr=%d stride=%zu)\n", f.bgr ? 1 : 0, f.stride);
    rot_screen_stream_close(s);
    rot_wl_close(rcap);
}

static void test_full_output_memory(rot_wl_capture *cap, client_proc *cli) {
    rot_rect full = {.x = 0, .y = 0, .width = cli->log_w, .height = cli->log_h};
    rot_screen_stream *s = NULL;
    rot_screen_stream_config cfg = {.region = full, .max_fps = 0.0};
    assert(rot_screen_stream_open(cap, &cfg, &s) == ROT_OK);
    rot_frame f = {0};
    assert(rot_screen_stream_next(s, 500, &f) == ROT_OK);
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
    assert(rot_wl_open(&cap) == ROT_OK);
    rot_wl_caps caps = rot_wl_capabilities(cap);
    assert(caps.has_ext_image_copy && caps.has_wlr_screencopy && caps.output_count >= 1U);

    double scale = (double)cli.phys_w / (double)cli.log_w;
    printf("stream-test: phys=%ux%u log=%ux%u scale=%.2f\n", cli.phys_w, cli.phys_h, cli.log_w, cli.log_h, scale);

    test_idle_and_distinct(cap, &cli, scale);
    test_offsets_and_grab(cap, &cli, scale);
    test_subdamage_and_max_fps(cap, &cli, scale);
    test_stream_60fps_and_memory(cap, &cli, scale);
    test_signal_during_wait(cap, &cli, scale);
    test_full_output_memory(cap, &cli);
    test_wlr_fallback(&cli, scale);
    test_mode_change(cap, scale);
    if (fabs(scale - 1.0) < 0.01) {
        test_rotated_output(&cli);
    }

    rot_wl_close(cap);
    client_stop(&cli);
    printf("stream-test: ALL PASSED (scale=%.2f)\n", scale);
    return 0;
}
