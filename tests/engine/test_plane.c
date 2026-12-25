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

static void ref_hash_frame_rgb(const rot_frame *frame, uint64_t *out_a, uint64_t *out_b) {
    uint64_t ha = UINT64_C(0xcbf29ce484222325);
    uint64_t hb = UINT64_C(0x9e3779b97f4a7c15);
    for (uint32_t y = 0; y < frame->height; ++y) {
        const uint8_t *row = frame->pixels + (size_t)y * frame->stride;
        uint64_t rsum = 0U;
        uint64_t rxor = 0U;
        for (uint32_t x = 0; x < frame->width; ++x) {
            const uint8_t *p = row + (size_t)x * 4U;
            uint32_t r = frame->bgr ? p[2] : p[0];
            uint32_t g = p[1];
            uint32_t b = frame->bgr ? p[0] : p[2];
            uint32_t rgb = r | (g << 8) | (b << 16);
            rsum += (uint64_t)rgb * ((uint64_t)(x & 255U) + 1U);
            rxor ^= (uint64_t)rgb << ((x & 7U) * 5U);
        }
        ha = (ha ^ rsum) * UINT64_C(0x100000001b3);
        hb = (hb ^ rxor ^ ((uint64_t)y << 32)) * UINT64_C(0xbf58476d1ce4e5b9);
    }
    *out_a = ha;
    *out_b = hb;
}

static void test_from_frame_hashed(void) {
    const uint32_t widths[] = {1, 7, 8, 15, 16, 17, 33, 65, 257};
    for (size_t wi = 0; wi < sizeof widths / sizeof *widths; ++wi) {
        uint32_t w = widths[wi];
        uint32_t h = 7;
        size_t stride = (size_t)w * 4U + 16U;
        uint8_t *rgb_buf = calloc(h, stride);
        uint8_t *bgr_buf = calloc(h, stride);
        assert(rgb_buf != NULL && bgr_buf != NULL);

        uint32_t st = 300U + (uint32_t)wi;
        for (uint32_t y = 0; y < h; ++y) {
            uint8_t *rr = rgb_buf + (size_t)y * stride;
            uint8_t *br = bgr_buf + (size_t)y * stride;
            for (uint32_t x = 0; x < w; ++x) {
                uint32_t v = xorshift32(&st);
                uint8_t r = (uint8_t)(v & 0xFFU);
                uint8_t g = (uint8_t)((v >> 8) & 0xFFU);
                uint8_t b = (uint8_t)((v >> 16) & 0xFFU);
                rr[4U * x + 0] = r;
                rr[4U * x + 1] = g;
                rr[4U * x + 2] = b;
                rr[4U * x + 3] = (uint8_t)((v >> 24) & 0xFFU);
                br[4U * x + 0] = b;
                br[4U * x + 1] = g;
                br[4U * x + 2] = r;
                br[4U * x + 3] = (uint8_t)(((v >> 24) ^ 0xA5U) & 0xFFU);
            }
        }

        rot_plane p_rgb = {0};
        rot_plane p_bgr = {0};
        rot_plane p_plain = {0};
        assert(rot_plane_alloc(w, h, &p_rgb) == ROT_OK);
        assert(rot_plane_alloc(w, h, &p_bgr) == ROT_OK);
        assert(rot_plane_alloc(w, h, &p_plain) == ROT_OK);

        rot_frame fr_rgb = {.width = w, .height = h, .stride = stride, .pixels = rgb_buf, .bgr = false};
        rot_frame fr_bgr = {.width = w, .height = h, .stride = stride, .pixels = bgr_buf, .bgr = true};

        uint64_t ref_a = 0;
        uint64_t ref_b = 0;
        ref_hash_frame_rgb(&fr_rgb, &ref_a, &ref_b);

        uint64_t ha_rgb = 0;
        uint64_t hb_rgb = 0;
        assert(rot_plane_from_frame_hashed(&fr_rgb, &p_rgb, &ha_rgb, &hb_rgb) == ROT_OK);
        rot_plane_from_frame(&fr_rgb, &p_plain);
        assert(rot_plane_equal(&p_rgb, &p_plain));
        assert(ha_rgb == ref_a && hb_rgb == ref_b);

        uint64_t ha_bgr = 0;
        uint64_t hb_bgr = 0;
        assert(rot_plane_from_frame_hashed(&fr_bgr, &p_bgr, &ha_bgr, &hb_bgr) == ROT_OK);
        assert(rot_plane_equal(&p_rgb, &p_bgr));
        assert(ha_bgr == ref_a && hb_bgr == ref_b);

        /* Invalid arguments leave output hashes untouched. */
        uint64_t keep_a = 0x1111U;
        uint64_t keep_b = 0x2222U;
        rot_frame bad = fr_rgb;
        bad.stride = (size_t)w * 4U - 1U;
        assert(rot_plane_from_frame_hashed(&bad, &p_rgb, &keep_a, &keep_b) == ROT_ERR_INVALID_ARG);
        assert(rot_plane_from_frame_hashed(NULL, &p_rgb, &keep_a, &keep_b) == ROT_ERR_INVALID_ARG);
        assert(rot_plane_from_frame_hashed(&fr_rgb, &p_rgb, NULL, &keep_b) == ROT_ERR_INVALID_ARG);
        assert(keep_a == 0x1111U && keep_b == 0x2222U);

        rot_plane_free(&p_rgb);
        rot_plane_free(&p_bgr);
        rot_plane_free(&p_plain);
        free(rgb_buf);
        free(bgr_buf);
    }
}

static rot_agreement ref_compare_naive(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                                       const uint8_t *b_mask, int32_t dx, int32_t dy) {
    rot_agreement agg = {0};
    int64_t ax0 = dx > 0 ? (int64_t)dx : 0;
    int64_t ay0 = dy > 0 ? (int64_t)dy : 0;
    int64_t ax1 = (int64_t)a->width < (int64_t)b->width + dx ? (int64_t)a->width : (int64_t)b->width + dx;
    int64_t ay1 = (int64_t)a->height < (int64_t)b->height + dy ? (int64_t)a->height : (int64_t)b->height + dy;
    if (ax0 >= ax1 || ay0 >= ay1) {
        return agg;
    }
    for (int64_t by = (ay0 / 16) * 16; by < ay1; by += 16) {
        int64_t y0 = by < ay0 ? ay0 : by;
        int64_t y1 = by + 16 < ay1 ? by + 16 : ay1;
        for (int64_t bx = (ax0 / 16) * 16; bx < ax1; bx += 16) {
            int64_t x0 = bx < ax0 ? ax0 : bx;
            int64_t x1 = bx + 16 < ax1 ? bx + 16 : ax1;
            uint32_t u = 0;
            uint32_t eq = 0;
            uint32_t sa = 0;
            uint32_t sb = 0;
            uint32_t saa = 0;
            uint32_t sbb = 0;
            uint32_t sab = 0;
            for (int64_t y = y0; y < y1; ++y) {
                for (int64_t x = x0; x < x1; ++x) {
                    size_t ao = (size_t)y * a->width + (size_t)x;
                    size_t bo = (size_t)(y - dy) * b->width + (size_t)(x - dx);
                    if ((a_mask != NULL && a_mask[ao] != 0) || (b_mask != NULL && b_mask[bo] != 0)) {
                        continue;
                    }
                    uint32_t va = a->luma[ao];
                    uint32_t vb = b->luma[bo];
                    u++;
                    sa += va;
                    sb += vb;
                    saa += va * va;
                    sbb += vb * vb;
                    sab += va * vb;
                    eq += (uint32_t)(va == vb);
                }
            }
            agg.overlap += u;
            if (u < 128U) {
                continue;
            }
            uint64_t n = u;
            uint64_t thr = UINT64_C(9) * n * n;
            uint64_t va = n * saa - (uint64_t)sa * sa;
            uint64_t vb = n * sbb - (uint64_t)sb * sb;
            if (va <= thr && vb <= thr) {
                continue;
            }
            agg.textured++;
            if (va <= thr || vb <= thr) {
                continue;
            }
            if (eq * 16U >= u * 15U) {
                agg.equal++;
            }
            int64_t cab = (int64_t)(n * sab) - (int64_t)((uint64_t)sa * sb);
            if (cab > 0 && 25.0 * (double)cab * (double)cab >= 9.0 * (double)va * (double)vb) {
                agg.alike++;
            }
        }
    }
    return agg;
}

static void test_uint32_block_bounds(void) {
    /* Verify rot_plane_step_block handles ranges right up to UINT32_MAX without wrap. */
    const uint32_t ranges[][2] = {
        {UINT32_MAX - 20U, UINT32_MAX},
        {UINT32_MAX - 16U, UINT32_MAX},
        {UINT32_MAX - 15U, UINT32_MAX},
        {UINT32_MAX - 1U, UINT32_MAX},
        {0xFFFFFFE0U, 0xFFFFFFF0U},
        {0U, 32U},
        {3U, 37U},
    };
    for (size_t i = 0; i < sizeof ranges / sizeof *ranges; ++i) {
        uint32_t lo = ranges[i][0];
        uint32_t hi = ranges[i][1];
        uint32_t cursor = (lo / 16U) * 16U;
        uint32_t prev_end = lo;
        uint64_t covered = 0;
        uint32_t s = 0;
        uint32_t e = 0;
        while (rot_plane_step_block(&cursor, lo, hi, &s, &e)) {
            assert(s == prev_end && s < e && e <= hi && (e - s) <= 16U);
            covered += (uint64_t)(e - s);
            prev_end = e;
        }
        assert(prev_end == hi && covered == (uint64_t)(hi - lo));
    }
    uint32_t empty_cur = 16U;
    uint32_t dummy_s = 0;
    uint32_t dummy_e = 0;
    assert(!rot_plane_step_block(&empty_cur, 16U, 16U, &dummy_s, &dummy_e));

    /* Non-allocating extreme-header check with zero overlap and NULL/zero guards. */
    uint8_t tiny_buf[16] = {0};
    rot_plane huge = {.width = UINT32_MAX, .height = 1, .luma = tiny_buf};
    rot_plane small = {.width = 16, .height = 1, .luma = tiny_buf};
    rot_agreement g = rot_plane_compare(&huge, NULL, &small, NULL, -16, 0);
    assert(g.overlap == 0 && g.textured == 0 && g.equal == 0 && g.alike == 0);
    g = rot_plane_compare(NULL, NULL, &small, NULL, 0, 0);
    assert(g.overlap == 0);
    rot_plane zero_p = {.width = 0, .height = 10, .luma = tiny_buf};
    g = rot_plane_compare(&zero_p, NULL, &small, NULL, 0, 0);
    assert(g.overlap == 0);
}

static void test_mask_states_and_parity(void) {
    /* MASK_ALL skip, SWAR nonzero byte edge cases, and masked/unmasked exact parity. */
    rot_plane a = {0};
    rot_plane b = {0};
    assert(rot_plane_alloc(50, 50, &a) == ROT_OK);
    assert(rot_plane_alloc(50, 50, &b) == ROT_OK);
    fill_pattern(&a, 2026);
    memcpy(b.luma, a.luma, 50U * 50U);

    uint8_t *ma = calloc(50U * 50U, 1);
    uint8_t *mb = calloc(50U * 50U, 1);
    assert(ma != NULL && mb != NULL);

    rot_agreement unm = rot_plane_compare(&a, NULL, &b, NULL, 3, 5);
    rot_agreement zero_m = rot_plane_compare(&a, ma, &b, mb, 3, 5);
    assert(unm.overlap == zero_m.overlap && unm.textured == zero_m.textured && unm.equal == zero_m.equal &&
           unm.alike == zero_m.alike);

    /* Fill masks with mixed nonzero bytes (1, 0x7F, 0x80, 0xFF) to test SWAR MASK_ALL detection. */
    const uint8_t nz_vals[4] = {1, 0x7F, 0x80, 0xFF};
    for (size_t i = 0; i < 50U * 50U; ++i) {
        ma[i] = nz_vals[i & 3U];
    }
    rot_agreement all_m = rot_plane_compare(&a, ma, &b, NULL, 0, 0);
    assert(all_m.overlap == 0 && all_m.textured == 0 && all_m.equal == 0 && all_m.alike == 0);

    /* Punch a single zero byte at SWAR lane boundaries inside a 16x16 masked block. */
    const uint32_t probe_pos[][2] = {{0, 0}, {7, 0}, {8, 0}, {15, 0}, {15, 15}};
    for (size_t i = 0; i < sizeof probe_pos / sizeof *probe_pos; ++i) {
        size_t idx = (size_t)probe_pos[i][1] * 50U + probe_pos[i][0];
        uint8_t saved = ma[idx];
        ma[idx] = 0;
        rot_agreement one = rot_plane_compare(&a, ma, &b, NULL, 0, 0);
        assert(one.overlap == 1 && one.textured == 0);
        ma[idx] = saved;
    }

    /* Mixed MASK_NONE / MASK_PARTIAL / MASK_ALL across full and partial edge blocks. */
    memset(ma, 0, 50U * 50U);
    memset(mb, 0, 50U * 50U);
    memset(ma, 1, 16U * 50U);
    for (uint32_t y = 20; y < 50; ++y) {
        for (uint32_t x = 24; x < 50; ++x) {
            mb[(size_t)y * 50U + x] = (uint8_t)((x + y) % 3U == 0U ? 2U : 0U);
        }
    }
    for (uint32_t y = 0; y < 50; ++y) {
        for (uint32_t x = 0; x < 50; ++x) {
            if (((x + y) & 7U) == 0U) {
                b.luma[(size_t)y * 50U + x] ^= 12U;
            }
        }
    }
    rot_agreement got = rot_plane_compare(&a, ma, &b, mb, 3, 5);
    rot_agreement want = ref_compare_naive(&a, ma, &b, mb, 3, 5);
    assert(got.overlap == want.overlap && got.textured == want.textured && got.equal == want.equal &&
           got.alike == want.alike);

    free(ma);
    free(mb);
    rot_plane_free(&a);
    rot_plane_free(&b);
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

        uint8_t *mask33 = calloc((size_t)w * h, 1);
        assert(mask33 != NULL);
        memset(mask33, 1, (size_t)w * (h / 3U));
        rot_agreement mwarm = rot_plane_compare(&a, mask33, &b, NULL, 0, 0);
        double best_mcmp = 1e9;
        for (int r = 0; r < runs; ++r) {
            double t0 = now_ms();
            rot_agreement g = rot_plane_compare(&a, mask33, &b, NULL, 0, 0);
            double dt = now_ms() - t0;
            assert(g.overlap == mwarm.overlap && g.equal == mwarm.equal);
            if (dt < best_mcmp) {
                best_mcmp = dt;
            }
        }
        free(mask33);

        uint8_t *rgba = calloc((size_t)w * h, 4U);
        assert(rgba != NULL);
        rot_frame fr = {
            .width = w,
            .height = h,
            .stride = (size_t)w * 4U,
            .pixels = rgba,
            .bgr = false,
        };
        uint64_t ha = 0;
        uint64_t hb = 0;
        assert(rot_plane_from_frame_hashed(&fr, &b, &ha, &hb) == ROT_OK);
        double best_luma = 1e9;
        double best_hashed = 1e9;
        for (int r = 0; r < runs; ++r) {
            double t0 = now_ms();
            rot_plane_from_frame(&fr, &b);
            double dt = now_ms() - t0;
            if (dt < best_luma) {
                best_luma = dt;
            }
            t0 = now_ms();
            assert(rot_plane_from_frame_hashed(&fr, &b, &ha, &hb) == ROT_OK);
            dt = now_ms() - t0;
            if (dt < best_hashed) {
                best_hashed = dt;
            }
        }
        free(rgba);

        printf("plane %ux%u: from_frame=%.3f ms hashed=%.3f ms compare=%.3f ms masked33=%.3f ms (blocks=%u)\n", w, h,
               best_luma, best_hashed, best_cmp, best_mcmp, warm.textured);
        rot_plane_free(&a);
        rot_plane_free(&b);
    }
}

int main(void) {
    test_alloc_and_equal();
    test_from_frame();
    test_from_frame_hashed();
    test_compare_thresholds();
    test_compare_offsets_and_masks();
    test_uint32_block_bounds();
    test_mask_states_and_parity();
    bench_compare();
    return 0;
}
