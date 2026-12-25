#define _POSIX_C_SOURCE 200809L

#include "engine/plane.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static uint32_t xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void fill_pattern(rot_plane *p, uint32_t seed) {
    uint32_t st = seed;
    for (uint32_t y = 0; y < p->height; ++y) {
        uint8_t *row = p->luma + (size_t)y * p->width;
        for (uint32_t x = 0; x < p->width; ++x) {
            uint32_t r = xorshift32(&st);
            row[x] = (uint8_t)((r & 0x7FU) + ((x * 3U + y * 5U) & 0x7FU));
        }
    }
}

static void test_alloc_and_equal(void) {
    rot_plane sentinel = {
        .width = 7,
        .height = 9,
        .luma = NULL,
    };
    assert(rot_plane_alloc(0, 10, &sentinel) == ROT_ERR_INVALID_ARG);
    assert(sentinel.width == 7 && sentinel.height == 9);
    assert(rot_plane_alloc(10, 0, &sentinel) == ROT_ERR_INVALID_ARG);
    assert(rot_plane_alloc(10, 10, NULL) == ROT_ERR_INVALID_ARG);

    rot_plane a = {0};
    rot_plane b = {0};
    assert(rot_plane_alloc(37, 29, &a) == ROT_OK);
    assert(rot_plane_alloc(37, 29, &b) == ROT_OK);
    assert(rot_plane_equal(&a, &b));
    assert(rot_plane_equal(&a, &a));
    assert(!rot_plane_equal(&a, NULL));
    assert(!rot_plane_equal(NULL, &b));

    a.luma[0] = 1;
    assert(!rot_plane_equal(&a, &b));
    b.luma[0] = 1;
    assert(rot_plane_equal(&a, &b));
    a.luma[(size_t)37 * 29 - 1] = 255;
    assert(!rot_plane_equal(&a, &b));

    rot_plane c = {0};
    assert(rot_plane_alloc(38, 29, &c) == ROT_OK);
    assert(!rot_plane_equal(&a, &c));

    rot_plane_free(&a);
    rot_plane_free(&a);
    rot_plane_free(&b);
    rot_plane_free(&c);
    rot_plane_free(NULL);
}

static void test_from_frame(void) {
    const uint32_t widths[] = {1, 15, 16, 17, 33, 65};
    for (size_t wi = 0; wi < sizeof widths / sizeof *widths; ++wi) {
        uint32_t w = widths[wi];
        uint32_t h = 5;
        size_t stride = (size_t)w * 4U + 12U;
        uint8_t *buf = calloc(h, stride);
        assert(buf != NULL);

        uint32_t st = 100U + (uint32_t)wi;
        for (uint32_t y = 0; y < h; ++y) {
            uint8_t *row = buf + (size_t)y * stride;
            for (uint32_t x = 0; x < w; ++x) {
                uint32_t v = xorshift32(&st);
                row[4U * x + 0] = (uint8_t)(v & 0xFFU);
                row[4U * x + 1] = (uint8_t)((v >> 8) & 0xFFU);
                row[4U * x + 2] = (uint8_t)((v >> 16) & 0xFFU);
                row[4U * x + 3] = (uint8_t)((v >> 24) & 0xFFU);
            }
        }
        buf[0] = 0;
        buf[1] = 0;
        buf[2] = 0;
        buf[3] = 200;
        if (w > 1) {
            buf[4] = 255;
            buf[5] = 255;
            buf[6] = 255;
            buf[7] = 0;
        }

        rot_plane p = {0};
        assert(rot_plane_alloc(w, h, &p) == ROT_OK);

        for (int bgr = 0; bgr < 2; ++bgr) {
            rot_frame fr = {
                .width = w,
                .height = h,
                .stride = stride,
                .pixels = buf,
                .bgr = bgr != 0,
            };
            rot_plane_from_frame(&fr, &p);
            for (uint32_t y = 0; y < h; ++y) {
                const uint8_t *row = buf + (size_t)y * stride;
                for (uint32_t x = 0; x < w; ++x) {
                    uint8_t r = bgr ? row[4U * x + 2] : row[4U * x + 0];
                    uint8_t g = row[4U * x + 1];
                    uint8_t b = bgr ? row[4U * x + 0] : row[4U * x + 2];
                    uint8_t want = (uint8_t)((77U * r + 150U * g + 29U * b) >> 8);
                    assert(p.luma[(size_t)y * w + x] == want);
                }
            }
        }

        rot_plane_free(&p);
        free(buf);
    }
}

static void test_compare_thresholds(void) {
    rot_plane a = {0};
    rot_plane b = {0};
    assert(rot_plane_alloc(16, 16, &a) == ROT_OK);
    assert(rot_plane_alloc(16, 16, &b) == ROT_OK);

    /* Flat and std == 3.0 are not textured. */
    memset(a.luma, 128, 256);
    memset(b.luma, 128, 256);
    rot_agreement g = rot_plane_compare(&a, NULL, &b, NULL, 0, 0);
    assert(g.overlap == 256 && g.textured == 0 && g.equal == 0 && g.alike == 0);

    for (uint32_t i = 0; i < 256; ++i) {
        a.luma[i] = (i & 1U) ? 106 : 100;
        b.luma[i] = a.luma[i];
    }
    g = rot_plane_compare(&a, NULL, &b, NULL, 0, 0);
    assert(g.overlap == 256 && g.textured == 0 && g.equal == 0 && g.alike == 0);

    /* std == 3.5 is textured, equal and alike. */
    for (uint32_t i = 0; i < 256; ++i) {
        a.luma[i] = (i & 1U) ? 107 : 100;
        b.luma[i] = a.luma[i];
    }
    g = rot_plane_compare(&a, NULL, &b, NULL, 0, 0);
    assert(g.overlap == 256 && g.textured == 1 && g.equal == 1 && g.alike == 1);

    /* Detail in only one plane: even with 248/256 equal pixels, neither equal nor alike. */
    memset(a.luma, 250, 256);
    memset(b.luma, 250, 256);
    for (uint32_t i = 0; i < 8; ++i) {
        a.luma[i] = 0;
    }
    g = rot_plane_compare(&a, NULL, &b, NULL, 0, 0);
    assert(g.textured == 1 && g.equal == 0 && g.alike == 0);
    g = rot_plane_compare(&b, NULL, &a, NULL, 0, 0);
    assert(g.textured == 1 && g.equal == 0 && g.alike == 0);

    /* 240/256 identical -> equal; 239/256 -> not equal. */
    fill_pattern(&a, 42);
    memcpy(b.luma, a.luma, 256);
    for (uint32_t i = 0; i < 16; ++i) {
        b.luma[i] = (uint8_t)(b.luma[i] ^ 1U);
    }
    g = rot_plane_compare(&a, NULL, &b, NULL, 0, 0);
    assert(g.textured == 1 && g.equal == 1 && g.alike == 1);
    b.luma[16] = (uint8_t)(b.luma[16] ^ 1U);
    g = rot_plane_compare(&a, NULL, &b, NULL, 0, 0);
    assert(g.textured == 1 && g.equal == 0 && g.alike == 1);

    /* Affine brightness change: 0 identical pixels, correlation 1.0 -> alike only. */
    for (uint32_t i = 0; i < 256; ++i) {
        b.luma[i] = (uint8_t)(20U + (a.luma[i] * 3U) / 4U);
    }
    g = rot_plane_compare(&a, NULL, &b, NULL, 0, 0);
    assert(g.textured == 1 && g.equal == 0 && g.alike == 1);

    /* Inverted contrast: correlation -1.0 -> not alike. */
    for (uint32_t i = 0; i < 256; ++i) {
        b.luma[i] = (uint8_t)(255U - a.luma[i]);
    }
    g = rot_plane_compare(&a, NULL, &b, NULL, 0, 0);
    assert(g.textured == 1 && g.equal == 0 && g.alike == 0);

    /* High-contrast 0/255 checkerboard: verifies no overflow in variance/correlation. */
    for (uint32_t i = 0; i < 256; ++i) {
        uint8_t v = ((i ^ (i >> 4)) & 1U) ? 255 : 0;
        a.luma[i] = v;
        b.luma[i] = v;
    }
    g = rot_plane_compare(&a, NULL, &b, NULL, 0, 0);
    assert(g.textured == 1 && g.equal == 1 && g.alike == 1);

    /* Controlled correlation around 0.6 using orthogonal +/-1 patterns. */
    for (uint32_t y = 0; y < 16; ++y) {
        for (uint32_t x = 0; x < 16; ++x) {
            double u = (x < 8) ? 1.0 : -1.0;
            double v = (y < 8) ? 1.0 : -1.0;
            a.luma[y * 16 + x] = (uint8_t)(128.0 + 40.0 * u);
            b.luma[y * 16 + x] = (uint8_t)llround(128.0 + 40.0 * (0.65 * u + 0.76 * v));
        }
    }
    g = rot_plane_compare(&a, NULL, &b, NULL, 0, 0);
    assert(g.textured == 1 && g.equal == 0 && g.alike == 1);

    for (uint32_t y = 0; y < 16; ++y) {
        for (uint32_t x = 0; x < 16; ++x) {
            double u = (x < 8) ? 1.0 : -1.0;
            double v = (y < 8) ? 1.0 : -1.0;
            b.luma[y * 16 + x] = (uint8_t)llround(128.0 + 40.0 * (0.55 * u + 0.835 * v));
        }
    }
    g = rot_plane_compare(&a, NULL, &b, NULL, 0, 0);
    assert(g.textured == 1 && g.equal == 0 && g.alike == 0);

    rot_plane_free(&a);
    rot_plane_free(&b);
}

static void test_compare_offsets_and_masks(void) {
    rot_plane page = {0};
    assert(rot_plane_alloc(120, 120, &page) == ROT_OK);
    fill_pattern(&page, 999);

    rot_plane a = {0};
    rot_plane b = {0};
    assert(rot_plane_alloc(64, 64, &a) == ROT_OK);
    assert(rot_plane_alloc(64, 64, &b) == ROT_OK);
    for (uint32_t y = 0; y < 64; ++y) {
        memcpy(a.luma + (size_t)y * 64, page.luma + (size_t)(y + 20) * 120 + 20, 64);
        memcpy(b.luma + (size_t)y * 64, page.luma + (size_t)(y + 33) * 120 + 11, 64);
    }

    /* Pixel (x, y) of b is at (x - 9, y + 13) of a. */
    rot_agreement g = rot_plane_compare(&a, NULL, &b, NULL, -9, 13);
    assert(g.overlap == (uint64_t)(64 - 9) * (64 - 13));
    assert(g.textured > 0 && g.equal == g.textured && g.alike == g.textured);

    /* Non-overlapping and extreme offsets. */
    g = rot_plane_compare(&a, NULL, &b, NULL, 64, 0);
    assert(g.overlap == 0 && g.textured == 0);
    g = rot_plane_compare(&a, NULL, &b, NULL, -64, 0);
    assert(g.overlap == 0 && g.textured == 0);
    g = rot_plane_compare(&a, NULL, &b, NULL, INT32_MAX, INT32_MIN);
    assert(g.overlap == 0 && g.textured == 0);

    /* Mask hides a corrupted patch in b, restoring full agreement. */
    uint8_t *mask = calloc(64 * 64, 1);
    assert(mask != NULL);
    for (uint32_t y = 16; y < 32; ++y) {
        for (uint32_t x = 16; x < 32; ++x) {
            b.luma[y * 64 + x] = (uint8_t)(255U - b.luma[y * 64 + x]);
            mask[y * 64 + x] = 1;
        }
    }
    rot_agreement unmasked = rot_plane_compare(&a, NULL, &b, NULL, -9, 13);
    assert(unmasked.equal < unmasked.textured);
    rot_agreement masked = rot_plane_compare(&a, NULL, &b, mask, -9, 13);
    assert(masked.overlap == (uint64_t)(64 - 9) * (64 - 13) - 256U);
    assert(masked.textured > 0 && masked.equal == masked.textured && masked.alike == masked.textured);

    /* Dual masks: a_mask hides an additional row band in a. */
    uint8_t *a_mask = calloc(64 * 64, 1);
    assert(a_mask != NULL);
    memset(a_mask, 1, 16U * 64U);
    rot_agreement dual = rot_plane_compare(&a, a_mask, &b, mask, -9, 13);
    assert(dual.overlap < masked.overlap && dual.textured > 0);
    assert(dual.equal == dual.textured && dual.alike == dual.textured);
    free(a_mask);
    free(mask);

    /* Small 40x40 view with non-16-aligned shift exercises partial edge blocks. */
    rot_plane s1 = {0};
    rot_plane s2 = {0};
    assert(rot_plane_alloc(40, 40, &s1) == ROT_OK);
    assert(rot_plane_alloc(40, 40, &s2) == ROT_OK);
    for (uint32_t y = 0; y < 40; ++y) {
        memcpy(s1.luma + (size_t)y * 40, page.luma + (size_t)(y + 10) * 120 + 10, 40);
        memcpy(s2.luma + (size_t)y * 40, page.luma + (size_t)(y + 15) * 120 + 13, 40);
    }
    g = rot_plane_compare(&s1, NULL, &s2, NULL, 3, 5);
    assert(g.overlap == 37U * 35U && g.textured == 6U && g.equal == 6U && g.alike == 6U);
    rot_plane_free(&s1);
    rot_plane_free(&s2);

    /* Partial block mask: 128 usable counts, 127 usable does not count as textured. */
    rot_plane c = {0};
    rot_plane d = {0};
    assert(rot_plane_alloc(16, 16, &c) == ROT_OK);
    assert(rot_plane_alloc(16, 16, &d) == ROT_OK);
    fill_pattern(&c, 77);
    memcpy(d.luma, c.luma, 256);
    uint8_t m16[256] = {0};
    memset(m16, 1, 128);
    g = rot_plane_compare(&c, m16, &d, NULL, 0, 0);
    assert(g.overlap == 128 && g.textured == 1 && g.equal == 1 && g.alike == 1);
    m16[128] = 1;
    g = rot_plane_compare(&c, m16, &d, NULL, 0, 0);
    assert(g.overlap == 127 && g.textured == 0 && g.equal == 0 && g.alike == 0);

    rot_plane_free(&c);
    rot_plane_free(&d);
    rot_plane_free(&a);
    rot_plane_free(&b);
    rot_plane_free(&page);
}

static void bench_compare(void) {
    const struct {
        uint32_t w;
        uint32_t h;
    } sizes[] = {
        {.w = 900, .h = 800},
        {.w = 1800, .h = 1600},
        {.w = 2560, .h = 1440},
    };
    const int runs = 5;

    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        uint32_t w = sizes[i].w;
        uint32_t h = sizes[i].h;
        rot_plane a = {0};
        rot_plane b = {0};
        assert(rot_plane_alloc(w, h, &a) == ROT_OK);
        assert(rot_plane_alloc(w, h, &b) == ROT_OK);
        fill_pattern(&a, 1234U + (uint32_t)i);
        memcpy(b.luma, a.luma, (size_t)w * h);

        rot_agreement warm = rot_plane_compare(&a, NULL, &b, NULL, 0, 0);
        assert(warm.overlap == (uint64_t)w * h && warm.equal == warm.textured);

        double best_cmp = 1e9;
        for (int r = 0; r < runs; ++r) {
            double t0 = now_ms();
            rot_agreement g = rot_plane_compare(&a, NULL, &b, NULL, 0, 0);
            double dt = now_ms() - t0;
            assert(g.overlap == warm.overlap && g.equal == warm.equal);
            if (dt < best_cmp) {
                best_cmp = dt;
            }
        }

        uint8_t *rgba = calloc((size_t)w * h, 4U);
        assert(rgba != NULL);
        rot_frame fr = {
            .width = w,
            .height = h,
            .stride = (size_t)w * 4U,
            .pixels = rgba,
            .bgr = false,
        };
        rot_plane_from_frame(&fr, &b);
        double best_luma = 1e9;
        for (int r = 0; r < runs; ++r) {
            double t0 = now_ms();
            rot_plane_from_frame(&fr, &b);
            double dt = now_ms() - t0;
            if (dt < best_luma) {
                best_luma = dt;
            }
        }
        free(rgba);

        printf("plane %ux%u: from_frame=%.3f ms compare=%.3f ms (blocks=%u)\n", w, h, best_luma, best_cmp,
               warm.textured);
        rot_plane_free(&a);
        rot_plane_free(&b);
    }
}

int main(void) {
    test_alloc_and_equal();
    test_from_frame();
    test_compare_thresholds();
    test_compare_offsets_and_masks();
    bench_compare();
    return 0;
}
