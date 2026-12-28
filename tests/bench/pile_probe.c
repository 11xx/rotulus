#define _GNU_SOURCE
#include <assert.h>
#include <linux/perf_event.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "shelf_settings.h"
#include "shelf_skin.h"

/* One line in the file BENCH_LOG for each pass of the loop, from the end of one poll to the start of the next.
 * BENCH_LOG.places says where things are on the output. */

int __real_poll(struct pollfd *fds, nfds_t count, int timeout);
int __wrap_poll(struct pollfd *fds, nfds_t count, int timeout);
ush_status __real_ush_layer_cpu_target_draw(ush_layer_cpu_target *target, const umber_frame *frame);
ush_status __wrap_ush_layer_cpu_target_draw(ush_layer_cpu_target *target, const umber_frame *frame);
void __real_rot_shelf_arrange(rot_shelf_layout *l, const rot_shelf_model *m, int width, int height, const char *corner);
void __wrap_rot_shelf_arrange(rot_shelf_layout *l, const rot_shelf_model *m, int width, int height, const char *corner);

typedef struct sample {
    int64_t wall, cpu, instructions;
    long faults;
} sample;

static struct {
    pid_t owner;
    int counter;
    sample start;
    uint64_t commits, damage, raster, pixels, made;
    char places[8192];
} bench = {.counter = -1};

static int64_t ns(clockid_t clock) {
    struct timespec ts = {0};
    clock_gettime(clock, &ts);
    return ts.tv_sec * INT64_C(1000000000) + ts.tv_nsec;
}

static sample now(void) {
    struct rusage usage;
    getrusage(RUSAGE_THREAD, &usage);
    sample s = {.wall = ns(CLOCK_MONOTONIC), .faults = usage.ru_minflt};
    if (bench.counter < 0 || read(bench.counter, &s.instructions, sizeof s.instructions) != sizeof s.instructions) {
        s.instructions = 0;
    }
    s.cpu = ns(CLOCK_THREAD_CPUTIME_ID);
    return s;
}

static void write_file(const char *suffix, const char *mode, const char *text) {
    char path[4096], temporary[4100];
    snprintf(path, sizeof path, "%s%s", getenv("BENCH_LOG"), suffix);
    snprintf(temporary, sizeof temporary, "%s.new", path);
    bool whole = *mode == 'w';
    FILE *f = fopen(whole ? temporary : path, mode);
    assert(f && fputs(text, f) >= 0 && !fclose(f));
    assert(!whole || !rename(temporary, path));
}

static bool measured(void) {
    if (!getenv("BENCH_LOG") || (bench.owner && bench.owner != getpid())) {
        return false;
    }
    if (!bench.owner) {
        bench.owner = getpid();
        struct perf_event_attr attr = {.type = PERF_TYPE_HARDWARE,
                                       .size = sizeof attr,
                                       .config = PERF_COUNT_HW_INSTRUCTIONS,
                                       .exclude_kernel = 1,
                                       .exclude_hv = 1};
        bench.counter = (int)syscall(SYS_perf_event_open, &attr, 0, -1, -1, PERF_FLAG_FD_CLOEXEC);
    }
    return true;
}

int __wrap_poll(struct pollfd *fds, nfds_t count, int timeout) {
    if (!measured()) {
        return __real_poll(fds, count, timeout);
    }
    if (bench.start.wall) {
        sample end = now();
        char line[512];
        snprintf(line, sizeof line, "%lld %lld %lld %lld %ld %llu %llu %llu %llu %llu\n", (long long)end.wall,
                 (long long)(end.wall - bench.start.wall), (long long)(end.cpu - bench.start.cpu),
                 (long long)(end.instructions - bench.start.instructions), end.faults - bench.start.faults,
                 (unsigned long long)bench.commits, (unsigned long long)bench.damage, (unsigned long long)bench.raster,
                 (unsigned long long)bench.pixels, (unsigned long long)bench.made);
        write_file("", "a", line);
        if (bench.commits) {
            write_file(".places", "w", bench.places);
        }
    }
    bench.commits = bench.damage = bench.raster = bench.made = 0;
    int n = __real_poll(fds, count, timeout);
    bench.start = now();
    return n;
}

ush_status __wrap_ush_layer_cpu_target_draw(ush_layer_cpu_target *target, const umber_frame *frame) {
    if (!measured()) {
        return __real_ush_layer_cpu_target_draw(target, frame);
    }
    ush_layer_cpu_stats before, after;
    ush_layer_cpu_target_stats(target, &before);
    ush_status status = __real_ush_layer_cpu_target_draw(target, frame);
    ush_layer_cpu_target_stats(target, &after);
    bench.commits += after.frames_drawn - before.frames_drawn;
    bench.damage += after.last_damage_pixels;
    bench.raster += after.last_raster_damage_pixels;
    bench.made += after.buffers_created - before.buffers_created;
    bench.pixels = (uint64_t)after.pixel_width * after.pixel_height;
    return status;
}

static size_t place(size_t at, const char *name, int index, rot_shelf_box b) {
    int n =
        snprintf(bench.places + at, sizeof bench.places - at, "%s%d %d %d %d %d\n", name, index, b.x, b.y, b.w, b.h);
    assert(n > 0 && at + (size_t)n < sizeof bench.places);
    return at + (size_t)n;
}

void __wrap_rot_shelf_arrange(rot_shelf_layout *l, const rot_shelf_model *m, int width, int height,
                              const char *corner) {
    __real_rot_shelf_arrange(l, m, width, height, corner);
    if (!measured()) {
        return;
    }
    size_t at = place(0, "surface", 0,
                      rot_area(l->left ? 0 : width - l->surface_width, l->top ? 0 : height - l->surface_height,
                               l->surface_width, l->surface_height));
    at = place(at, "pile", 0, rot_shelf_outer(l, l->pile[0]));
    at = place(at, "settings", 0, rot_shelf_outer(l, l->settings));
    for (size_t i = 0; i < l->rows; i++) {
        at = place(at, "card", (int)i, rot_shelf_outer(l, l->cards[i]));
    }
    for (size_t i = 0; i < l->actions; i++) {
        at = place(at, "action", (int)l->controls[i].action, rot_shelf_outer(l, l->controls[i].box));
    }
    for (size_t i = 0; m->settings && i < m->settings->count; i++) {
        const rot_part *part = &m->settings->parts[i];
        rot_shelf_box b = part->box;
        float fit = m->settings->fit;
        char name[32];
        snprintf(name, sizeof name, "part%d.%d.", (int)part->kind, (int)part->setting);
        at = place(at, name, part->value,
                   rot_area(l->panel.x + (int)((float)b.x * fit), l->panel.y + (int)((float)b.y * fit),
                            (int)((float)b.w * fit), (int)((float)b.h * fit)));
    }
}
