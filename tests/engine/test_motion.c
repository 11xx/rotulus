#define _POSIX_C_SOURCE 200809L

#include "engine/motion.h"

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
    static double dct_c[8][8];
    static bool dct_ready = false;
    if (!dct_ready) {
        for (int u = 0; u < 8; u++) {
            double alpha = u == 0 ? sqrt(1.0 / 8.0) : sqrt(2.0 / 8.0);
            for (int x = 0; x < 8; x++) {
                dct_c[u][x] = alpha * cos(((2.0 * (double)x + 1.0) * (double)u * TEST_PI) / 16.0);
            }
        }
        dct_ready = true;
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

int main(void) {
    test_api_boundaries();
    test_shifts_and_compression();
    test_brightness_and_fixed_masks();
    test_moving_fade_and_hints();
    test_unrelated_and_table_rival();
    test_large_sizes_and_timings();
    printf("test_motion: all assertions passed\n");
    return 0;
}
