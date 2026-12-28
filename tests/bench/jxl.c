#define _POSIX_C_SOURCE 200809L

#include "bench.h"
#include "pictures.h"

#include <stdio.h>
#include <stdlib.h>

#include <sys/stat.h>
#include <unistd.h>

#include "cli_output.h"

typedef struct picture_case {
    char name[48];
    bench_content content;
    rot_frame frame;
} picture_case;

static void draw_picture(void *context) {
    picture_case *pc = context;
    pc->frame.pixels = bench_picture(pc->content, pc->frame.width, pc->frame.height);
}

static uint64_t write_picture(void *context) {
    const picture_case *pc = context;
    const char *cache = getenv("XDG_CACHE_HOME");
    char path[4096];
    snprintf(path, sizeof path, "%s/bench-%ld.jxl", cache != NULL ? cache : ".", (long)getpid());
    rot_row_source source = rot_cli_frame_row_source(&pc->frame);
    struct stat st = {0};
    if (rot_picture_write(path, ROT_FMT_JXL, &source) != ROT_OK || stat(path, &st) != 0) {
        _exit(1);
    }
    unlink(path);
    return (uint64_t)st.st_size;
}

int main(void) {
    static const struct {
        const char *name;
        bench_content content;
        uint32_t width;
        uint32_t height;
    } pictures[] = {
        {"interface", BENCH_INTERFACE, 2560U, 1440U},
        {"text", BENCH_TEXT, 2560U, 1440U},
        {"terminal", BENCH_DARK, 2560U, 1440U},
        {"photo", BENCH_PHOTO, 2560U, 1440U},
        {"map", BENCH_MAP, 2560U, 1440U},
        {"interface", BENCH_INTERFACE, 1200U, 16000U},
        {"text", BENCH_TEXT, 1200U, 16000U},
        {"interface", BENCH_INTERFACE, 480U, 360U},
        {"text", BENCH_TEXT, 480U, 360U},
        {"photo", BENCH_PHOTO, 480U, 360U},
    };
    enum { ROWS = sizeof pictures / sizeof *pictures };
    static picture_case cases[ROWS];
    bench_row rows[ROWS];
    for (size_t i = 0; i < ROWS; ++i) {
        const uint32_t width = pictures[i].width;
        const uint32_t height = pictures[i].height;
        cases[i] = (picture_case){
            .content = pictures[i].content,
            .frame = {.width = width, .height = height, .stride = width * 4U, .bgr = true},
        };
        snprintf(cases[i].name, sizeof cases[i].name, "%s %ux%u", pictures[i].name, width, height);
        rows[i] = (bench_row){
            .name = cases[i].name,
            .prepare = draw_picture,
            .run = write_picture,
            .context = &cases[i],
        };
    }
    return bench_serve(rows, ROWS);
}
