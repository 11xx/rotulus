#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <umber-shell/layer.h>
#include "cli_output.h"
#include "rotulus/page.h"

rot_status __real_rot_page_add(rot_page *page, const rot_frame *frame, rot_page_step *step);
rot_status __wrap_rot_page_add(rot_page *page, const rot_frame *frame, rot_page_step *step);
ush_status __real_ush_layer_cpu_target_draw(ush_layer_cpu_target *target, const umber_frame *frame);
ush_status __wrap_ush_layer_cpu_target_draw(ush_layer_cpu_target *target, const umber_frame *frame);

static bool nested(void) {
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    return runtime && !strcmp(runtime, "/run/nested");
}

rot_status __wrap_rot_page_add(rot_page *page, const rot_frame *frame, rot_page_step *step) {
    if (nested() && getenv("CHECK_FRAMES")) {
        rot_row_source src = rot_cli_frame_row_source(frame);
        size_t stride = (size_t)src.width * 4;
        size_t bytes = stride * src.height;
        uint8_t *rows = malloc(bytes), *expected = malloc(bytes);
        assert(rows && expected && src.read(src.context, 0, src.height, rows, stride) == ROT_OK);
        FILE *patterns = fopen("patterns", "rb");
        assert(patterns);
        bool match = false;
        while (fread(expected, 1, bytes, patterns) == bytes) {
            if (!memcmp(rows, expected, bytes)) {
                match = true;
                break;
            }
        }
        fclose(patterns);
        free(expected);
        free(rows);
        assert(match);
        FILE *log = fopen("frames", "a");
        assert(log && fputc('1', log) != EOF && !fclose(log));
    }
    return __real_rot_page_add(page, frame, step);
}

static bool heading(const umber_command *cmd) {
    return cmd->kind == UMBER_TEXT && cmd->length == 8 && !memcmp(cmd->text, "Settings", 8);
}

ush_status __wrap_ush_layer_cpu_target_draw(ush_layer_cpu_target *target, const umber_frame *frame) {
    ush_status status = __real_ush_layer_cpu_target_draw(target, frame);
    if (status == USH_OK && nested()) {
        for (uint32_t i = 0; i < frame->count; i++) {
            if (frame->commands[i].kind == UMBER_IMAGE || heading(&frame->commands[i])) {
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                FILE *log = fopen("drawn", "a");
                assert(log);
                ush_layer_cpu_stats stats;
                ush_layer_cpu_target_stats(target, &stats);
                fprintf(log, "%ld%09ld %llu %llu\n", ts.tv_sec, ts.tv_nsec, (unsigned long long)stats.last_draw_ns,
                        (unsigned long long)stats.last_damage_pixels);
                fclose(log);
                if (getenv("CHECK_LABELS")) {
                    FILE *labels = fopen("labels.new", "w");
                    assert(labels);
                    for (uint32_t j = 0; j < frame->count; j++) {
                        const umber_command *cmd = &frame->commands[j];
                        if (cmd->kind == UMBER_TEXT) {
                            fprintf(labels, "%.*s\n", (int)cmd->length, cmd->text);
                        }
                    }
                    assert(!fclose(labels) && !rename("labels.new", "labels"));
                    FILE *places = fopen("places.new", "w");
                    assert(places);
                    for (uint32_t j = 0; j < frame->count; j++) {
                        const umber_command *cmd = &frame->commands[j];
                        if (cmd->kind == UMBER_TEXT) {
                            fprintf(places, "%g %g %g %g %.*s\n", cmd->x, cmd->y, cmd->w, cmd->h, (int)cmd->length,
                                    cmd->text);
                        }
                    }
                    assert(!fclose(places) && !rename("places.new", "places"));
                }
                break;
            }
        }
    }
    return status;
}

int __real_rot_shelf_frame(int selection, rot_rect region, bool scroll);
int __wrap_rot_shelf_frame(int selection, rot_rect region, bool scroll);

int __wrap_rot_shelf_frame(int selection, rot_rect region, bool scroll) {
    struct timespec before, after;
    clock_gettime(CLOCK_MONOTONIC, &before);
    int fd = __real_rot_shelf_frame(selection, region, scroll);
    clock_gettime(CLOCK_MONOTONIC, &after);
    if (nested()) {
        FILE *log = fopen("wait", "w");
        assert(log);
        fprintf(log, "%ld\n", (after.tv_sec - before.tv_sec) * 1000000000 + after.tv_nsec - before.tv_nsec);
        fclose(log);
    }
    return fd;
}
