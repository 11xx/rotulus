#define _POSIX_C_SOURCE 200809L

#include "engine/datamatrix.h"
#include "engine/mark.h"

#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct mem_source {
    const uint8_t *rgba;
    uint32_t width;
    uint32_t height;
    size_t stride;
    uint32_t max_rows_requested;
    uint32_t read_calls;
    rot_status fail_status;
} mem_source;

static rot_status mem_source_read(void *ctx, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    mem_source *ms = ctx;
    if (ms->fail_status != ROT_OK) {
        return ms->fail_status;
    }
    assert(y <= ms->height && rows <= ms->height - y);
    if (rows > ms->max_rows_requested) {
        ms->max_rows_requested = rows;
    }
    ms->read_calls++;
    size_t row_bytes = (size_t)ms->width * 4U;
    for (uint32_t r = 0; r < rows; ++r) {
        memcpy(rgba + (size_t)r * stride, ms->rgba + (size_t)(y + r) * ms->stride, row_bytes);
    }
    return ROT_OK;
}

static rot_row_source make_mem_source(mem_source *ms, const uint8_t *rgba, uint32_t width, uint32_t height,
                                      size_t stride) {
    *ms = (mem_source){
        .rgba = rgba,
        .width = width,
        .height = height,
        .stride = stride,
    };
    return (rot_row_source){
        .width = width,
        .height = height,
        .has_unseen = false,
        .context = ms,
        .read = mem_source_read,
    };
}

static void fill_synthetic_page(uint8_t *rgba, uint32_t width, uint32_t height, size_t stride, uint8_t seed) {
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t *row = rgba + (size_t)y * stride;
        for (uint32_t x = 0; x < width; ++x) {
            row[x * 4U + 0] = (uint8_t)((x * 3U + y * 5U + seed) & 0xFFU);
            row[x * 4U + 1] = (uint8_t)((x * 7U + y * 2U + seed * 3U) & 0xFFU);
            row[x * 4U + 2] = (uint8_t)((x + y * 11U + seed * 5U) & 0xFFU);
            row[x * 4U + 3] = 255U;
        }
    }
}

static void test_payload_roundtrip(void) {
    const rot_mark cases[] = {
        {.break_number = 0, .break_count = 0, .lost_frames = 0, .rows_above = 0},
        {.break_number = 1, .break_count = 1, .lost_frames = 0, .rows_above = 1},
        {.break_number = 1, .break_count = 2, .lost_frames = 3, .rows_above = 1440},
        {.break_number = 12, .break_count = 99, .lost_frames = 54321, .rows_above = 98765432},
        {.break_number = UINT32_MAX, .break_count = UINT32_MAX, .lost_frames = UINT32_MAX, .rows_above = UINT32_MAX},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        char buf[128];
        memset(buf, 'X', sizeof buf);
        assert(rot_mark_encode(&cases[i], buf, sizeof buf));
        size_t len = strlen(buf);
        /* Exact boundary capacity succeeds; one byte short fails without touching buffer. */
        char exact[128];
        assert(rot_mark_encode(&cases[i], exact, len + 1U));
        assert(strcmp(exact, buf) == 0);
        char guard[128];
        memset(guard, 'Z', sizeof guard);
        assert(!rot_mark_encode(&cases[i], guard, len));
        assert(guard[0] == 'Z');

        rot_mark decoded = {0};
        assert(rot_mark_decode(buf, &decoded));
        assert(decoded.break_number == cases[i].break_number);
        assert(decoded.break_count == cases[i].break_count);
        assert(decoded.lost_frames == cases[i].lost_frames);
        assert(decoded.rows_above == cases[i].rows_above);
    }

    /* Unknown later fields must not break decoding. */
    rot_mark m = {0};
    assert(rot_mark_decode("rotulus:1:break=2/5;lost=4;above=3200;future=hello;v=99", &m));
    assert(m.break_number == 2 && m.break_count == 5 && m.lost_frames == 4 && m.rows_above == 3200);
    assert(rot_mark_decode("rotulus:1:extra=1;above=10;lost=0;break=1/1", &m));
    assert(m.break_number == 1 && m.break_count == 1 && m.lost_frames == 0 && m.rows_above == 10);

    /* Invalid payloads must fail and leave out unchanged. */
    const char *bad[] = {
        "",
        "rotulus:2:break=1/2;lost=3;above=10",
        "rotulus:1:",
        "rotulus:1:break=1/2;lost=3",
        "rotulus:1:break=1;lost=3;above=10",
        "rotulus:1:break=1/2/3;lost=3;above=10",
        "rotulus:1:break=-1/2;lost=3;above=10",
        "rotulus:1:break=1/2;lost=4294967296;above=10",
        "rotulus:1:break=1/2;lost=3;above=10;",
        "rotulus:1:break=1/2;;lost=3;above=10",
        "rotulus:1:break=1/2;lost=3;lost=4;above=10",
        "rotulus:1:break=1/2;lost=3x;above=10",
        "rotulus:1:break=1/2;lost=3;above=10;bad",
        "rotulus:1:break=1/2;lost=3;above=10;x=\x01",
    };
    const rot_mark sentinel = {.break_number = 7, .break_count = 8, .lost_frames = 9, .rows_above = 10};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        rot_mark out = sentinel;
        assert(!rot_mark_decode(bad[i], &out));
        assert(out.break_number == sentinel.break_number && out.rows_above == sentinel.rows_above);
    }
    assert(!rot_mark_encode(NULL, (char[16]){0}, 16));
    assert(!rot_mark_encode(&sentinel, NULL, 16));
    assert(!rot_mark_encode(&sentinel, (char[16]){0}, 0));
    assert(!rot_mark_decode(NULL, &m));
    assert(!rot_mark_decode("rotulus:1:break=1/2;lost=3;above=10", NULL));
}

static void test_datamatrix_integrity(void) {
    const char *samples[] = {
        "AB",
        "ABCD",
        "rotulus",
        "ABCDEFGHIJ",
        "rotulus:1:break=1/2;lost=3;above=1440",
        "rotulus:1:break=4294967295/4294967295;lost=4294967295;above=4294967295",
    };
    for (size_t i = 0; i < sizeof samples / sizeof samples[0]; ++i) {
        rot_dm_symbol sym = {0};
        assert(rot_dm_encode(samples[i], strlen(samples[i]), &sym));
        char out[128] = {0};
        size_t out_len = 0;
        assert(rot_dm_decode(&sym, out, sizeof out, &out_len));
        assert(out_len == strlen(samples[i]) && strcmp(out, samples[i]) == 0);

        /* Flipping any single module must fail verification (finder, clock, data, ECC or corner). */
        for (size_t m = 0; m < (size_t)sym.rows * sym.cols; ++m) {
            sym.modules[m] ^= 1U;
            char bad[128];
            size_t bad_len = 0;
            assert(!rot_dm_decode(&sym, bad, sizeof bad, &bad_len));
            sym.modules[m] ^= 1U;
        }
    }
}

static double elapsed_ms(struct timespec t0, struct timespec t1) {
    return ((double)(t1.tv_sec - t0.tv_sec) * 1e3) + ((double)(t1.tv_nsec - t0.tv_nsec) * 1e-6);
}

static void test_draw_font_cache(void) {
    const rot_mark mark = {.break_number = 1, .break_count = 2, .lost_frames = 3, .rows_above = 1440};
    uint32_t w = 900U;
    uint32_t h = rot_mark_height(w, 1.0);
    size_t stride = (size_t)w * 4U;
    uint8_t *first = malloc((size_t)h * stride);
    uint8_t *second = malloc((size_t)h * stride);
    assert(first != NULL && second != NULL);

    struct timespec t0, t1, t2;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    assert(rot_mark_draw(&mark, w, 1.0, first, stride) == ROT_OK);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    for (int i = 0; i < 10; ++i) {
        assert(rot_mark_draw(&mark, w, 1.0, second, stride) == ROT_OK);
    }
    clock_gettime(CLOCK_MONOTONIC, &t2);

    assert(memcmp(first, second, (size_t)h * stride) == 0);
    double first_ms = elapsed_ms(t0, t1);
    double avg_next_ms = elapsed_ms(t1, t2) / 10.0;
    printf("draw latency (900x%u @1.0): 1st=%.2f ms, subsequent avg=%.2f ms\n", h, first_ms, avg_next_ms);

    free(first);
    free(second);
}

static void test_scales_and_single_pixel_flip(void) {
    const double scales[] = {1.0, 1.25, 1.5, 2.0, 2.5, 3.0};
    const rot_mark mark = {.break_number = 2, .break_count = 4, .lost_frames = 5, .rows_above = 2880};

    for (size_t i = 0; i < sizeof scales / sizeof scales[0]; ++i) {
        uint32_t w = 900U;
        uint32_t bar_h = rot_mark_height(w, scales[i]);
        assert(bar_h >= 80U && bar_h <= 240U);
        uint32_t top_pad = 37U;
        uint32_t bot_pad = 43U;
        uint32_t total_h = top_pad + bar_h + bot_pad;
        size_t stride = (size_t)w * 4U;
        uint8_t *img = malloc((size_t)total_h * stride);
        assert(img != NULL);
        fill_synthetic_page(img, w, total_h, stride, (uint8_t)(i + 1U));

        assert(rot_mark_draw(&mark, w, scales[i], img + (size_t)top_pad * stride, stride) == ROT_OK);

        /* Verify every bar pixel is opaque. */
        for (uint32_t y = 0; y < bar_h; ++y) {
            const uint8_t *row = img + (size_t)(top_pad + y) * stride;
            for (uint32_t x = 0; x < w; ++x) {
                assert(row[x * 4U + 3] == 255U);
            }
        }

        mem_source ms;
        rot_row_source src = make_mem_source(&ms, img, w, total_h, stride);
        rot_mark_found *found = NULL;
        size_t count = 0;
        assert(rot_marks_find(&src, &found, &count) == ROT_OK);
        assert(count == 1U);
        assert(found[0].rows.y0 == top_pad && found[0].rows.y1 == top_pad + bar_h);
        assert(found[0].mark.break_number == mark.break_number);
        assert(found[0].mark.break_count == mark.break_count);
        assert(found[0].mark.lost_frames == mark.lost_frames);
        assert(found[0].mark.rows_above == mark.rows_above);
        rot_marks_free(found);

        /* Flip one pixel in the Data Matrix plate (quiet zone and interior): must not report intact. */
        uint32_t mod_px = bar_h / 40U;
        uint32_t plate_x = (w >= 200U * mod_px ? 8U : 6U) * mod_px;
        uint32_t plate_y = (bar_h - 30U * mod_px) / 2U;
        const uint32_t probe_offsets[][2] = {
            {0U, 0U}, /* quiet zone corner */
            {3U * mod_px, 3U * mod_px}, /* symbol top-left finder */
            {15U * mod_px, 15U * mod_px}, /* interior data/ECC module */
            {26U * mod_px, 26U * mod_px}, /* bottom-right symbol area */
        };
        for (size_t p = 0; p < sizeof probe_offsets / sizeof probe_offsets[0]; ++p) {
            uint32_t fx = plate_x + probe_offsets[p][0];
            uint32_t fy = top_pad + plate_y + probe_offsets[p][1];
            uint8_t *px = img + (size_t)fy * stride + (size_t)fx * 4U;
            px[0] ^= 0xFFU;
            found = NULL;
            count = 99U;
            assert(rot_marks_find(&src, &found, &count) == ROT_OK);
            assert(count == 0U && found == NULL);
            px[0] ^= 0xFFU;
        }

        /* Flip one pixel in the outer pale edge and inner dark ink border: neither may report intact. */
        uint8_t *edge_px = img + (size_t)top_pad * stride + (size_t)(w / 3U) * 4U;
        edge_px[1] ^= 0x55U;
        found = NULL;
        count = 99U;
        assert(rot_marks_find(&src, &found, &count) == ROT_OK);
        assert(count == 0U && found == NULL);
        edge_px[1] ^= 0x55U;

        uint32_t b = mod_px / 2U;
        uint8_t *ink_px = img + (size_t)(top_pad + b) * stride + (size_t)(w / 2U) * 4U;
        ink_px[0] ^= 0x55U;
        found = NULL;
        count = 99U;
        assert(rot_marks_find(&src, &found, &count) == ROT_OK);
        assert(count == 0U && found == NULL);

        free(img);
    }
}

static void test_max_payload_bar(void) {
    /* Extreme UINT32_MAX payload uses 32x32 symbol and still round-trips cleanly. */
    const rot_mark big = {
        .break_number = UINT32_MAX,
        .break_count = UINT32_MAX,
        .lost_frames = UINT32_MAX,
        .rows_above = UINT32_MAX,
    };
    uint32_t w = 320U;
    uint32_t h = rot_mark_height(w, 1.0);
    size_t stride = (size_t)w * 4U;
    uint8_t *buf = malloc((size_t)h * stride);
    assert(buf != NULL);
    assert(rot_mark_draw(&big, w, 1.0, buf, stride) == ROT_OK);
    mem_source ms;
    rot_row_source src = make_mem_source(&ms, buf, w, h, stride);
    rot_mark_found *found = NULL;
    size_t count = 0;
    assert(rot_marks_find(&src, &found, &count) == ROT_OK);
    assert(count == 1U && found[0].mark.rows_above == UINT32_MAX && found[0].mark.break_number == UINT32_MAX);
    free(found);
    free(buf);
}

static void test_two_bars_and_embedded_picture(void) {
    uint32_t w = 900U;
    uint32_t bar_h = rot_mark_height(w, 1.0);
    /* Place second bar across a band boundary (> 512 rows) to exercise straddling refill. */
    uint32_t y_first = 120U;
    uint32_t y_second = 490U;
    uint32_t total_h = y_second + bar_h + 140U;
    size_t stride = (size_t)w * 4U;
    uint8_t *img = malloc((size_t)total_h * stride);
    assert(img != NULL);
    fill_synthetic_page(img, w, total_h, stride, 19U);

    const rot_mark m1 = {.break_number = 1, .break_count = 2, .lost_frames = 3, .rows_above = 120};
    const rot_mark m2 = {.break_number = 2, .break_count = 2, .lost_frames = 7, .rows_above = 410};
    assert(rot_mark_draw(&m1, w, 1.0, img + (size_t)y_first * stride, stride) == ROT_OK);
    assert(rot_mark_draw(&m2, w, 1.0, img + (size_t)y_second * stride, stride) == ROT_OK);

    mem_source ms;
    rot_row_source src = make_mem_source(&ms, img, w, total_h, stride);
    rot_mark_found *found = NULL;
    size_t count = 0;
    assert(rot_marks_find(&src, &found, &count) == ROT_OK);
    assert(count == 2U);
    assert(found[0].rows.y0 == y_first && found[0].rows.y1 == y_first + bar_h);
    assert(found[0].mark.break_number == 1 && found[0].mark.lost_frames == 3 && found[0].mark.rows_above == 120);
    assert(found[1].rows.y0 == y_second && found[1].rows.y1 == y_second + bar_h);
    assert(found[1].mark.break_number == 2 && found[1].mark.lost_frames == 7 && found[1].mark.rows_above == 410);
    free(found);

    /* Now draw a narrower bar embedded at an offset inside the page (not full width): must NOT be reported. */
    fill_synthetic_page(img, w, total_h, stride, 23U);
    uint32_t sub_w = 480U;
    uint32_t sub_h = rot_mark_height(sub_w, 1.0);
    uint8_t *sub = malloc((size_t)sub_h * (size_t)sub_w * 4U);
    assert(sub != NULL);
    assert(rot_mark_draw(&m1, sub_w, 1.0, sub, (size_t)sub_w * 4U) == ROT_OK);

    /* Embedded at x = 150 (offset) and also at x = 0 (left-aligned, still not full width). */
    for (uint32_t r = 0; r < sub_h; ++r) {
        memcpy(img + (size_t)(100U + r) * stride + 150U * 4U, sub + (size_t)r * sub_w * 4U, (size_t)sub_w * 4U);
        memcpy(img + (size_t)(300U + r) * stride, sub + (size_t)r * sub_w * 4U, (size_t)sub_w * 4U);
    }
    found = NULL;
    count = 99U;
    assert(rot_marks_find(&src, &found, &count) == ROT_OK);
    assert(count == 0U && found == NULL);

    free(sub);
    free(img);
}

static void test_width_thresholds_and_determinism(void) {
    const rot_mark mark = {.break_number = 1, .break_count = 3, .lost_frames = 1, .rows_above = 512};
    const uint32_t widths[] = {1U, 2U, 3U, 4U, 15U, 16U, 40U, 79U, 80U, 120U, 239U, 240U, 320U, 400U, 900U, 8000U};

    for (size_t i = 0; i < sizeof widths / sizeof widths[0]; ++i) {
        uint32_t w = widths[i];
        uint32_t h = rot_mark_height(w, 1.0);
        assert(h > 0U);
        /* Add 16 bytes of stride padding and verify drawing twice yields identical bytes without clobbering padding. */
        size_t stride = (size_t)w * 4U + 16U;
        uint8_t *a = malloc((size_t)h * stride);
        uint8_t *b = malloc((size_t)h * stride);
        assert(a != NULL && b != NULL);
        memset(a, 0xA5, (size_t)h * stride);
        memset(b, 0xA5, (size_t)h * stride);

        assert(rot_mark_draw(&mark, w, 1.0, a, stride) == ROT_OK);
        assert(rot_mark_draw(&mark, w, 1.0, b, stride) == ROT_OK);
        assert(memcmp(a, b, (size_t)h * stride) == 0);
        for (uint32_t y = 0; y < h; ++y) {
            for (size_t pad = 0; pad < 16U; ++pad) {
                assert(a[(size_t)y * stride + (size_t)w * 4U + pad] == 0xA5U);
            }
        }

        mem_source ms;
        rot_row_source src = make_mem_source(&ms, a, w, h, stride);
        rot_mark_found *found = NULL;
        size_t count = 0;
        assert(rot_marks_find(&src, &found, &count) == ROT_OK);
        if (w < 80U) {
            assert(count == 0U && found == NULL);
        } else {
            assert(count == 1U);
            assert(found[0].rows.y0 == 0U && found[0].rows.y1 == h);
            assert(found[0].mark.rows_above == 512U && found[0].mark.lost_frames == 1U);
        }
        free(found);
        free(a);
        free(b);
    }

    /* Check maximum width at maximum scale (8000 px, scale 3.0) too. */
    uint32_t h_max = rot_mark_height(8000U, 3.0);
    assert(h_max == 240U);
    size_t stride_max = 8000U * 4U;
    uint8_t *wide = malloc((size_t)h_max * stride_max);
    assert(wide != NULL);
    assert(rot_mark_draw(&mark, 8000U, 3.0, wide, stride_max) == ROT_OK);
    mem_source ms;
    rot_row_source src = make_mem_source(&ms, wide, 8000U, h_max, stride_max);
    rot_mark_found *found = NULL;
    size_t count = 0;
    assert(rot_marks_find(&src, &found, &count) == ROT_OK);
    assert(count == 1U && found[0].rows.y1 == 240U);
    free(found);
    free(wide);
}

typedef struct bench_source {
    uint32_t width;
    uint32_t height;
    uint32_t max_rows;
    uint32_t calls;
    uint8_t *template_row;
} bench_source;

static rot_status bench_read(void *ctx, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    bench_source *bs = ctx;
    assert(y <= bs->height && rows <= bs->height - y);
    if (rows > bs->max_rows) {
        bs->max_rows = rows;
    }
    bs->calls++;
    size_t row_bytes = (size_t)bs->width * 4U;
    for (uint32_t r = 0; r < rows; ++r) {
        uint8_t *dst = rgba + (size_t)r * stride;
        memcpy(dst, bs->template_row, row_bytes);
        dst[0] = (uint8_t)((y + r) & 0xFFU);
    }
    return ROT_OK;
}

static void test_band_streaming_100mb(void) {
    /* 2560 x 10240 RGBA = 104,857,600 bytes (100 MiB) of rows with no bar. */
    uint32_t w = 2560U;
    uint32_t h = 10240U;
    uint8_t *row = malloc((size_t)w * 4U);
    assert(row != NULL);
    for (uint32_t x = 0; x < w; ++x) {
        row[x * 4U + 0] = (uint8_t)(x & 0xFFU);
        row[x * 4U + 1] = 200U;
        row[x * 4U + 2] = 210U;
        row[x * 4U + 3] = 255U;
    }

    bench_source bs = {.width = w, .height = h, .template_row = row};
    rot_row_source src = {
        .width = w,
        .height = h,
        .has_unseen = false,
        .context = &bs,
        .read = bench_read,
    };

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    rot_mark_found *found = NULL;
    size_t count = 99U;
    assert(rot_marks_find(&src, &found, &count) == ROT_OK);
    clock_gettime(CLOCK_MONOTONIC, &t1);

    assert(count == 0U && found == NULL);
    assert(bs.max_rows > 0U && bs.max_rows <= 512U);
    assert(bs.calls >= h / 512U);

    double ms = ((double)(t1.tv_sec - t0.tv_sec) * 1e3) + ((double)(t1.tv_nsec - t0.tv_nsec) * 1e-6);
    printf("100 MiB scan (%ux%u, max band %u rows, %u reads): %.2f ms\n", w, h, bs.max_rows, bs.calls, ms);
    free(row);
}

static void test_error_paths(void) {
    const rot_mark m = {.break_number = 1, .break_count = 1, .lost_frames = 0, .rows_above = 0};
    uint8_t small[16] = {0};

    assert(rot_mark_height(0U, 1.0) == 0U);
    assert(rot_mark_height(900U, 0.0) == 0U);
    assert(rot_mark_height(900U, -1.0) == 0U);
    assert(rot_mark_height(900U, NAN) == 0U);
    assert(rot_mark_height(900U, INFINITY) == 0U);

    assert(rot_mark_draw(NULL, 100U, 1.0, small, 400U) == ROT_ERR_INVALID_ARG);
    assert(rot_mark_draw(&m, 100U, 1.0, NULL, 400U) == ROT_ERR_INVALID_ARG);
    assert(rot_mark_draw(&m, 0U, 1.0, small, 400U) == ROT_ERR_INVALID_ARG);
    assert(rot_mark_draw(&m, 100U, 0.0, small, 400U) == ROT_ERR_INVALID_ARG);
    assert(rot_mark_draw(&m, 100U, 1.0, small, 100U) == ROT_ERR_INVALID_ARG);

    rot_mark_found *found = NULL;
    size_t count = 0;
    assert(rot_marks_find(NULL, &found, &count) == ROT_ERR_INVALID_ARG);
    rot_row_source empty = {.width = 0, .height = 0, .read = mem_source_read};
    assert(rot_marks_find(&empty, &found, &count) == ROT_OK && found == NULL && count == 0U);

    mem_source ms = {.width = 200U, .height = 200U, .fail_status = ROT_ERR_IO};
    rot_row_source failing = {.width = 200U, .height = 200U, .context = &ms, .read = mem_source_read};
    assert(rot_marks_find(&failing, &found, &count) == ROT_ERR_IO);
    rot_marks_free(NULL);
}

typedef struct draw_worker_arg {
    uint32_t width;
    double scale;
    rot_mark mark;
    const uint8_t *expected;
    size_t bytes;
} draw_worker_arg;

static void *draw_worker_main(void *opaque) {
    const draw_worker_arg *arg = opaque;
    size_t stride = (size_t)arg->width * 4U;
    uint8_t *buf = malloc(arg->bytes);
    assert(buf != NULL);
    for (int i = 0; i < 4; ++i) {
        assert(rot_mark_draw(&arg->mark, arg->width, arg->scale, buf, stride) == ROT_OK);
        assert(memcmp(buf, arg->expected, arg->bytes) == 0);
    }
    free(buf);
    return NULL;
}

static void test_concurrent_draw(void) {
    const uint32_t widths[8] = {320U, 640U, 900U, 1200U, 900U, 480U, 1024U, 800U};
    const double scales[8] = {1.0, 1.5, 1.0, 2.0, 2.0, 1.0, 1.25, 1.5};
    draw_worker_arg args[8];
    uint8_t *refs[8];
    pthread_t threads[8];

    for (size_t i = 0; i < 8U; ++i) {
        rot_mark m = {
            .break_number = (uint32_t)(i + 1U),
            .break_count = 8U,
            .lost_frames = (uint32_t)(i * 2U),
            .rows_above = (uint32_t)(1000U + i * 250U),
        };
        uint32_t h = rot_mark_height(widths[i], scales[i]);
        size_t stride = (size_t)widths[i] * 4U;
        size_t bytes = (size_t)h * stride;
        refs[i] = malloc(bytes);
        assert(refs[i] != NULL);
        assert(rot_mark_draw(&m, widths[i], scales[i], refs[i], stride) == ROT_OK);
        args[i] = (draw_worker_arg){
            .width = widths[i],
            .scale = scales[i],
            .mark = m,
            .expected = refs[i],
            .bytes = bytes,
        };
    }
    for (size_t i = 0; i < 8U; ++i) {
        assert(pthread_create(&threads[i], NULL, draw_worker_main, &args[i]) == 0);
    }
    for (size_t i = 0; i < 8U; ++i) {
        assert(pthread_join(threads[i], NULL) == 0);
        free(refs[i]);
    }
}

static void test_embedded_nul_payload_rejected(void) {
    uint32_t w = 320U;
    uint32_t h = rot_mark_height(w, 1.0);
    size_t stride = (size_t)w * 4U;
    uint8_t *buf = malloc((size_t)h * stride);
    assert(buf != NULL);

    const rot_mark valid = {.break_number = 1, .break_count = 1, .lost_frames = 0, .rows_above = 0};
    assert(rot_mark_draw(&valid, w, 1.0, buf, stride) == ROT_OK);

    static const char spoof[] = "rotulus:1:break=1/1;lost=0;above=0\0EXTRA";
    size_t spoof_len = sizeof spoof - 1U;
    rot_dm_symbol sym = {0};
    assert(rot_dm_encode(spoof, spoof_len, &sym));
    char decoded[128] = {0};
    size_t decoded_len = 0;
    assert(rot_dm_decode(&sym, decoded, sizeof decoded, &decoded_len));
    assert(decoded_len == spoof_len && strlen(decoded) < decoded_len);

    /* Overwrite the Data Matrix plate with the embedded-NUL symbol. */
    uint32_t mod_px = h / 40U;
    uint32_t plate_mod = sym.cols <= 26U ? 30U : 34U;
    uint32_t plate_size = plate_mod * mod_px;
    uint32_t plate_x = 6U * mod_px;
    uint32_t plate_y = (h - plate_size) / 2U;
    for (uint32_t y = plate_y; y < plate_y + plate_size; ++y) {
        uint8_t *row = buf + (size_t)y * stride;
        for (uint32_t x = plate_x; x < plate_x + plate_size; ++x) {
            row[(size_t)x * 4U + 0U] = 255U;
            row[(size_t)x * 4U + 1U] = 255U;
            row[(size_t)x * 4U + 2U] = 255U;
            row[(size_t)x * 4U + 3U] = 255U;
        }
    }
    uint32_t dm_x = plate_x + ((plate_mod - sym.cols) / 2U) * mod_px;
    uint32_t dm_y = plate_y + ((plate_mod - sym.rows) / 2U) * mod_px;
    for (uint8_t r = 0; r < sym.rows; ++r) {
        for (uint8_t c = 0; c < sym.cols; ++c) {
            if (rot_dm_get(&sym, r, c) == 0U) {
                continue;
            }
            for (uint32_t dy = 0; dy < mod_px; ++dy) {
                uint8_t *row = buf + (size_t)(dm_y + r * mod_px + dy) * stride;
                for (uint32_t dx = 0; dx < mod_px; ++dx) {
                    uint32_t x = dm_x + c * mod_px + dx;
                    row[(size_t)x * 4U + 0U] = 28U;
                    row[(size_t)x * 4U + 1U] = 32U;
                    row[(size_t)x * 4U + 2U] = 38U;
                    row[(size_t)x * 4U + 3U] = 255U;
                }
            }
        }
    }

    mem_source ms;
    rot_row_source src = make_mem_source(&ms, buf, w, h, stride);
    rot_mark_found *found = NULL;
    size_t count = 99U;
    assert(rot_marks_find(&src, &found, &count) == ROT_OK);
    assert(count == 0U && found == NULL);
    free(buf);
}

typedef struct wide_adv_source {
    uint32_t width;
    uint32_t height;
    uint32_t bar_y;
    uint32_t bar_h;
    const uint8_t *bar_rgba;
    uint64_t total_rows_read;
} wide_adv_source;

static rot_status wide_adv_read(void *ctx, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    wide_adv_source *ws = ctx;
    ws->total_rows_read += rows;
    size_t row_bytes = (size_t)ws->width * 4U;
    for (uint32_t r = 0; r < rows; ++r) {
        uint32_t gy = y + r;
        uint8_t *dst = rgba + (size_t)r * stride;
        if (gy >= ws->bar_y && gy < ws->bar_y + ws->bar_h) {
            memcpy(dst, ws->bar_rgba + (size_t)(gy - ws->bar_y) * row_bytes, row_bytes);
            continue;
        }
        /* Alternate outer_edge and ink rows to trigger candidate edges on every even row. */
        uint8_t c0 = ((gy & 1U) == 0U) ? 250U : 28U;
        uint8_t c1 = ((gy & 1U) == 0U) ? 248U : 32U;
        uint8_t c2 = ((gy & 1U) == 0U) ? 244U : 38U;
        for (uint32_t x = 0; x < ws->width; ++x) {
            dst[(size_t)x * 4U + 0U] = c0;
            dst[(size_t)x * 4U + 1U] = c1;
            dst[(size_t)x * 4U + 2U] = c2;
            dst[(size_t)x * 4U + 3U] = 255U;
        }
    }
    return ROT_OK;
}

static void test_wide_image_sliding_band(void) {
    uint32_t w = 5000U;
    uint32_t h = 800U;
    uint32_t bar_y = 350U;
    uint32_t bar_h = rot_mark_height(w, 1.0);
    size_t stride = (size_t)w * 4U;
    uint8_t *bar = malloc((size_t)bar_h * stride);
    assert(bar != NULL);

    const rot_mark m = {.break_number = 1, .break_count = 1, .lost_frames = 2, .rows_above = 350};
    assert(rot_mark_draw(&m, w, 1.0, bar, stride) == ROT_OK);

    wide_adv_source ws = {.width = w, .height = h, .bar_y = bar_y, .bar_h = bar_h, .bar_rgba = bar};
    rot_row_source src = {.width = w, .height = h, .has_unseen = false, .context = &ws, .read = wide_adv_read};
    rot_mark_found *found = NULL;
    size_t count = 0;
    assert(rot_marks_find(&src, &found, &count) == ROT_OK);
    assert(count == 1U && found[0].rows.y0 == bar_y && found[0].rows.y1 == bar_y + bar_h);
    assert(found[0].mark.lost_frames == 2U);
    /* Sliding carry ensures every row is read at most once despite adversarial candidate edges. */
    assert(ws.total_rows_read == h);

    rot_marks_free(found);
    free(bar);
}

int main(void) {
    test_payload_roundtrip();
    test_datamatrix_integrity();
    test_draw_font_cache();
    test_scales_and_single_pixel_flip();
    test_max_payload_bar();
    test_two_bars_and_embedded_picture();
    test_width_thresholds_and_determinism();
    test_band_streaming_100mb();
    test_concurrent_draw();
    test_embedded_nul_payload_rejected();
    test_wide_image_sliding_band();
    test_error_paths();
    printf("test_mark: all tests passed\n");
    return 0;
}
