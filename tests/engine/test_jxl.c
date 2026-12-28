#define _POSIX_C_SOURCE 200809L

#include "engine/jxl_encode.h"
#include "engine/writer.h"

#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jxl/decode.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define SANITIZED 1
#endif
#endif
#ifndef SANITIZED
#define SANITIZED 0
#endif

typedef enum pattern {
    PATTERN_FLAT = 0,
    PATTERN_NOISE,
    PATTERN_GRADIENT,
    PATTERN_RUNS, /* equal pixels in runs of every length around those that are treated apart */
    PATTERN_TILES, /* a small picture repeated down and across */
    PATTERN_GRAIN, /* a gradient with a little noise */
    PATTERN_SPARSE, /* two values, one of them rare */
    PATTERN_ICONS, /* grainy squares on a flat ground, some of them repeated */
    PATTERN_STACKED, /* a different one of these every few rows */
} pattern;

enum {
    PATTERN_COUNT = PATTERN_STACKED + 1,
    MEMORY_LIMIT_KB = 60 * 1024,
    WIDE = 45000,
};

typedef struct picture {
    pattern kind;
    uint32_t colours; /* taken from a palette of this many when not 0 */
    bool unseen;
    uint32_t width;
    uint32_t height;
    uint8_t *rgba; /* NULL when rows are drawn as they are read */
    uint32_t next_row; /* rows must be asked for once, from top to bottom */
} picture;

static uint32_t mix(uint32_t v) {
    v = (v ^ (v >> 15U)) * 0x2C1B3C6DU;
    v = (v ^ (v >> 12U)) * 0x297A2D39U;
    return v ^ (v >> 15U);
}

static uint8_t pattern_byte(pattern kind, uint32_t x, uint32_t y, uint32_t c) {
    switch (kind) {
    case PATTERN_FLAT:
        return (uint8_t)(200U + c);
    case PATTERN_NOISE:
        return (uint8_t)mix(x * 31337U + y * 7919U + c);
    case PATTERN_GRADIENT:
        return (uint8_t)(x / 3U + y / 2U + c * 40U);
    case PATTERN_RUNS:
        return (uint8_t)mix(x / (1U + y % 60U) + y / 5U * 77U);
    case PATTERN_TILES:
        return (uint8_t)mix(x % 37U + y % 7U * 64U + c * 1024U);
    case PATTERN_GRAIN:
        return (uint8_t)(x / 5U + y / 7U + mix(x + y * 4099U + c * 65537U) % 5U);
    case PATTERN_SPARSE:
        return mix(x + y * 8191U) % 97U == 0U ? 255U : 0U;
    case PATTERN_ICONS: {
        const uint32_t icon = mix(x / 40U + y / 40U * 1000U) % 50U;
        const bool inside = x % 40U < 24U && y % 40U < 24U;
        return inside ? (uint8_t)(x % 40U * 4U + icon * 3U + mix(x % 40U + y % 40U * 64U + icon * 4096U + c) % 9U)
                      : 240U;
    }
    case PATTERN_STACKED:
        return pattern_byte((pattern)(y / 3U % PATTERN_STACKED), x, y, c);
    }
    return 0U;
}

static void draw_row(const picture *p, uint32_t y, uint8_t *row) {
    for (uint32_t x = 0; x < p->width; ++x) {
        uint8_t *px = row + (size_t)x * 4U;
        for (uint32_t c = 0; c < 3U; ++c) {
            px[c] = pattern_byte(p->kind, x, y, c);
        }
        if (p->colours != 0U) {
            const uint32_t colour = mix((px[0] | (uint32_t)px[1] << 8U) % p->colours);
            memcpy(px, &colour, 3U);
        }
        px[3] = 255U;
        if (p->unseen && (x / 5U + y / 3U) % 9U == 0U) {
            memset(px, 0, 4U);
        }
    }
}

static picture draw(pattern kind, uint32_t colours, uint32_t width, uint32_t height, bool unseen) {
    picture p = {.kind = kind, .colours = colours, .unseen = unseen, .width = width, .height = height};
    p.rgba = malloc((size_t)width * height * 4U);
    assert(p.rgba != NULL);
    for (uint32_t y = 0; y < height; ++y) {
        draw_row(&p, y, p.rgba + (size_t)y * width * 4U);
    }
    return p;
}

static rot_status read_rows(void *context, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    picture *p = context;
    assert(y == p->next_row && rows > 0U && rows <= p->height - y);
    p->next_row += rows;
    const size_t row = (size_t)p->width * 4U;
    for (uint32_t i = 0; i < rows; ++i) {
        if (p->rgba == NULL) {
            draw_row(p, y + i, rgba + i * stride);
        } else {
            memcpy(rgba + i * stride, p->rgba + (y + i) * row, row);
        }
    }
    return ROT_OK;
}

/* The writer of long pages, whatever the size. */
static void write_page(const char *path, const rot_row_source *source) {
    FILE *fp = fopen(path, "w+b");
    assert(fp != NULL && rot_jxl_encode(fp, &(rot_jxl_job){.source = source}) == ROT_OK && fclose(fp) == 0);
}

/* Returns the size of the file after titellus has found every pixel in it. */
static uint64_t check_drawn(const char *path, picture *p) {
    rot_row_source source = {
        .width = p->width,
        .height = p->height,
        .has_unseen = p->unseen,
        .context = p,
        .read = read_rows,
    };
    write_page(path, &source);
    assert(p->next_row == p->height);
    struct stat st = {0};
    assert(stat(path, &st) == 0);

    rot_picture *opened = NULL;
    rot_row_source back = {0};
    assert(rot_picture_open(path, &opened, &back) == ROT_OK);
    assert(back.width == p->width && back.height == p->height && back.has_unseen == p->unseen);
    const size_t row = (size_t)p->width * 4U;
    uint8_t *got = malloc(row);
    assert(got != NULL);
    for (uint32_t y = 0; y < p->height; ++y) {
        assert(back.read(back.context, y, 1U, got, row) == ROT_OK);
        assert(memcmp(got, p->rgba + y * row, row) == 0);
    }
    free(got);
    rot_picture_close(opened);
    assert(unlink(path) == 0);
    free(p->rgba);
    return (uint64_t)st.st_size;
}

static uint64_t check_picture(const char *path, pattern kind, uint32_t colours, uint32_t width, uint32_t height,
                              bool unseen) {
    picture p = draw(kind, colours, width, height, unseen);
    return check_drawn(path, &p);
}

/* Small ones, and one pixel to either side of where a group ends. */
static void test_shapes(const char *path) {
    static const uint32_t shapes[][2] = {
        {1U, 1U},     {1U, 700U},  {2U, 3U},    {3U, 2U},    {5U, 9U},    {8U, 8U},    {700U, 1U},
        {333U, 211U}, {1023U, 5U}, {1024U, 5U}, {1025U, 5U}, {2047U, 3U}, {2048U, 3U}, {2049U, 3U},
        {5U, 1023U},  {5U, 1024U}, {5U, 1025U}, {3U, 2047U}, {3U, 2048U}, {3U, 2049U}, {12000U, 30U},
    };
    for (size_t i = 0; i < sizeof shapes / sizeof *shapes; ++i) {
        for (int kind = 0; kind < PATTERN_COUNT; ++kind) {
            (void)check_picture(path, (pattern)kind, 0U, shapes[i][0], shapes[i][1], false);
            (void)check_picture(path, (pattern)kind, 0U, shapes[i][0], shapes[i][1], true);
        }
    }
}

static void test_several_groups(const char *path) {
    static const uint32_t shapes[][2] = {{1023U, 1025U}, {1025U, 1024U}, {2049U, 1023U}, {1024U, 2047U}};
    for (int kind = 0; kind < PATTERN_COUNT; ++kind) {
        const uint32_t *shape = shapes[kind % 4];
        (void)check_picture(path, (pattern)kind, 0U, shape[0], shape[1], kind % 2 == 0);
    }
}

/* Around the sizes where a palette is certain, considered and impossible. */
static void test_palettes(const char *path) {
    static const uint32_t colours[] = {1U, 2U, 3U, 5U, 255U, 256U, 257U, 1300U, 4000U, 8192U, 8193U, 20000U};
    static const pattern kinds[] = {PATTERN_NOISE, PATTERN_RUNS, PATTERN_ICONS};
    for (size_t i = 0; i < sizeof colours / sizeof *colours; ++i) {
        for (size_t k = 0; k < sizeof kinds / sizeof *kinds; ++k) {
            (void)check_picture(path, kinds[k], colours[i], 500U, 300U, (i + k) % 2U == 0U);
        }
    }
}

/* Alpha is a channel like the others, not only whole or none. */
static void test_alpha(const char *path) {
    for (int kind = 0; kind < PATTERN_COUNT; ++kind) {
        picture p = draw((pattern)kind, 0U, 300U, 200U, true);
        for (uint32_t i = 0; i < p.width * p.height; ++i) {
            p.rgba[i * 4U + 3U] = pattern_byte((pattern)(PATTERN_STACKED - kind), i % p.width, i / p.width, 1U);
        }
        (void)check_drawn(path, &p);
    }
}

/* Repeated pixels are copied, few colours share a palette and drifting ones are predicted; each shows in the size. */
static void test_sizes(const char *path) {
    const uint64_t raw = UINT64_C(1000) * 800U * 3U;
    assert(check_picture(path, PATTERN_FLAT, 0U, 1000U, 800U, false) < 100U);
    assert(check_picture(path, PATTERN_TILES, 0U, 1000U, 800U, false) < raw / 1000U);
    assert(check_picture(path, PATTERN_GRADIENT, 0U, 1000U, 800U, false) < raw / 300U);
    assert(check_picture(path, PATTERN_NOISE, 2U, 1000U, 800U, false) < raw / 18U);
    assert(check_picture(path, PATTERN_ICONS, 0U, 1000U, 800U, false) < raw / 16U);
    assert(check_picture(path, PATTERN_GRAIN, 0U, 1000U, 800U, false) < raw * 37U / 100U);
    assert(check_picture(path, PATTERN_NOISE, 0U, 1000U, 800U, false) < raw * 107U / 100U);
}

/* Counts that grow like Fibonacci numbers ask for codes longer than the format has. */
static void test_skewed_colours(const char *path) {
    enum { SIDE = 1000 };
    picture p = {.width = SIDE, .height = SIDE, .rgba = malloc((size_t)SIDE * SIDE * 4U)};
    assert(p.rgba != NULL);
    uint32_t *pixels = malloc((size_t)SIDE * SIDE * sizeof *pixels);
    assert(pixels != NULL);
    uint32_t at = 0;
    uint32_t count = 1;
    uint32_t next = 1;
    for (uint32_t value = 1; at < SIDE * SIDE; ++value) {
        for (uint32_t i = 0; i < count && at < SIDE * SIDE; ++i) {
            pixels[at++] = mix(value) | 0xFF000000U;
        }
        const uint32_t sum = count + next;
        count = next;
        next = sum;
    }
    for (uint32_t i = SIDE * SIDE; i > 1U; --i) {
        const uint32_t j = mix(i) % i;
        const uint32_t swap = pixels[i - 1U];
        pixels[i - 1U] = pixels[j];
        pixels[j] = swap;
    }
    memcpy(p.rgba, pixels, (size_t)SIDE * SIDE * 4U);
    free(pixels);
    (void)check_drawn(path, &p);
}

/* Bare below the limits of level 5; above them in a container that announces level 10. */
static void test_level(const char *path) {
    static const uint32_t heights[] = {262144U, 262145U, 300000U};
    for (size_t i = 0; i < sizeof heights / sizeof *heights; ++i) {
        picture p = draw(PATTERN_ICONS, 0U, 3U, heights[i], false);
        rot_row_source source = {.width = 3U, .height = heights[i], .context = &p, .read = read_rows};
        write_page(path, &source);
        uint8_t head[41];
        FILE *fp = fopen(path, "rb");
        assert(fp != NULL && fread(head, 1U, sizeof head, fp) == sizeof head);
        fclose(fp);
        if (heights[i] <= 262144U) {
            assert(head[0] == 0xFFU && head[1] == 0x0AU);
        } else {
            assert(memcmp(head + 4, "JXL ", 4U) == 0 && memcmp(head + 36, "jxll\n", 5U) == 0);
        }
        p.next_row = 0;
        (void)check_drawn(path, &p);
    }
}

/* Groups reach the file before their sizes are known, once they no longer fit in memory together. */
static void test_large_file(const char *path) {
    assert(check_picture(path, PATTERN_NOISE, 0U, 2100U, 1400U, false) > UINT64_C(8) << 20U);
}

/* So wide that not even the lowest groups fit in memory beside each other. */
static void test_wide_page(const char *path) {
    (void)check_picture(path, PATTERN_STACKED, 0U, WIDE, 600U, false);
    (void)check_picture(path, PATTERN_ICONS, 0U, WIDE, 257U, true);
}

static rot_status read_blank(void *context, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    (void)context;
    (void)y;
    memset(rgba, 255, rows * stride);
    return ROT_OK;
}

/* Low groups would be so many here that libjxl refused the file. */
static void test_many_groups(const char *path) {
#if !SANITIZED
    rot_row_source source = {.width = 20481U, .height = 51201U, .read = read_blank};
    assert(rot_picture_write(path, ROT_FMT_JXL, &source) == ROT_OK);
    struct stat st = {0};
    assert(stat(path, &st) == 0);
    uint8_t *file = malloc((size_t)st.st_size);
    FILE *fp = fopen(path, "rb");
    assert(file != NULL && fp != NULL && fread(file, 1U, (size_t)st.st_size, fp) == (size_t)st.st_size);
    fclose(fp);
    JxlDecoder *dec = JxlDecoderCreate(NULL);
    assert(dec != NULL && JxlDecoderSubscribeEvents(dec, JXL_DEC_FRAME) == JXL_DEC_SUCCESS);
    assert(JxlDecoderSetInput(dec, file, (size_t)st.st_size) == JXL_DEC_SUCCESS);
    assert(JxlDecoderProcessInput(dec) == JXL_DEC_FRAME);
    JxlDecoderDestroy(dec);
    free(file);
    unlink(path);
#endif
    rot_row_source thread = {.width = 1U, .height = 15000000U, .read = read_blank};
    assert(rot_picture_write(path, ROT_FMT_JXL, &thread) == ROT_OK && unlink(path) == 0);
    rot_row_source too_large = {.width = 65536U, .height = UINT32_MAX, .read = read_blank};
    assert(rot_picture_write(path, ROT_FMT_JXL, &too_large) == ROT_ERR_OVERFLOW);
    assert(rot_picture_write(path, ROT_FMT_PNG, &too_large) == ROT_ERR_OVERFLOW);
}

typedef enum failure {
    FAIL_READ = 0,
    FAIL_CANCEL,
    FAIL_SPACE,
} failure;

typedef struct failing_source {
    picture picture;
    failure kind;
    uint32_t rows; /* rows that arrive before the failure */
} failing_source;

static rot_status read_until_failure(void *context, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    failing_source *f = context;
    if (f->kind == FAIL_READ && y >= f->rows) {
        return ROT_ERR_OVERFLOW;
    }
    return read_rows(&f->picture, y, rows, rgba, stride);
}

static bool cancelled_midway(void *context) {
    const failing_source *f = context;
    return f->kind == FAIL_CANCEL && f->picture.next_row >= f->rows;
}

/* Fails while several threads code the picture. The status is the first failure's and the old file stays alone. */
static void check_failure(const char *dir, const char *path, uint32_t width, uint32_t height, failure kind,
                          rot_status expected) {
    failing_source f = {
        .picture = {.kind = PATTERN_NOISE, .width = width, .height = height},
        .kind = kind,
        .rows = height / 6U,
    };
    rot_row_source source = {
        .width = f.picture.width,
        .height = f.picture.height,
        .context = &f,
        .read = read_until_failure,
    };
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL && fputs("keep", fp) >= 0 && fclose(fp) == 0);
    struct rlimit before = {0};
    assert(getrlimit(RLIMIT_FSIZE, &before) == 0);
    if (kind == FAIL_SPACE) {
        const struct rlimit small = {.rlim_cur = 1500000U, .rlim_max = before.rlim_max};
        assert(setrlimit(RLIMIT_FSIZE, &small) == 0);
    }
    assert(rot_picture_write_cancel(path, ROT_FMT_JXL, &source, cancelled_midway, &f) == expected);
    assert(setrlimit(RLIMIT_FSIZE, &before) == 0);
    assert(f.picture.next_row < f.picture.height || kind == FAIL_SPACE);
    struct stat st = {0};
    assert(stat(path, &st) == 0 && st.st_size == 4);
    assert(unlink(path) == 0);
    assert(rmdir(dir) == 0 && mkdir(dir, 0700) == 0);
}

static void test_failures(const char *dir, const char *path) {
    assert(signal(SIGXFSZ, SIG_IGN) != SIG_ERR);
    static const uint32_t shapes[][2] = {{1200U, 6000U}, {1200U, 30000U}, {WIDE, 800U}}; /* titellus writes the first */
    for (size_t i = 0; i < sizeof shapes / sizeof *shapes; ++i) {
        check_failure(dir, path, shapes[i][0], shapes[i][1], FAIL_READ, ROT_ERR_OVERFLOW);
        check_failure(dir, path, shapes[i][0], shapes[i][1], FAIL_CANCEL, ROT_ERR_CANCELLED);
        check_failure(dir, path, shapes[i][0], shapes[i][1], FAIL_SPACE, ROT_ERR_NO_SPACE);
    }
}

/* What a page takes does not depend on its size or its content. */
static void test_memory(const char *path) {
    if (SANITIZED) {
        return;
    }
    for (int turn = 0; turn < 2 * PATTERN_COUNT + 2; ++turn) {
        const bool wide = turn >= 2 * PATTERN_COUNT; /* few pixels, and still not one for titellus */
        const int kind = wide ? PATTERN_STACKED : turn / 2;
        const pid_t child = fork();
        assert(child >= 0);
        if (child == 0) {
            picture p = {.kind = (pattern)kind, .unseen = turn % 2 == 0, .width = 2560U, .height = 3500U};
            if (wide) {
                p.width = turn % 2 == 0 ? 150000U : 4000000U;
                p.height = turn % 2 == 0 ? 300U : 1U;
            }
            rot_row_source source = {
                .width = p.width,
                .height = p.height,
                .has_unseen = p.unseen,
                .context = &p,
                .read = read_rows,
            };
            write_page(path, &source);
            struct rusage used = {0};
            if (getrusage(RUSAGE_SELF, &used) != 0 || used.ru_maxrss > MEMORY_LIMIT_KB) {
                fprintf(stderr, "pattern %d: %ld kB\n", turn, used.ru_maxrss);
                _exit(1);
            }
            _exit(0);
        }
        int status = 0;
        assert(waitpid(child, &status, 0) == child);
        assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        assert(unlink(path) == 0);
    }
}

int main(void) {
    const char *base = getenv("TMPDIR");
    char dir[1024];
    assert(snprintf(dir, sizeof dir, "%s/rotulus-jxl-XXXXXX", base != NULL ? base : "/tmp") < (int)sizeof dir);
    assert(mkdtemp(dir) != NULL);
    char path[1100];
    assert(snprintf(path, sizeof path, "%s/picture.jxl", dir) < (int)sizeof path);
    test_memory(path);
    test_shapes(path);
    test_several_groups(path);
    test_palettes(path);
    test_alpha(path);
    test_sizes(path);
    test_skewed_colours(path);
    test_level(path);
    test_large_file(path);
    test_wide_page(path);
    test_many_groups(path);
    test_failures(dir, path);
    assert(rmdir(dir) == 0);
    return 0;
}
