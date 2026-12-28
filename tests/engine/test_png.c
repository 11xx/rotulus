#define _POSIX_C_SOURCE 200809L

#include "engine/deflate.h"
#include "engine/writer.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/stat.h>
#include <unistd.h>

typedef enum pattern {
    PATTERN_FLAT = 0,
    PATTERN_NOISE,
    PATTERN_GRADIENT,
    PATTERN_RUNS, /* equal pixels in runs of every length around the longest match */
    PATTERN_TILES, /* a small picture repeated down and across */
    PATTERN_GRAIN, /* a gradient with a little noise */
    PATTERN_SPARSE, /* two values, one of them rare */
    PATTERN_STACKED, /* a different one of these every few rows */
} pattern;

enum {
    PATTERN_COUNT = PATTERN_STACKED + 1,
};

typedef struct picture {
    uint32_t width;
    uint32_t height;
    uint8_t *rgba;
    uint32_t next_row; /* rows must be asked for once, from top to bottom */
    uint32_t reads;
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
        return (uint8_t)mix(x / (80U + y % 12U) + y / 5U * 77U);
    case PATTERN_TILES:
        return (uint8_t)mix(x % 37U + y % 7U * 64U + c * 1024U);
    case PATTERN_GRAIN:
        return (uint8_t)(x / 5U + y / 7U + mix(x + y * 4099U + c * 65537U) % 5U);
    case PATTERN_SPARSE:
        return mix(x + y * 8191U) % 97U == 0U ? 255U : 0U;
    case PATTERN_STACKED:
        return pattern_byte((pattern)(y / 3U % PATTERN_STACKED), x, y, c);
    }
    return 0U;
}

static picture draw(pattern kind, uint32_t width, uint32_t height, bool unseen) {
    picture p = {.width = width, .height = height, .rgba = malloc((size_t)width * height * 4U)};
    assert(p.rgba != NULL);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            uint8_t *px = p.rgba + ((size_t)y * width + x) * 4U;
            for (uint32_t c = 0; c < 3U; ++c) {
                px[c] = pattern_byte(kind, x, y, c);
            }
            px[3] = 255U;
            if (unseen && (x + y) % 9U == 0U) {
                memset(px, 0, 4U);
            }
        }
    }
    return p;
}

static rot_status read_rows(void *context, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    picture *p = context;
    assert(y == p->next_row && rows > 0U && rows <= p->height - y);
    p->next_row += rows;
    p->reads += 1U;
    size_t row = (size_t)p->width * 4U;
    for (uint32_t i = 0; i < rows; ++i) {
        memcpy(rgba + i * stride, p->rgba + (y + i) * row, row);
    }
    return ROT_OK;
}

/* Returns the size of the file after both readers have found every pixel in it. */
static uint64_t check_picture(const char *path, pattern kind, uint32_t width, uint32_t height, bool unseen) {
    picture p = draw(kind, width, height, unseen);
    rot_row_source source = {
        .width = width,
        .height = height,
        .has_unseen = unseen,
        .context = &p,
        .read = read_rows,
    };
    assert(rot_picture_write(path, ROT_FMT_PNG, &source) == ROT_OK);
    assert(p.next_row == height);
    struct stat st = {0};
    assert(stat(path, &st) == 0);

    rot_image whole = {0};
    assert(rot_png_read(path, &whole) == ROT_OK);
    assert(whole.width == width && whole.height == height);
    assert(memcmp(whole.rgba, p.rgba, (size_t)width * height * 4U) == 0);
    rot_image_free(&whole);

    rot_picture *opened = NULL;
    rot_row_source rows = {0};
    assert(rot_picture_open(path, &opened, &rows) == ROT_OK);
    uint8_t *row = malloc((size_t)width * 4U);
    assert(row != NULL);
    for (uint32_t y = 0; y < height; y += 1U + height / 50U) {
        assert(rows.read(rows.context, y, 1U, row, (size_t)width * 4U) == ROT_OK);
        assert(memcmp(row, p.rgba + (size_t)y * width * 4U, (size_t)width * 4U) == 0);
    }
    free(row);
    rot_picture_close(opened);
    assert(unlink(path) == 0);
    free(p.rgba);
    return (uint64_t)st.st_size;
}

static void test_shapes(const char *path) {
    static const uint32_t shapes[][2] = {
        {1U, 1U},   {1U, 700U},   {2U, 3U},     {3U, 2U},      {5U, 9U},
        {700U, 1U}, {333U, 211U}, {640U, 480U}, {12000U, 30U}, {1000U, 1100U},
    };
    for (size_t i = 0; i < sizeof shapes / sizeof *shapes; ++i) {
        for (int kind = 0; kind < PATTERN_COUNT; ++kind) {
            (void)check_picture(path, (pattern)kind, shapes[i][0], shapes[i][1], false);
            (void)check_picture(path, (pattern)kind, shapes[i][0], shapes[i][1], true);
        }
    }
}

/* Rows stay unfiltered where pixels repeat and are filtered where they drift, and both show in the size. */
static void test_sizes(const char *path) {
    const uint64_t raw = UINT64_C(1000) * 800U * 3U;
    assert(check_picture(path, PATTERN_FLAT, 1000U, 800U, false) < raw / 200U);
    assert(check_picture(path, PATTERN_TILES, 1000U, 800U, false) < raw / 50U);
    assert(check_picture(path, PATTERN_GRADIENT, 1000U, 800U, false) < raw / 50U);
    assert(check_picture(path, PATTERN_GRAIN, 1000U, 800U, false) < raw * 45U / 100U);
    assert(check_picture(path, PATTERN_NOISE, 1000U, 800U, false) < raw + raw / 1000U);
}

static void test_checksum(void) {
    enum { LEN = 20000 };
    uint8_t *data = malloc(LEN);
    assert(data != NULL);
    for (size_t i = 0; i < LEN; ++i) {
        data[i] = (i < LEN / 2) ? 255U : (uint8_t)mix((uint32_t)i);
    }
    static const size_t lengths[] = {0U, 1U, 15U, 255U, 256U, 257U, 5376U, 5552U, 5633U, LEN};
    for (size_t k = 0; k < sizeof lengths / sizeof *lengths; ++k) {
        uint32_t low = 1U;
        uint32_t high = 0U;
        for (size_t i = 0; i < lengths[k]; ++i) {
            low = (low + data[i]) % 65521U;
            high = (high + low) % 65521U;
        }
        uint32_t whole = rot_adler32(1U, data, lengths[k]);
        assert(whole == (high << 16U | low));
        size_t half = lengths[k] / 3U;
        uint32_t second = rot_adler32(1U, data + half, lengths[k] - half);
        assert(rot_adler32_join(rot_adler32(1U, data, half), second, lengths[k] - half) == whole);
    }
    free(data);
}

int main(void) {
    const char *base = getenv("TMPDIR");
    char dir[1024];
    assert(snprintf(dir, sizeof dir, "%s/rotulus-png-XXXXXX", base != NULL ? base : "/tmp") < (int)sizeof dir);
    assert(mkdtemp(dir) != NULL);
    char path[1100];
    assert(snprintf(path, sizeof path, "%s/picture.png", dir) < (int)sizeof path);
    test_checksum();
    test_shapes(path);
    test_sizes(path);
    assert(rmdir(dir) == 0);
    return 0;
}
