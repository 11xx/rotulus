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
    snprintf(path, sizeof path, "%s/bench-%ld.png", cache != NULL ? cache : ".", (long)getpid());
    rot_row_source source = rot_cli_frame_row_source(&pc->frame);
    struct stat st = {0};
    if (rot_picture_write(path, ROT_FMT_PNG, &source) != ROT_OK || stat(path, &st) != 0) {
        _exit(1);
    }
    unlink(path);
    return (uint64_t)st.st_size;
}

int main(void) {
    static const uint32_t sizes[][2] = {{480U, 360U}, {1920U, 1080U}, {2560U, 1440U}, {1200U, 16000U}};
    static const char *const names[] = {
        [BENCH_INTERFACE] = "interface",
        [BENCH_TEXT] = "text",
        [BENCH_DARK] = "terminal",
        [BENCH_PHOTO] = "photo",
    };
    enum {
        KINDS = sizeof names / sizeof *names,
        ROWS = sizeof sizes / sizeof *sizes * KINDS,
    };
    static picture_case cases[ROWS];
    bench_row rows[ROWS];
    for (size_t i = 0; i < ROWS; ++i) {
        const uint32_t *size = sizes[i / KINDS];
        cases[i] = (picture_case){
            .content = (bench_content)(i % KINDS),
            .frame = {.width = size[0], .height = size[1], .stride = size[0] * 4U, .bgr = true},
        };
        snprintf(cases[i].name, sizeof cases[i].name, "%s %ux%u", names[i % KINDS], size[0], size[1]);
        rows[i] = (bench_row){
            .name = cases[i].name,
            .prepare = draw_picture,
            .run = write_picture,
            .context = &cases[i],
        };
    }
    return bench_serve(rows, ROWS);
}
