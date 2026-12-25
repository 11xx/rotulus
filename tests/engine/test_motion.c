#define _POSIX_C_SOURCE 200809L

#include "engine/motion.h"
#include "engine/motion_internal.h"

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const double TEST_PI = 3.14159265358979323846;

typedef struct test_rng {
    uint64_t state;
} test_rng;

static uint32_t rng_u32(test_rng *r) {
    r->state = r->state * 6364136223846793005ULL + 1442695040888963407ULL;
    return (uint32_t)(r->state >> 32u);
}

static uint32_t rng_range(test_rng *r, uint32_t bound) {
    return bound > 0 ? rng_u32(r) % bound : 0u;
}

static uint8_t clamp_u8(double v) {
    if (v < 0.0) {
        return 0u;
    }
    if (v > 255.0) {
        return 255u;
    }
    return (uint8_t)llround(v);
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static rot_plane plane_alloc(uint32_t w, uint32_t h) {
    uint8_t *buf = calloc((size_t)w * h, 1);
    assert(buf != NULL);
    return (rot_plane){.width = w, .height = h, .luma = buf};
}

static void draw_glyph(rot_plane *p, uint32_t gx, uint32_t gy, uint32_t code, uint8_t ink) {
    uint32_t bits = (code * 2654435761u) ^ 0x5a5a3c3cu;
    for (uint32_t dy = 0; dy < 11u; dy++) {
        if (gy + dy >= p->height) {
            break;
        }
        uint8_t *row = p->luma + (size_t)(gy + dy) * p->width;
        for (uint32_t dx = 0; dx < 7u; dx++) {
            if (gx + dx >= p->width) {
                break;
            }
            bool stroke = false;
            if (dx == 0u || dx == 5u) {
                stroke = ((bits >> (dy % 16u)) & 1u) != 0u;
            } else if (dy == 0u || dy == 5u || dy == 10u) {
                stroke = ((bits >> ((dx + dy) % 24u)) & 1u) != 0u;
            } else {
                stroke = ((bits >> ((dx * 3u + dy * 5u) % 29u)) & 3u) == 0u;
            }
            if (stroke) {
                row[gx + dx] = ink;
            }
        }
    }
}

static rot_plane make_text_canvas(uint32_t w, uint32_t h, uint64_t seed) {
    test_rng r = {.state = seed};
    rot_plane p = plane_alloc(w, h);
    memset(p.luma, 248, (size_t)w * h);

    uint32_t y = 16u;
    while (y + 24u < h) {
        uint32_t x = 18u;
        uint32_t heading_words = 3u + rng_range(&r, 4u);
        for (uint32_t wd = 0; wd < heading_words && x + 60u < w; wd++) {
            uint32_t len = 4u + rng_range(&r, 5u);
            for (uint32_t c = 0; c < len && x + 10u < w; c++) {
                draw_glyph(&p, x, y, rng_u32(&r), 28u);
                x += 9u;
            }
            x += 10u;
        }
        y += 28u;
        uint32_t lines = 3u + rng_range(&r, 5u);
        for (uint32_t ln = 0; ln < lines && y + 20u < h; ln++) {
            x = 18u;
            while (x + 44u < w - 24u) {
                uint32_t len = 3u + rng_range(&r, 7u);
                for (uint32_t c = 0; c < len && x + 8u < w - 18u; c++) {
                    draw_glyph(&p, x, y, rng_u32(&r), 55u);
                    x += 8u;
                }
                x += 7u;
            }
            y += 22u;
        }
        y += 14u;
    }
    return p;
}

static rot_plane make_map_canvas(uint32_t w, uint32_t h, uint64_t seed) {
    test_rng r = {.state = seed};
    rot_plane p = plane_alloc(w, h);
    memset(p.luma, 236, (size_t)w * h);

    for (uint32_t b = 0; b < (w * h) / 22000u + 16u; b++) {
        int32_t cx = (int32_t)rng_range(&r, w);
        int32_t cy = (int32_t)rng_range(&r, h);
        int32_t rad = 28 + (int32_t)rng_range(&r, 64u);
        uint8_t col = (b & 1u) != 0u ? 198u : 214u;
        int32_t y0 = cy - rad < 0 ? 0 : cy - rad;
        int32_t y1 = cy + rad >= (int32_t)h ? (int32_t)h - 1 : cy + rad;
        int32_t x0 = cx - rad < 0 ? 0 : cx - rad;
        int32_t x1 = cx + rad >= (int32_t)w ? (int32_t)w - 1 : cx + rad;
        for (int32_t y = y0; y <= y1; y++) {
            uint8_t *row = p.luma + (size_t)y * w;
            int32_t dy = y - cy;
            for (int32_t x = x0; x <= x1; x++) {
                int32_t dx = x - cx;
                if (dx * dx + dy * dy <= rad * rad) {
                    row[x] = col;
                }
            }
        }
    }

    uint32_t roads = (w * h) / 14000u + 24u;
    for (uint32_t k = 0; k < roads; k++) {
        double px = (double)rng_range(&r, w);
        double py = (double)rng_range(&r, h);
        double ang = (double)rng_range(&r, 628u) * 0.01;
        int32_t half_w = (k % 3u == 0u) ? 4 : 2;
        uint8_t inner = (k % 3u == 0u) ? 252u : 175u;
        for (uint32_t s = 0; s < 140u; s++) {
            ang += ((double)rng_range(&r, 200u) - 100.0) * 0.002;
            px += cos(ang) * 4.0;
            py += sin(ang) * 4.0;
            int32_t ix = (int32_t)llround(px);
            int32_t iy = (int32_t)llround(py);
            for (int32_t dy = -half_w - 1; dy <= half_w + 1; dy++) {
                if (iy + dy < 0 || iy + dy >= (int32_t)h) {
                    continue;
                }
                uint8_t *row = p.luma + (size_t)(iy + dy) * w;
                for (int32_t dx = -half_w - 1; dx <= half_w + 1; dx++) {
                    if (ix + dx < 0 || ix + dx >= (int32_t)w) {
                        continue;
                    }
                    int32_t d2 = dx * dx + dy * dy;
                    if (d2 <= half_w * half_w) {
                        row[ix + dx] = inner;
                    } else if (d2 <= (half_w + 1) * (half_w + 1)) {
                        row[ix + dx] = 110u;
                    }
                }
            }
        }
    }

    for (uint32_t lb = 0; lb < (w * h) / 12000u + 12u; lb++) {
        uint32_t lx = rng_range(&r, w > 64u ? w - 64u : 1u);
        uint32_t ly = rng_range(&r, h > 20u ? h - 20u : 1u);
        for (uint32_t c = 0; c < 6u; c++) {
            draw_glyph(&p, lx + c * 8u, ly, rng_u32(&r), 60u);
        }
    }
    return p;
}

static rot_plane make_table_canvas(uint32_t w, uint32_t h) {
    rot_plane p = plane_alloc(w, h);
    memset(p.luma, 250, (size_t)w * h);
    uint32_t row_id = 0;
    for (uint32_t y = 6u; y + 22u < h; y += 28u) {
        memset(p.luma + (size_t)(y - 4u) * w, 190, w);
        for (uint32_t c = 0; c < 4u; c++) {
            draw_glyph(&p, 18u + c * 8u, y, 100u + c, 45u);
        }
        draw_glyph(&p, 58u, y, 200u + (row_id / 10u), 45u);
        draw_glyph(&p, 66u, y, 200u + (row_id % 10u), 45u);
        for (uint32_t col = 140u; col + 48u < w; col += 120u) {
            for (uint32_t c = 0; c < 5u; c++) {
                draw_glyph(&p, col + c * 8u, y, 300u + col + c, 45u);
            }
        }
        row_id++;
    }
    return p;
}

static rot_plane crop_fractional(const rot_plane *doc, double x, double y, uint32_t w, uint32_t h) {
    rot_plane out = plane_alloc(w, h);
    int32_t ix = (int32_t)floor(x);
    int32_t iy = (int32_t)floor(y);
    double fx = x - (double)ix;
    double fy = y - (double)iy;
    double w00 = (1.0 - fx) * (1.0 - fy);
    double w01 = fx * (1.0 - fy);
    double w10 = (1.0 - fx) * fy;
    double w11 = fx * fy;

    for (uint32_t j = 0; j < h; j++) {
        uint32_t sy = (uint32_t)(iy + (int32_t)j);
        uint32_t sy1 = sy + 1u < doc->height ? sy + 1u : doc->height - 1u;
        const uint8_t *r0 = doc->luma + (size_t)sy * doc->width;
        const uint8_t *r1 = doc->luma + (size_t)sy1 * doc->width;
        uint8_t *dst = out.luma + (size_t)j * w;
        for (uint32_t i = 0; i < w; i++) {
            uint32_t sx = (uint32_t)(ix + (int32_t)i);
            uint32_t sx1 = sx + 1u < doc->width ? sx + 1u : doc->width - 1u;
            dst[i] = clamp_u8(w00 * r0[sx] + w01 * r0[sx1] + w10 * r1[sx] + w11 * r1[sx1]);
        }
    }
    return out;
}

/* Simulates lossy video compression: 3x3 blur, 8x8 DCT quantisation, and luma noise. */
static void simulate_compression(rot_plane *p, double qstep, int32_t noise_amp, uint64_t seed) {
    double dct_c[8][8];
    for (int u = 0; u < 8; u++) {
        double alpha = u == 0 ? sqrt(1.0 / 8.0) : sqrt(2.0 / 8.0);
        for (int x = 0; x < 8; x++) {
            dct_c[u][x] = alpha * cos(((2.0 * (double)x + 1.0) * (double)u * TEST_PI) / 16.0);
        }
    }

    uint32_t w = p->width;
    uint32_t h = p->height;
    uint8_t *tmp = malloc((size_t)w * h);
    assert(tmp != NULL);
    memcpy(tmp, p->luma, (size_t)w * h);

    for (uint32_t y = 1; y + 1u < h; y++) {
        for (uint32_t x = 1; x + 1u < w; x++) {
            size_t o = (size_t)y * w + x;
            uint32_t s =
                4u * (uint32_t)tmp[o] +
                2u * ((uint32_t)tmp[o - 1u] + (uint32_t)tmp[o + 1u] + (uint32_t)tmp[o - w] + (uint32_t)tmp[o + w]) +
                (uint32_t)tmp[o - w - 1u] + (uint32_t)tmp[o - w + 1u] + (uint32_t)tmp[o + w - 1u] +
                (uint32_t)tmp[o + w + 1u];
            p->luma[o] = (uint8_t)((s + 8u) >> 4u);
        }
    }
    free(tmp);

    test_rng r = {.state = seed};
    for (uint32_t by = 0; by + 8u <= h; by += 8u) {
        for (uint32_t bx = 0; bx + 8u <= w; bx += 8u) {
            double blk[8][8];
            double mid[8][8];
            double coeff[8][8];
            for (int j = 0; j < 8; j++) {
                for (int i = 0; i < 8; i++) {
                    blk[j][i] = (double)p->luma[(size_t)(by + (uint32_t)j) * w + bx + (uint32_t)i] - 128.0;
                }
            }
            for (int j = 0; j < 8; j++) {
                for (int u = 0; u < 8; u++) {
                    double s = 0.0;
                    for (int i = 0; i < 8; i++) {
                        s += blk[j][i] * dct_c[u][i];
                    }
                    mid[j][u] = s;
                }
            }
            for (int v = 0; v < 8; v++) {
                for (int u = 0; u < 8; u++) {
                    double s = 0.0;
                    for (int j = 0; j < 8; j++) {
                        s += dct_c[v][j] * mid[j][u];
                    }
                    double q = qstep * (1.0 + 0.35 * (double)(u + v));
                    coeff[v][u] = round(s / q) * q;
                }
            }
            for (int v = 0; v < 8; v++) {
                for (int i = 0; i < 8; i++) {
                    double s = 0.0;
                    for (int u = 0; u < 8; u++) {
                        s += coeff[v][u] * dct_c[u][i];
                    }
                    mid[v][i] = s;
                }
            }
            for (int j = 0; j < 8; j++) {
                for (int i = 0; i < 8; i++) {
                    double s = 0.0;
                    for (int v = 0; v < 8; v++) {
                        s += dct_c[v][j] * mid[v][i];
                    }
                    int32_t n = noise_amp > 0 ? (int32_t)rng_range(&r, (uint32_t)(2 * noise_amp + 1)) - noise_amp : 0;
                    p->luma[(size_t)(by + (uint32_t)j) * w + bx + (uint32_t)i] = clamp_u8(s + 128.0 + (double)n);
                }
            }
        }
    }
}

static void test_api_boundaries(void) {
    rot_motion_close(NULL);

    rot_motion_work *work = (rot_motion_work *)0x1;
    assert(rot_motion_open(0, 100, &work) == ROT_ERR_INVALID_ARG);
    assert(work == (rot_motion_work *)0x1);
    assert(rot_motion_open(100, 0, &work) == ROT_ERR_INVALID_ARG);
    assert(rot_motion_open(100, 100, NULL) == ROT_ERR_INVALID_ARG);
    assert(rot_motion_open(40000, 100, &work) == ROT_ERR_OVERFLOW);

    work = NULL;
    assert(rot_motion_open(16, 16, &work) == ROT_OK && work != NULL);
    rot_plane tiny = plane_alloc(16, 16);
    memset(tiny.luma, 128, 16u * 16u);
    rot_motion sentinel = {.x = 99.0, .y = -99.0, .agreement = 0.5, .rival = 0.25, .blocks = 7};
    rot_motion out = sentinel;
    assert(rot_motion_estimate(work, &tiny, NULL, &tiny, NULL, NULL, &out) == ROT_ERR_EMPTY);
    assert(out.x == sentinel.x && out.blocks == sentinel.blocks);
    free(tiny.luma);
    rot_motion_close(work);

    assert(rot_motion_open(256, 256, &work) == ROT_OK);
    rot_plane blank = plane_alloc(256, 256);
    memset(blank.luma, 200, 256u * 256u);
    rot_plane textured = make_text_canvas(256, 256, 42);
    rot_plane wrong_sz = plane_alloc(200, 256);
    rot_motion_hint bad_hint = {.x = 0.0, .y = 0.0, .radius = -1.0};
    rot_motion_hint nan_hint = {.x = NAN, .y = 0.0, .radius = 10.0};

    assert(rot_motion_estimate(NULL, &textured, NULL, &textured, NULL, NULL, &out) == ROT_ERR_INVALID_ARG);
    assert(rot_motion_estimate(work, &textured, NULL, &textured, NULL, NULL, NULL) == ROT_ERR_INVALID_ARG);
    assert(rot_motion_estimate(work, &wrong_sz, NULL, &textured, NULL, NULL, &out) == ROT_ERR_INVALID_ARG);
    assert(rot_motion_estimate(work, &textured, NULL, &textured, NULL, &bad_hint, &out) == ROT_ERR_INVALID_ARG);
    assert(rot_motion_estimate(work, &textured, NULL, &textured, NULL, &nan_hint, &out) == ROT_ERR_INVALID_ARG);
    assert(rot_motion_estimate(work, &blank, NULL, &textured, NULL, NULL, &out) == ROT_ERR_EMPTY);
    assert(rot_motion_estimate(work, &textured, NULL, &blank, NULL, NULL, &out) == ROT_ERR_EMPTY);
    assert(out.x == sentinel.x && out.y == sentinel.y);

    uint8_t *all_masked = malloc(256u * 256u);
    assert(all_masked != NULL);
    memset(all_masked, 1, 256u * 256u);
    assert(rot_motion_estimate(work, &textured, all_masked, &textured, NULL, NULL, &out) == ROT_ERR_EMPTY);
    free(all_masked);

    free(blank.luma);
    free(textured.luma);
    free(wrong_sz.luma);
    rot_motion_close(work);
}

static void test_shifts_and_compression(void) {
    uint32_t w = 320;
    uint32_t h = 360;
    rot_plane text = make_text_canvas(w + 20u, 1400, 101);
    rot_plane map = make_map_canvas(900, 900, 202);
    rot_motion_work *work = NULL;
    assert(rot_motion_open(w, h, &work) == ROT_OK);

    static const double cases[][2] = {
        {0.0, 0.0},       {0.0, 74.35},    {0.0, -88.62},
        {52.40, 0.0},     {-48.25, 63.75}, {1.35, 304.20}, /* ~15.5% Y overlap */
        {270.40, -1.25}, /* ~15.5% X overlap */
        {268.30, 302.40}, /* ~16% overlap in both axes */
    };

    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        const rot_plane *doc = (i < 3u || i == 5u) ? &text : &map;
        double dx = cases[i][0];
        double dy = cases[i][1];
        double ax = dx >= 0.0 ? 8.0 : 8.0 - dx;
        double ay = dy >= 0.0 ? 120.0 : 120.0 - dy;
        rot_plane a = crop_fractional(doc, ax, ay, w, h);
        rot_plane b = crop_fractional(doc, ax + dx, ay + dy, w, h);

        rot_motion m = {0};
        assert(rot_motion_estimate(work, &a, NULL, &b, NULL, NULL, &m) == ROT_OK);
        double err = hypot(m.x - dx, m.y - dy);
        assert(err < 0.25);
        assert(m.agreement >= 0.85);
        assert(m.blocks >= 4u);

        simulate_compression(&a, 14.0, 2, 1000u + (uint64_t)i * 2u);
        simulate_compression(&b, 14.0, 2, 1001u + (uint64_t)i * 2u);
        assert(rot_motion_estimate(work, &a, NULL, &b, NULL, NULL, &m) == ROT_OK);
        err = hypot(m.x - dx, m.y - dy);
        assert(err < 0.45);
        assert(m.agreement >= 0.70);

        free(a.luma);
        free(b.luma);
    }

    free(text.luma);
    free(map.luma);
    rot_motion_close(work);
}

static void test_brightness_and_fixed_masks(void) {
    uint32_t w = 320;
    uint32_t h = 360;
    rot_plane text = make_text_canvas(w + 16u, 1200, 303);
    rot_motion_work *work = NULL;
    assert(rot_motion_open(w, h, &work) == ROT_OK);

    double dx = 0.40;
    double dy = 96.35;
    rot_plane a = crop_fractional(&text, 6.0, 80.0, w, h);
    rot_plane b = crop_fractional(&text, 6.0 + dx, 80.0 + dy, w, h);

    /* Brightness shift of +8 steps. */
    rot_plane b_bright = plane_alloc(w, h);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        b_bright.luma[i] = clamp_u8((double)b.luma[i] + 8.0);
    }
    rot_motion m = {0};
    assert(rot_motion_estimate(work, &a, NULL, &b_bright, NULL, NULL, &m) == ROT_OK);
    assert(hypot(m.x - dx, m.y - dy) < 0.20);
    assert(m.agreement >= 0.90);
    free(b_bright.luma);

    /* Unmasked fixed top header (15% height) suggesting (0, 0). */
    rot_plane a_fix = plane_alloc(w, h);
    rot_plane b_fix = plane_alloc(w, h);
    memcpy(a_fix.luma, a.luma, (size_t)w * h);
    memcpy(b_fix.luma, b.luma, (size_t)w * h);
    for (uint32_t y = 0; y < 54u; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint8_t pat = ((x / 6u + y / 6u) & 1u) != 0u ? 40u : 220u;
            a_fix.luma[(size_t)y * w + x] = pat;
            b_fix.luma[(size_t)y * w + x] = pat;
        }
    }
    assert(rot_motion_estimate(work, &a_fix, NULL, &b_fix, NULL, NULL, &m) == ROT_OK);
    assert(hypot(m.x - dx, m.y - dy) < 0.25);
    assert(m.agreement >= 0.60);
    assert(m.rival >= 0.10);

    /* Masked header recovers clean agreement and removes zero-motion rival. */
    uint8_t *mask = calloc((size_t)w * h, 1);
    assert(mask != NULL);
    memset(mask, 1, (size_t)54u * w);
    rot_motion mm = {0};
    assert(rot_motion_estimate(work, &a_fix, mask, &b_fix, mask, NULL, &mm) == ROT_OK);
    assert(hypot(mm.x - dx, mm.y - dy) < 0.20);
    assert(mm.agreement >= 0.90);
    assert(mm.rival < 0.45);

    free(mask);
    free(a_fix.luma);
    free(b_fix.luma);
    free(a.luma);
    free(b.luma);
    free(text.luma);
    rot_motion_close(work);
}

static void test_moving_fade_and_hints(void) {
    uint32_t w = 320;
    uint32_t h = 360;
    rot_plane text = make_text_canvas(w + 16u, 1200, 303);
    rot_motion_work *work = NULL;
    assert(rot_motion_open(w, h, &work) == ROT_OK);

    double dx = 0.40;
    double dy = 96.35;
    rot_plane a = crop_fractional(&text, 6.0, 80.0, w, h);
    rot_plane b = crop_fractional(&text, 6.0 + dx, 80.0 + dy, w, h);
    rot_motion m = {0};

    /* Moving picture inside the page (~20% of overlap replaced with unrelated content). */
    rot_plane b_mov = plane_alloc(w, h);
    memcpy(b_mov.luma, b.luma, (size_t)w * h);
    rot_plane inset = make_map_canvas(w, h, 404);
    for (uint32_t y = 80u; y < 180u; y++) {
        memcpy(b_mov.luma + (size_t)y * w + 100u, inset.luma + (size_t)y * w + 100u, 120u);
    }
    assert(rot_motion_estimate(work, &a, NULL, &b_mov, NULL, NULL, &m) == ROT_OK);
    assert(hypot(m.x - dx, m.y - dy) < 0.25);
    assert(m.agreement >= 0.65);
    free(inset.luma);
    free(b_mov.luma);

    /* Faded top and bottom edges (48 px linear fade). */
    rot_plane a_fade = plane_alloc(w, h);
    rot_plane b_fade = plane_alloc(w, h);
    memcpy(a_fade.luma, a.luma, (size_t)w * h);
    memcpy(b_fade.luma, b.luma, (size_t)w * h);
    for (uint32_t y = 0; y < 48u; y++) {
        double alpha = (double)y / 48.0;
        for (uint32_t x = 0; x < w; x++) {
            size_t top = (size_t)y * w + x;
            size_t bot = (size_t)(h - 1u - y) * w + x;
            a_fade.luma[top] = clamp_u8(alpha * a_fade.luma[top] + (1.0 - alpha) * 248.0);
            b_fade.luma[top] = clamp_u8(alpha * b_fade.luma[top] + (1.0 - alpha) * 248.0);
            a_fade.luma[bot] = clamp_u8(alpha * a_fade.luma[bot] + (1.0 - alpha) * 248.0);
            b_fade.luma[bot] = clamp_u8(alpha * b_fade.luma[bot] + (1.0 - alpha) * 248.0);
        }
    }
    assert(rot_motion_estimate(work, &a_fade, NULL, &b_fade, NULL, NULL, &m) == ROT_OK);
    assert(hypot(m.x - dx, m.y - dy) < 0.25);
    assert(m.agreement >= 0.70);
    free(a_fade.luma);
    free(b_fade.luma);

    /* Good hint, zero-radius hint, out-of-bounds hint, and wrong hint fallback. */
    rot_motion_hint good_h = {.x = dx + 10.0, .y = dy - 12.0, .radius = 36.0};
    rot_motion_hint zero_h = {.x = dx, .y = dy, .radius = 0.0};
    rot_motion_hint oob_h = {.x = 1e9, .y = -1e9, .radius = 20.0};
    rot_motion_hint bad_h = {.x = 0.0, .y = -120.0, .radius = 24.0};
    assert(rot_motion_estimate(work, &a, NULL, &b, NULL, &good_h, &m) == ROT_OK && hypot(m.x - dx, m.y - dy) < 0.20);
    assert(rot_motion_estimate(work, &a, NULL, &b, NULL, &zero_h, &m) == ROT_OK && hypot(m.x - dx, m.y - dy) < 0.20);
    assert(rot_motion_estimate(work, &a, NULL, &b, NULL, &oob_h, &m) == ROT_OK && hypot(m.x - dx, m.y - dy) < 0.20);
    assert(rot_motion_estimate(work, &a, NULL, &b, NULL, &bad_h, &m) == ROT_OK && hypot(m.x - dx, m.y - dy) < 0.20);

    free(a.luma);
    free(b.luma);
    free(text.luma);
    rot_motion_close(work);
}

static void test_unrelated_and_table_rival(void) {
    uint32_t w = 320;
    uint32_t h = 360;
    rot_plane text = make_text_canvas(w + 8u, 1600, 505);
    rot_plane map = make_map_canvas(900, 900, 606);
    rot_plane table = make_table_canvas(w + 8u, 1200);
    rot_motion_work *work = NULL;
    assert(rot_motion_open(w, h, &work) == ROT_OK);

    /* Unrelated text and map pairs must have low agreement and no false confidence. */
    for (uint32_t k = 0; k < 4u; k++) {
        rot_plane ta = crop_fractional(&text, 2.0, (double)(k * 120u), w, h);
        rot_plane tb = crop_fractional(&text, 2.0, (double)(700u + k * 120u), w, h);
        rot_motion m = {0};
        assert(rot_motion_estimate(work, &ta, NULL, &tb, NULL, NULL, &m) == ROT_OK);
        assert(m.agreement < 0.55);
        free(ta.luma);
        free(tb.luma);

        rot_plane ma = crop_fractional(&map, (double)(k * 40u), 10.0, w, h);
        rot_plane mb = crop_fractional(&map, (double)(450u + k * 30u), 460.0, w, h);
        assert(rot_motion_estimate(work, &ma, NULL, &mb, NULL, NULL, &m) == ROT_OK);
        assert(m.agreement < 0.35);
        free(ma.luma);
        free(mb.luma);
    }

    /* Repetitive table must report an honest high rival both without and with a good hint. */
    rot_plane a = crop_fractional(&table, 2.0, 20.0, w, h);
    rot_plane b = crop_fractional(&table, 2.0, 20.0 + 56.3, w, h);
    rot_motion m = {0};
    assert(rot_motion_estimate(work, &a, NULL, &b, NULL, NULL, &m) == ROT_OK);
    assert(m.agreement >= 0.85);
    assert(m.rival >= 0.70);

    rot_motion_hint hnt = {.x = 0.0, .y = 56.0, .radius = 12.0};
    rot_motion mh = {0};
    assert(rot_motion_estimate(work, &a, NULL, &b, NULL, &hnt, &mh) == ROT_OK);
    assert(hypot(mh.x, mh.y - 56.3) < 0.25);
    assert(mh.rival >= 0.70);

    free(a.luma);
    free(b.luma);
    free(text.luma);
    free(map.luma);
    free(table.luma);
    rot_motion_close(work);
}

static void test_1d_fractional_and_guards(void) {
    /* 1D-fractional X-only shift at 320x360 (360 = 15 * 24) and Y-only on 24*k dims. */
    rot_plane text320 = make_text_canvas(340, 420, 801);
    rot_plane a320 = crop_fractional(&text320, 4.0, 4.0, 320, 360);
    rot_plane b320 = crop_fractional(&text320, 4.5, 4.0, 320, 360);
    rot_motion_work *w320 = NULL;
    assert(rot_motion_open(320, 360, &w320) == ROT_OK);

    rot_motion_eval ev_nan = rot_motion_eval_at(w320, &a320, NULL, &b320, NULL, NAN, 0.0);
    assert(ev_nan.blocks == 0u);
    ev_nan = rot_motion_eval_at(w320, &a320, NULL, &b320, NULL, 0.0, NAN);
    assert(ev_nan.blocks == 0u);
    ev_nan = rot_motion_eval_at(w320, &a320, NULL, &b320, NULL, INFINITY, -INFINITY);
    assert(ev_nan.blocks == 0u);

    uint8_t *edge_mask = calloc(320u * 360u, 1);
    assert(edge_mask != NULL);
    edge_mask[0] = 1u;
    rot_motion_eval ev_x = rot_motion_eval_at(w320, &a320, NULL, &b320, NULL, 0.5, 0.0);
    assert(ev_x.blocks > 0u && ev_x.agreement >= 0.90);
    rot_motion_eval ev_xm = rot_motion_eval_at(w320, &a320, edge_mask, &b320, edge_mask, 0.5, 0.0);
    assert(ev_xm.blocks > 0u && ev_xm.agreement >= 0.90);

    rot_motion m320 = {0};
    assert(rot_motion_estimate(w320, &a320, NULL, &b320, NULL, NULL, &m320) == ROT_OK);
    assert(hypot(m320.x - 0.5, m320.y) < 0.20);

    /* Symmetric Y-only fractional shift where width is 24*k and height is 24*k + 1. */
    rot_plane text720 = make_text_canvas(730, 740, 802);
    rot_plane a720 = crop_fractional(&text720, 2.0, 2.0, 720, 721);
    rot_plane b720 = crop_fractional(&text720, 2.0, 2.5, 720, 721);
    rot_motion_work *w720 = NULL;
    assert(rot_motion_open(720, 721, &w720) == ROT_OK);
    uint8_t *m720 = calloc(720u * 721u, 1);
    assert(m720 != NULL);
    m720[0] = 1u;
    rot_motion_eval ev_y = rot_motion_eval_at(w720, &a720, NULL, &b720, NULL, 0.0, 0.5);
    assert(ev_y.blocks > 0u && ev_y.agreement >= 0.90);
    rot_motion_eval ev_ym = rot_motion_eval_at(w720, &a720, m720, &b720, m720, 0.0, 0.5);
    assert(ev_ym.blocks > 0u && ev_ym.agreement >= 0.90);

    /* 2560x1440 1D-fractional shift (0.5, 48.0) hitting exact 24*k overlap height. */
    rot_plane doc2k = make_text_canvas(2576, 1520, 803);
    rot_plane a2k = crop_fractional(&doc2k, 4.0, 8.0, 2560, 1440);
    rot_plane b2k = crop_fractional(&doc2k, 4.5, 56.0, 2560, 1440);
    rot_motion_work *w2k = NULL;
    assert(rot_motion_open(2560, 1440, &w2k) == ROT_OK);
    assert(w2k->scale == 8u && w2k->fft_full.fw == 512u && w2k->fft_full.fh == 256u);
    rot_motion_eval ev_2k = rot_motion_eval_at(w2k, &a2k, NULL, &b2k, NULL, 0.5, 48.0);
    assert(ev_2k.blocks > 0u && ev_2k.agreement >= 0.90);

    free(a2k.luma);
    free(b2k.luma);
    free(doc2k.luma);
    rot_motion_close(w2k);
    free(m720);
    free(a720.luma);
    free(b720.luma);
    free(text720.luma);
    rot_motion_close(w720);
    free(edge_mask);
    free(a320.luma);
    free(b320.luma);
    free(text320.luma);
    rot_motion_close(w320);
}

static void test_refine_and_tiny_grid(void) {
    /* Sparse masked neighborhood in rot_motion_refine_int must not drift top-left. */
    rot_plane blank = plane_alloc(256, 256);
    memset(blank.luma, 180, 256u * 256u);
    uint8_t *mostly_masked = malloc(256u * 256u);
    assert(mostly_masked != NULL);
    memset(mostly_masked, 1, 256u * 256u);
    rot_motion_work *w256 = NULL;
    assert(rot_motion_open(256, 256, &w256) == ROT_OK);
    int32_t out_dx = 0;
    int32_t out_dy = 0;
    rot_motion_refine_int(w256, &blank, mostly_masked, &blank, mostly_masked, 12, -16, 4u, &out_dx, &out_dy);
    assert(out_dx == 12 && out_dy == -16);
    free(mostly_masked);
    free(blank.luma);
    rot_motion_close(w256);

    /* rot_motion_refine_subpix must never return a lower rank_score than its integer start. */
    rot_plane text = make_text_canvas(340, 420, 811);
    rot_plane a = crop_fractional(&text, 4.0, 20.0, 320, 360);
    rot_plane b = crop_fractional(&text, 4.0, 20.0, 320, 360);
    /* Corrupt one small patch so LK sees slight residual while (0, 0) remains exact globally. */
    for (uint32_t y = 24u; y < 72u; y++) {
        for (uint32_t x = 24u; x < 72u; x++) {
            b.luma[(size_t)y * 320u + x] = (uint8_t)(b.luma[(size_t)y * 320u + x] ^ 0x3fu);
        }
    }
    rot_motion_work *w320 = NULL;
    assert(rot_motion_open(320, 360, &w320) == ROT_OK);
    rot_motion_eval base = rot_motion_eval_at(w320, &a, NULL, &b, NULL, 0.0, 0.0);
    rot_motion_eval sub = rot_motion_refine_subpix(w320, &a, NULL, &b, NULL, 0, 0, ROT_MOTION_SUBPIX_ITERS);
    assert(sub.blocks > 0u && sub.rank_score >= base.rank_score);
    free(a.luma);
    free(b.luma);
    free(text.luma);
    rot_motion_close(w320);

    /* Tiny 48x48 view shifted so overlap has < 4 blocks remains matchable via clamped min_blocks_for_grid. */
    rot_plane tiny_doc = make_map_canvas(120, 120, 812);
    for (uint32_t y = 8u; y < 100u; y += 12u) {
        for (uint32_t x = 8u; x < 100u; x += 12u) {
            draw_glyph(&tiny_doc, x, y, x * 31u + y * 17u, 20u);
        }
    }
    rot_plane ta = crop_fractional(&tiny_doc, 10.0, 10.0, 48, 48);
    rot_plane tb = crop_fractional(&tiny_doc, 22.0, 22.0, 48, 48);
    rot_motion_work *wtiny = NULL;
    assert(rot_motion_open(48, 48, &wtiny) == ROT_OK);
    rot_motion_eval tev = rot_motion_eval_at(wtiny, &ta, NULL, &tb, NULL, 12.0, 12.0);
    assert(tev.blocks >= 1u && tev.agreement >= 0.90);
    rot_motion tm = {0};
    assert(rot_motion_estimate(wtiny, &ta, NULL, &tb, NULL, NULL, &tm) == ROT_OK);
    assert(hypot(tm.x - 12.0, tm.y - 12.0) < 0.25 && tm.blocks >= 1u);
    free(ta.luma);
    free(tb.luma);
    free(tiny_doc.luma);
    rot_motion_close(wtiny);
}

static void test_low_texture_flicker_and_aspect_bounds(void) {
    /* Low-texture scene (only 6 faint blocks) with clipped brightness flicker and sub-pixel shift. */
    uint32_t w = 320;
    uint32_t h = 360;
    rot_plane doc = plane_alloc(w + 24u, h + 120u);
    memset(doc.luma, 250, (size_t)doc.width * doc.height);
    static const uint32_t pos[][2] = {
        {40, 40}, {200, 60}, {100, 160}, {220, 220}, {60, 290}, {180, 330},
    };
    for (size_t k = 0; k < sizeof pos / sizeof *pos; k++) {
        for (uint32_t g = 0; g < 3u; g++) {
            draw_glyph(&doc, pos[k][0] + g * 8u, pos[k][1], (uint32_t)(900u + k * 7u + g), 175u);
        }
    }
    double dx = 0.35;
    double dy = 24.40;
    rot_plane a = crop_fractional(&doc, 4.0, 8.0, w, h);
    rot_plane b = crop_fractional(&doc, 4.0 + dx, 8.0 + dy, w, h);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        b.luma[i] = clamp_u8((double)b.luma[i] + 8.0);
    }

    rot_motion_work *work = NULL;
    assert(rot_motion_open(w, h, &work) == ROT_OK);
    rot_motion m = {0};
    assert(rot_motion_estimate(work, &a, NULL, &b, NULL, NULL, &m) == ROT_OK);
    assert(hypot(m.x - dx, m.y - dy) < 0.25);
    assert(m.agreement >= 0.80);
    free(a.luma);
    free(b.luma);
    free(doc.luma);
    rot_motion_close(work);

    /* Extreme aspect ratios must keep FFT scratch bounded (<= 256 * 1024 points). */
    static const uint32_t extreme[][2] = {
        {64, 32768},
        {32768, 64},
        {24, 32768},
        {4, 32768},
    };
    for (size_t i = 0; i < sizeof extreme / sizeof *extreme; i++) {
        rot_motion_work *ew = NULL;
        assert(rot_motion_open(extreme[i][0], extreme[i][1], &ew) == ROT_OK && ew != NULL);
        assert((uint64_t)ew->fft_full.fw * ew->fft_full.fh <= 256u * 1024u);
        rot_motion_close(ew);
    }
}

static void test_target_cache_and_2560_masks(void) {
    uint32_t w = 2560;
    uint32_t h = 1440;
    rot_plane doc = make_text_canvas(w + 48u, h + 320u, 850);
    double dx = 3.35;
    double dy = 142.65;
    rot_plane a = crop_fractional(&doc, 8.0, 20.0, w, h);
    rot_plane a2 = crop_fractional(&doc, 14.0, 36.0, w, h);
    rot_plane b = crop_fractional(&doc, 8.0 + dx, 20.0 + dy, w, h);
    free(doc.luma);

    uint8_t *zero_mask = calloc((size_t)w * h, 1);
    uint8_t *hdr_mask = calloc((size_t)w * h, 1);
    assert(zero_mask != NULL && hdr_mask != NULL);
    memset(hdr_mask, 1, (size_t)64u * w);

    rot_motion_work *work = NULL;
    assert(rot_motion_open(w, h, &work) == ROT_OK);

    rot_motion plain = {0};
    double t0 = now_ms();
    assert(rot_motion_estimate(work, &a, NULL, &b, NULL, NULL, &plain) == ROT_OK);
    double dt_plain = now_ms() - t0;

    rot_motion zmask = {0};
    t0 = now_ms();
    assert(rot_motion_estimate(work, &a, zero_mask, &b, zero_mask, NULL, &zmask) == ROT_OK);
    double dt_zmask = now_ms() - t0;
    assert(zmask.x == plain.x && zmask.y == plain.y && zmask.agreement == plain.agreement &&
           zmask.rival == plain.rival && zmask.blocks == plain.blocks);

    rot_motion pmask = {0};
    t0 = now_ms();
    assert(rot_motion_estimate(work, &a, hdr_mask, &b, hdr_mask, NULL, &pmask) == ROT_OK);
    double dt_pmask = now_ms() - t0;
    assert(hypot(pmask.x - dx, pmask.y - dy) < 0.25 && pmask.agreement >= 0.90);

    /* Prepared target must produce bit-identical results across repeated calls. */
    rot_motion plain_a2 = {0};
    assert(rot_motion_estimate(work, &a2, NULL, &b, NULL, NULL, &plain_a2) == ROT_OK);

    rot_motion_prepare_target(work, &b, NULL);
    rot_motion cached1 = {0};
    rot_motion cached2 = {0};
    assert(rot_motion_estimate(work, &a, NULL, &b, NULL, NULL, &cached1) == ROT_OK);
    assert(rot_motion_estimate(work, &a2, NULL, &b, NULL, NULL, &cached2) == ROT_OK);
    assert(cached1.x == plain.x && cached1.y == plain.y && cached1.agreement == plain.agreement &&
           cached1.rival == plain.rival && cached1.blocks == plain.blocks);
    assert(cached2.x == plain_a2.x && cached2.y == plain_a2.y && cached2.agreement == plain_a2.agreement &&
           cached2.rival == plain_a2.rival && cached2.blocks == plain_a2.blocks);

    /* Measure 8 repeated full-search calls with cached target vs uncached. */
    t0 = now_ms();
    for (uint32_t k = 0; k < 8u; k++) {
        rot_motion tmp = {0};
        assert(rot_motion_estimate(work, (k & 1u) ? &a2 : &a, NULL, &b, NULL, NULL, &tmp) == ROT_OK);
    }
    double dt_cached_avg = (now_ms() - t0) / 8.0;

    /* Partial-header mask with prepared target must also be bit-identical. */
    rot_motion_prepare_target(work, &b, hdr_mask);
    rot_motion pm_cached = {0};
    assert(rot_motion_estimate(work, &a, hdr_mask, &b, hdr_mask, NULL, &pm_cached) == ROT_OK);
    assert(pm_cached.x == pmask.x && pm_cached.y == pmask.y && pm_cached.agreement == pmask.agreement &&
           pm_cached.rival == pmask.rival && pm_cached.blocks == pmask.blocks);

    /* Auto-clear on dimension mismatch and explicit clear_target. */
    rot_plane bad_b = plane_alloc(320, 240);
    rot_motion dummy = {0};
    assert(rot_motion_estimate(work, &a, NULL, &bad_b, NULL, NULL, &dummy) == ROT_ERR_INVALID_ARG);
    assert(!work->target_active);
    rot_motion_prepare_target(work, &b, NULL);
    assert(work->target_active);
    rot_motion_clear_target(work);
    assert(!work->target_active);

    printf("  2560x1440 masks/cache: plain=%.2f ms zero_mask=%.2f ms hdr_mask=%.2f ms cached_avg=%.2f ms\n", dt_plain,
           dt_zmask, dt_pmask, dt_cached_avg);

    free(bad_b.luma);
    free(zero_mask);
    free(hdr_mask);
    free(a.luma);
    free(a2.luma);
    free(b.luma);
    rot_motion_close(work);
}

static void test_large_sizes_and_timings(void) {
    static const uint32_t sizes[][2] = {
        {900, 800},
        {1800, 1600},
        {2560, 1440},
    };
    for (size_t s = 0; s < sizeof sizes / sizeof *sizes; s++) {
        uint32_t w = sizes[s][0];
        uint32_t h = sizes[s][1];
        rot_plane doc = make_text_canvas(w + 24u, h + 260u, 700u + (uint64_t)s);
        double dx = 3.35;
        double dy = 142.65;
        rot_plane a = crop_fractional(&doc, 8.0, 20.0, w, h);
        rot_plane b = crop_fractional(&doc, 8.0 + dx, 20.0 + dy, w, h);
        free(doc.luma);

        rot_motion_work *work = NULL;
        assert(rot_motion_open(w, h, &work) == ROT_OK);

        rot_motion m = {0};
        double t0 = now_ms();
        assert(rot_motion_estimate(work, &a, NULL, &b, NULL, NULL, &m) == ROT_OK);
        double dt_full = now_ms() - t0;
        assert(hypot(m.x - dx, m.y - dy) < 0.25);
        assert(m.agreement >= 0.90);

        rot_motion_hint hnt = {.x = dx + 12.0, .y = dy - 10.0, .radius = 40.0};
        rot_motion mh = {0};
        double th0 = now_ms();
        assert(rot_motion_estimate(work, &a, NULL, &b, NULL, &hnt, &mh) == ROT_OK);
        double dt_hint = now_ms() - th0;
        assert(hypot(mh.x - dx, mh.y - dy) < 0.25);
        assert(mh.agreement >= 0.90);

        printf("  %ux%u: full=%.2f ms hint=%.2f ms err=(%.3f, %.3f) ag=%.3f rival=%.3f blks=%u\n", w, h, dt_full,
               dt_hint, hypot(m.x - dx, m.y - dy), hypot(mh.x - dx, mh.y - dy), m.agreement, m.rival, m.blocks);

        free(a.luma);
        free(b.luma);
        rot_motion_close(work);
    }
}

static void test_target_cache_in_place_mutation(void) {
    uint32_t w = 320;
    uint32_t h = 360;
    rot_plane doc = make_text_canvas(w + 64u, h + 200u, 871);
    rot_plane a = crop_fractional(&doc, 8.0, 20.0, w, h);
    rot_plane b = crop_fractional(&doc, 12.0, 68.0, w, h);
    rot_plane b_next = crop_fractional(&doc, 16.0, 124.0, w, h);
    free(doc.luma);

    uint8_t *mut_mask = calloc((size_t)w * h, 1);
    assert(mut_mask != NULL);
    rot_motion_work *work = NULL;
    assert(rot_motion_open(w, h, &work) == ROT_OK);

    rot_motion_prepare_target(work, &b, mut_mask);
    rot_motion m1 = {0};
    assert(rot_motion_estimate(work, &a, NULL, &b, mut_mask, NULL, &m1) == ROT_OK);
    assert(hypot(m1.x - 4.0, m1.y - 48.0) < 0.25);

    /* Mutating b.luma in place must miss the cached spectrum and return the new shift. */
    memcpy(b.luma, b_next.luma, (size_t)w * h);
    rot_motion m2 = {0};
    assert(rot_motion_estimate(work, &a, NULL, &b, mut_mask, NULL, &m2) == ROT_OK);
    assert(hypot(m2.x - 8.0, m2.y - 104.0) < 0.25);
    assert(!work->target_active);

    /* Mutating b_mask in place after prepare must invalidate the empty-mask cache hit. */
    rot_motion_prepare_target(work, &b, mut_mask);
    memset(mut_mask, 1, (size_t)w * h);
    rot_motion m3 = {0};
    assert(rot_motion_estimate(work, &a, NULL, &b, mut_mask, NULL, &m3) == ROT_ERR_EMPTY);

    free(mut_mask);
    free(a.luma);
    free(b.luma);
    free(b_next.luma);
    rot_motion_close(work);
}

int main(void) {
    test_api_boundaries();
    test_shifts_and_compression();
    test_brightness_and_fixed_masks();
    test_moving_fade_and_hints();
    test_unrelated_and_table_rival();
    test_1d_fractional_and_guards();
    test_refine_and_tiny_grid();
    test_low_texture_flicker_and_aspect_bounds();
    test_target_cache_and_2560_masks();
    test_target_cache_in_place_mutation();
    test_large_sizes_and_timings();
    printf("test_motion: all assertions passed\n");
    return 0;
}
