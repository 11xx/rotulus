#define _POSIX_C_SOURCE 200809L

#include "bench.h"
#include "pictures.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/stat.h>
#include <unistd.h>

#include "screen_stream_fmt.h"

#include <wayland-client-protocol.h>

#include "rotulus/page.h"
#include "rotulus/writer.h"

enum {
    HEADER_ROWS = 56,
};

typedef enum scroll_goal {
    GOAL_FRAMES = 0, /* place every frame */
    GOAL_PNG, /* the rest finish an already captured page */
    GOAL_JXL,
    GOAL_STRIPS,
    GOAL_READ, /* open the page's PNG again */
} scroll_goal;

/* A view of width by height moving across one large picture, so that frames need no memory of their own. */
typedef struct scroll_case {
    const char *name;
    bench_content content;
    uint32_t width;
    uint32_t height;
    uint32_t frames;
    uint32_t step_x;
    uint32_t step_y;
    bool header; /* the first rows stay in place */
    bool between; /* frames lie between two rows of pixels, as with a fractional scale */
    scroll_goal goal;
    uint8_t *pixels;
    size_t stride;
    uint8_t *view; /* where a frame with a header is composed, or every frame that lies between rows */
    rot_page *page;
    rot_row_source source;
    char path[4096];
} scroll_case;

static void fail(const char *what) {
    fprintf(stderr, "bench: %s failed\n", what);
    _exit(1);
}

/* Mixes each row with the one below, at a different share in every frame. */
static void compose_between(scroll_case *sc) {
    size_t row = (size_t)sc->width * 4U;
    for (uint32_t i = 0; i < sc->frames; ++i) {
        uint32_t share = i * 3U % 8U;
        for (uint32_t y = 0; y < sc->height; ++y) {
            const uint8_t *from = sc->pixels + ((size_t)i * sc->step_y + y) * sc->stride;
            uint8_t *to = sc->view + ((size_t)i * sc->height + y) * row;
            for (size_t x = 0; x < row; ++x) {
                to[x] = (uint8_t)((from[x] * (8U - share) + from[x + sc->stride] * share + 4U) / 8U);
            }
        }
    }
}

static rot_frame frame_at(const scroll_case *sc, uint32_t i) {
    rot_frame frame = {
        .width = sc->width,
        .height = sc->height,
        .stride = (uint32_t)sc->stride,
        .pixels = sc->pixels + (size_t)i * sc->step_y * sc->stride + (size_t)i * sc->step_x * 4U,
        .bgr = true,
    };
    if (sc->between) {
        frame.stride = sc->width * 4U;
        frame.pixels = sc->view + (size_t)i * sc->height * frame.stride;
    }
    if (sc->header) {
        size_t row = (size_t)sc->width * 4U;
        for (uint32_t y = 0; y < sc->height; ++y) {
            const uint8_t *from = (y < HEADER_ROWS) ? sc->pixels + y * sc->stride : frame.pixels + y * sc->stride;
            memcpy(sc->view + y * row, from, row);
        }
        frame.pixels = sc->view;
        frame.stride = (uint32_t)row;
    }
    return frame;
}

static void capture(scroll_case *sc) {
    const rot_page_config cfg = {0};
    if (rot_page_open(&cfg, &sc->page) != ROT_OK) {
        fail("opening a page");
    }
    for (uint32_t i = 0; i < sc->frames; ++i) {
        rot_frame frame = frame_at(sc, i);
        rot_page_step step = {0};
        if (rot_page_add(sc->page, &frame, &step) != ROT_OK) {
            fail("adding a frame");
        }
    }
}

static void prepare(void *context) {
    scroll_case *sc = context;
    uint32_t width = sc->width + (sc->frames - 1U) * sc->step_x;
    uint32_t height = sc->height + (sc->frames - 1U) * sc->step_y + 1U;
    sc->pixels = bench_picture(sc->content, width, height);
    sc->stride = (size_t)width * 4U;
    sc->view = malloc((size_t)sc->width * sc->height * 4U * (sc->between ? sc->frames : 1U));
    if (sc->view == NULL) {
        fail("preparing a view");
    }
    if (sc->between) {
        compose_between(sc);
    }
    const char *cache = getenv("XDG_CACHE_HOME");
    snprintf(sc->path, sizeof sc->path, "%s/bench-%ld-%p", cache != NULL ? cache : ".", (long)getpid(), context);
    if (sc->goal == GOAL_FRAMES) {
        return;
    }
    capture(sc);
    if (rot_page_finish(sc->page, true, 1.0, &sc->source) != ROT_OK ||
        rot_picture_write(sc->path, ROT_FMT_PNG, &sc->source) != ROT_OK) {
        fail("finishing");
    }
}

static uint64_t file_size(const char *path) {
    struct stat st = {0};
    return (stat(path, &st) == 0) ? (uint64_t)st.st_size : 0U;
}

static uint64_t write_strips(const scroll_case *sc, const char *directory) {
    rot_strip *strips = NULL;
    size_t count = 0;
    const rot_strip_config cfg = {.directory = directory, .max_height = 2400U};
    if (mkdir(directory, 0700) != 0 || rot_strips_write(&sc->source, &cfg, &strips, &count) != ROT_OK) {
        fail("writing strips");
    }
    uint64_t bytes = 0;
    for (size_t i = 1; i <= count; ++i) {
        char path[4200];
        snprintf(path, sizeof path, "%s/strip-%04zu.png", directory, i);
        bytes += file_size(path);
        unlink(path);
    }
    rmdir(directory);
    return bytes;
}

/* Returns the peak memory of the page for frames, and the bytes written or read for the rest. */
static uint64_t run(void *context) {
    scroll_case *sc = context;
    char out[4200];
    snprintf(out, sizeof out, "%s-out", sc->path);
    switch (sc->goal) {
    case GOAL_FRAMES:
        capture(sc);
        return rot_page_statistics(sc->page).memory_bytes;
    case GOAL_STRIPS:
        return write_strips(sc, out);
    case GOAL_READ: {
        rot_picture *picture = NULL;
        rot_row_source rows = {0};
        if (rot_picture_open(sc->path, &picture, &rows) != ROT_OK) {
            fail("reading");
        }
        return file_size(sc->path);
    }
    case GOAL_PNG:
    case GOAL_JXL:
        break;
    }
    if (rot_picture_write(out, sc->goal == GOAL_PNG ? ROT_FMT_PNG : ROT_FMT_JXL, &sc->source) != ROT_OK) {
        fail("writing");
    }
    uint64_t bytes = file_size(out);
    unlink(out);
    return bytes;
}

/* One frame from a screen whose pixels the page cannot take as they are. */
typedef struct screen_case {
    const char *name;
    bench_content content;
    uint32_t wl_format;
    rot_color_desc color;
    uint8_t *source;
    uint8_t *rgba;
} screen_case;

enum {
    SCREEN_WIDTH = 1920,
    SCREEN_HEIGHT = 1080,
    SCREEN_FRAMES = 4,
};

static void prepare_screen(void *context) {
    screen_case *sc = context;
    size_t count = (size_t)SCREEN_WIDTH * SCREEN_HEIGHT;
    sc->source = bench_picture(sc->content, SCREEN_WIDTH, SCREEN_HEIGHT);
    sc->rgba = malloc(count * 4U);
    if (sc->rgba == NULL) {
        fail("preparing a screen");
    }
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *p = sc->source + i * 4U;
        uint32_t ten = ((uint32_t)p[2] << 22U) | ((uint32_t)p[1] << 12U) | ((uint32_t)p[0] << 2U);
        memcpy(sc->source + i * 4U, &ten, sizeof ten);
    }
}

static uint64_t run_screen(void *context) {
    const screen_case *sc = context;
    for (uint32_t y = 0; y < SCREEN_FRAMES * SCREEN_HEIGHT; ++y) {
        size_t row = (size_t)(y % SCREEN_HEIGHT) * SCREEN_WIDTH * 4U;
        rot_shm_convert_row(sc->source + row, SCREEN_WIDTH, sc->wl_format, sc->color, sc->rgba + row);
    }
    return (uint64_t)SCREEN_WIDTH * SCREEN_HEIGHT * 4U;
}

int main(void) {
    /* 48 and 18 pixels a frame are one scrolling speed at 60 and 165 Hz. */
    static scroll_case cases[] = {
        {"down60 480x360", BENCH_TEXT, 480U, 360U, 40U, 0U, 48U},
        {"down165 480x360", BENCH_TEXT, 480U, 360U, 40U, 0U, 18U},
        {"down60 1920x1080", BENCH_TEXT, 1920U, 1080U, 20U, 0U, 48U},
        {"down165 1920x1080", BENCH_TEXT, 1920U, 1080U, 20U, 0U, 18U},
        {"down60 2560x1440", BENCH_TEXT, 2560U, 1440U, 16U, 0U, 48U},
        {"down165 2560x1440", BENCH_TEXT, 2560U, 1440U, 16U, 0U, 18U},
        {"photo60 1920x1080", BENCH_PHOTO, 1920U, 1080U, 16U, 0U, 48U},
        {"right60 1920x1080", BENCH_MAP, 1920U, 1080U, 16U, 48U, 0U},
        {"diagonal60 1920x1080", BENCH_MAP, 1920U, 1080U, 16U, 32U, 36U},
        {"repeat165 1920x1080", BENCH_TABLE, 1920U, 1080U, 16U, 0U, 18U},
        {"header60 1920x1080", BENCH_TEXT, 1920U, 1080U, 20U, 0U, 48U, .header = true},
        {"between60 1920x1080", BENCH_TEXT, 1920U, 1080U, 12U, 0U, 48U, .between = true},
        {"still 1920x1080", BENCH_TEXT, 1920U, 1080U, 40U, 0U, 0U},
        {"still 2560x1440", BENCH_TEXT, 2560U, 1440U, 40U, 0U, 0U},
        {"png 1200x9000", BENCH_TEXT, 1200U, 1000U, 21U, 0U, 400U, .goal = GOAL_PNG},
        {"png 1200x40000", BENCH_TEXT, 1200U, 1000U, 99U, 0U, 400U, .goal = GOAL_PNG},
        {"jxl 1200x9000", BENCH_TEXT, 1200U, 1000U, 21U, 0U, 400U, .goal = GOAL_JXL},
        {"strips 1200x9000", BENCH_TEXT, 1200U, 1000U, 21U, 0U, 400U, .goal = GOAL_STRIPS},
        {"read 1200x9000", BENCH_TEXT, 1200U, 1000U, 21U, 0U, 400U, .goal = GOAL_READ},
        {"read 1200x40000", BENCH_TEXT, 1200U, 1000U, 99U, 0U, 400U, .goal = GOAL_READ},
    };
    static screen_case screens[] = {
        {"10-bit text", BENCH_TEXT, WL_SHM_FORMAT_XRGB2101010, {ROT_COLOR_TF_SRGB, ROT_COLOR_PRIM_BT709}, NULL, NULL},
        {"HDR text", BENCH_TEXT, WL_SHM_FORMAT_XRGB2101010, {ROT_COLOR_TF_PQ, ROT_COLOR_PRIM_BT2020}, NULL, NULL},
        {"HDR photo", BENCH_PHOTO, WL_SHM_FORMAT_XRGB2101010, {ROT_COLOR_TF_PQ, ROT_COLOR_PRIM_BT2020}, NULL, NULL},
    };
    enum { CASES = sizeof cases / sizeof *cases, SCREENS = sizeof screens / sizeof *screens, ROWS = CASES + SCREENS };
    bench_row rows[ROWS];
    for (size_t i = 0; i < CASES; ++i) {
        rows[i] = (bench_row){
            .name = cases[i].name,
            .prepare = prepare,
            .run = run,
            .context = &cases[i],
            .units = (cases[i].goal == GOAL_FRAMES) ? cases[i].frames : 0U,
        };
    }
    for (size_t i = 0; i < SCREENS; ++i) {
        rows[CASES + i] = (bench_row){
            .name = screens[i].name,
            .prepare = prepare_screen,
            .run = run_screen,
            .context = &screens[i],
            .units = SCREEN_FRAMES,
        };
    }
    int status = bench_serve(rows, ROWS);
    for (size_t i = 0; i < CASES; ++i) {
        if (cases[i].path[0] != '\0') {
            unlink(cases[i].path);
        }
    }
    return status;
}
