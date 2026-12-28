#define _POSIX_C_SOURCE 200809L

#include "engine/deflate.h"
#include "engine/writer.h"

#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/resource.h>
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
static void check_failure(const char *dir, const char *path, failure kind, rot_status expected) {
    failing_source f = {.picture = draw(PATTERN_NOISE, 1200U, 1500U, false), .kind = kind, .rows = 700U};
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
        struct rlimit small = {.rlim_cur = 1500000U, .rlim_max = before.rlim_max};
        assert(setrlimit(RLIMIT_FSIZE, &small) == 0);
    }
    assert(rot_picture_write_cancel(path, ROT_FMT_PNG, &source, cancelled_midway, &f) == expected);
    assert(setrlimit(RLIMIT_FSIZE, &before) == 0);
    assert(f.picture.next_row < f.picture.height || kind == FAIL_SPACE);
    struct stat st = {0};
    assert(stat(path, &st) == 0 && st.st_size == 4);
    assert(unlink(path) == 0);
    assert(rmdir(dir) == 0 && mkdir(dir, 0700) == 0);
    free(f.picture.rgba);
}

/* An encoder counts the bytes it was given after a table of 2^15 words, and clears the table before the count could
 * wrap. Pieces do not depend on earlier ones, so each must come out as a fresh encoder writes it. */
static void test_counter_near_its_end(void) {
    enum { LEN = 60000, COUNTER = 1 << 15 };
    uint8_t *data = malloc(LEN);
    uint8_t *fresh = malloc(rot_deflate_bound(LEN));
    uint8_t *again = malloc(rot_deflate_bound(LEN));
    void *memory = malloc(rot_deflate_size());
    assert(data != NULL && fresh != NULL && again != NULL && memory != NULL);
    for (uint32_t i = 0; i < LEN; ++i) {
        data[i] = (uint8_t)mix(i % 5000U / 3U);
    }
    rot_deflate *d = rot_deflate_init(memory);
    size_t size = rot_deflate_encode(d, data, LEN, 3U, 300U, false, fresh);
    assert(size < LEN);
    uint8_t *counter = (uint8_t *)memory + COUNTER * sizeof(uint32_t);
    uint32_t count = 0U;
    memcpy(&count, counter, sizeof count);
    assert(count == LEN);
    count = UINT32_MAX - 2U * ROT_DEFLATE_MAX_INPUT - LEN;
    memcpy(counter, &count, sizeof count);
    for (int piece = 0; piece < 4; ++piece) {
        assert(rot_deflate_encode(d, data, LEN, 3U, 300U, false, again) == size);
        assert(memcmp(again, fresh, size) == 0);
    }
    memcpy(&count, counter, sizeof count);
    assert(count <= 3U * LEN);
    free(memory);
    free(again);
    free(fresh);
    free(data);
}

static void test_failures(const char *dir, const char *path) {
    assert(signal(SIGXFSZ, SIG_IGN) != SIG_ERR);
    for (int turn = 0; turn < 5; ++turn) {
        check_failure(dir, path, FAIL_READ, ROT_ERR_OVERFLOW);
        check_failure(dir, path, FAIL_CANCEL, ROT_ERR_CANCELLED);
        check_failure(dir, path, FAIL_SPACE, ROT_ERR_NO_SPACE);
    }
}

/* Eight bits a channel, RGB or RGBA, and no chunk but the three every PNG needs. */
static void test_chunks(const char *path, bool unseen) {
    picture p = draw(PATTERN_STACKED, 700U, 900U, unseen);
    rot_row_source source = {.width = 700U, .height = 900U, .has_unseen = unseen, .context = &p, .read = read_rows};
    assert(rot_picture_write(path, ROT_FMT_PNG, &source) == ROT_OK);
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL && fseek(fp, 8L, SEEK_SET) == 0);
    uint8_t head[8];
    size_t index = 0;
    bool ended = false;
    while (fread(head, 1U, sizeof head, fp) == sizeof head) {
        assert(!ended);
        uint32_t len = (uint32_t)head[0] << 24U | (uint32_t)head[1] << 16U | (uint32_t)head[2] << 8U | head[3];
        ended = memcmp(head + 4, "IEND", 4U) == 0;
        assert(ended || memcmp(head + 4, (index == 0U) ? "IHDR" : "IDAT", 4U) == 0);
        if (index == 0U) {
            uint8_t fields[13];
            assert(len == sizeof fields && fread(fields, 1U, sizeof fields, fp) == sizeof fields);
            const uint8_t expected[5] = {8U, unseen ? 6U : 2U, 0U, 0U, 0U};
            assert(memcmp(fields + 8, expected, sizeof expected) == 0);
            len = 0;
        }
        assert(fseek(fp, (long)len + 4L, SEEK_CUR) == 0);
        index += 1U;
    }
    assert(ended && index > 3U);
    fclose(fp);
    assert(unlink(path) == 0);
    free(p.rgba);
}

/* Byte counts that grow like Fibonacci numbers ask for codes longer than an encoder may write. */
static void test_skewed_bytes(const char *path) {
    enum { WIDTH = 400, HEIGHT = 300, BYTES = WIDTH * HEIGHT * 4 };
    picture p = {.width = WIDTH, .height = HEIGHT, .rgba = malloc(BYTES)};
    assert(p.rgba != NULL);
    size_t at = 0;
    for (uint32_t value = 0, count = 1, next = 1; at < BYTES; ++value) {
        for (uint32_t i = 0; i < count && at < BYTES; ++i) {
            p.rgba[at++] = (uint8_t)(value * 57U);
        }
        uint32_t sum = count + next;
        count = next;
        next = sum;
    }
    for (size_t i = BYTES; i > 1U; --i) {
        size_t j = mix((uint32_t)i) % i;
        uint8_t swap = p.rgba[i - 1U];
        p.rgba[i - 1U] = p.rgba[j];
        p.rgba[j] = swap;
    }
    rot_row_source source = {.width = WIDTH, .height = HEIGHT, .has_unseen = true, .context = &p, .read = read_rows};
    assert(rot_picture_write(path, ROT_FMT_PNG, &source) == ROT_OK);
    rot_image back = {0};
    assert(rot_png_read(path, &back) == ROT_OK);
    assert(memcmp(back.rgba, p.rgba, BYTES) == 0);
    rot_image_free(&back);
    free(p.rgba);
    assert(unlink(path) == 0);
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
    test_counter_near_its_end();
    test_shapes(path);
    test_sizes(path);
    test_chunks(path, false);
    test_chunks(path, true);
    test_skewed_bytes(path);
    test_failures(dir, path);
    assert(rmdir(dir) == 0);
    return 0;
}
