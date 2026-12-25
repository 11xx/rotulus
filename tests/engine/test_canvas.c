#define _GNU_SOURCE

#include "engine/canvas.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__)
#define RUNNING_UNDER_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define RUNNING_UNDER_ASAN 1
#else
#define RUNNING_UNDER_ASAN 0
#endif
#else
#define RUNNING_UNDER_ASAN 0
#endif

enum {
    TILE_BYTES = ROT_CANVAS_TILE * ROT_CANVAS_TILE * 4,
};

static double now_seconds(void) {
    struct timespec ts;
    int rc = clock_gettime(CLOCK_MONOTONIC, &ts);
    assert(rc == 0);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static uint8_t luma_of(uint8_t r, uint8_t g, uint8_t b) {
    return (uint8_t)((77U * r + 150U * g + 29U * b) >> 8);
}

static void make_test_root(char *buf, size_t cap) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    int n = 0;
    if (xdg != NULL && xdg[0] != '\0') {
        n = snprintf(buf, cap, "%s/rotulus/canvas-test-%ld", xdg, (long)getpid());
    } else {
        const char *home = getenv("HOME");
        assert(home != NULL && home[0] != '\0');
        n = snprintf(buf, cap, "%s/.cache/rotulus/canvas-test-%ld", home, (long)getpid());
    }
    assert(n > 0 && (size_t)n < cap);
}

static void make_ramp_quality(uint8_t *arr, uint32_t len, uint8_t max_q) {
    for (uint32_t i = 0; i < len; ++i) {
        uint32_t d = i < (len - 1U - i) ? i : (len - 1U - i);
        uint32_t q = d + 2U;
        if (q > max_q) {
            q = max_q;
        }
        arr[i] = (uint8_t)q;
    }
}

static void fill_pattern_frame(uint8_t *pixels, uint32_t w, uint32_t h, int32_t ox, int32_t oy, bool bgr) {
    for (uint32_t y = 0; y < h; ++y) {
        int32_t gy = oy + (int32_t)y;
        uint8_t *row = pixels + (size_t)y * w * 4U;
        for (uint32_t x = 0; x < w; ++x) {
            int32_t gx = ox + (int32_t)x;
            uint8_t r = (uint8_t)((uint32_t)(gx * 3 + gy * 7) & 255U);
            uint8_t g = (uint8_t)((uint32_t)(gx * 5 - gy * 11 + 41) & 255U);
            uint8_t b = (uint8_t)((uint32_t)((gx >> 3) * 19 + (gy >> 3) * 23) & 255U);
            row[x * 4 + 0] = bgr ? b : r;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = bgr ? r : b;
            row[x * 4 + 3] = 0xAA;
        }
    }
}

static void fill_solid_rgb(uint8_t *pixels, size_t count, uint8_t r, uint8_t g, uint8_t b) {
    for (size_t i = 0; i < count; ++i) {
        pixels[i * 4 + 0] = r;
        pixels[i * 4 + 1] = g;
        pixels[i * 4 + 2] = b;
        pixels[i * 4 + 3] = 0;
    }
}

static void fill_xorshift_bytes(uint8_t *buf, size_t len, uint32_t seed) {
    uint32_t s = seed;
    for (size_t i = 0; i < len; ++i) {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        buf[i] = (uint8_t)(s & 255U);
    }
}

static void test_peak_rss_200mp(const char *spill_dir) {
    struct rusage ru_start;
    assert(getrusage(RUSAGE_SELF, &ru_start) == 0);
    uint64_t start_rss = (uint64_t)ru_start.ru_maxrss * 1024ULL;

    const size_t budget = 16U * 1024U * 1024U;
    rot_canvas_config cfg = {
        .memory_bytes = budget,
        .spill_dir = spill_dir,
    };
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    const uint32_t vw = 2048;
    const uint32_t vh = 512;
    const int32_t step = 256;
    const uint32_t frames = 391; /* 2048 * (512 + 390 * 256) = 205,520,896 px (> 200 MP) */
    uint8_t *pix = malloc((size_t)vw * vh * 4U);
    uint8_t *qrow = malloc(vh);
    uint8_t *qcol = malloc(vw);
    assert(pix != NULL && qrow != NULL && qcol != NULL);
    make_ramp_quality(qrow, vh, 255);
    make_ramp_quality(qcol, vw, 255);

    rot_view_quality vq = {.row = qrow, .column = qcol};
    rot_frame frame = {vw, vh, (size_t)vw * 4U, pix, false};

    for (uint32_t f = 0; f < frames; ++f) {
        int32_t y = (int32_t)f * step;
        for (uint32_t r = 0; r < vh; ++r) {
            int32_t gy = y + (int32_t)r;
            uint8_t *dst = pix + (size_t)r * vw * 4U;
            uint8_t rv = (uint8_t)((uint32_t)(gy * 3) & 255U);
            uint8_t gv = (uint8_t)((uint32_t)(gy >> 4) & 255U);
            for (uint32_t x = 0; x < vw; ++x) {
                dst[x * 4 + 0] = rv;
                dst[x * 4 + 1] = gv;
                dst[x * 4 + 2] = (uint8_t)(x & 255U);
                dst[x * 4 + 3] = 0;
            }
        }
        assert(rot_canvas_paint(c, &frame, 0, y, &vq) == ROT_OK);
    }

    rot_box bounds = {0};
    assert(rot_canvas_bounds(c, &bounds));
    assert(bounds.x0 == 0 && bounds.x1 == (int32_t)vw);
    assert(bounds.y0 == 0 && bounds.y1 == (int32_t)(vh + (frames - 1U) * (uint32_t)step));
    assert((uint64_t)(bounds.x1 - bounds.x0) * (uint64_t)(bounds.y1 - bounds.y0) > 200000000ULL);

    rot_canvas_stats st = rot_canvas_statistics(c);
    assert(st.memory_bytes >= budget && st.memory_bytes <= budget + 2U * 1024U * 1024U);
    assert(st.tiles == 8U * (((uint32_t)bounds.y1 + ROT_CANVAS_TILE - 1U) / ROT_CANVAS_TILE));
    assert(st.spilled_bytes > 0);

    uint8_t sample[64 * 4];
    int32_t check_ys[3] = {10, bounds.y1 / 2, bounds.y1 - 20};
    for (size_t k = 0; k < 3; ++k) {
        int32_t cy = check_ys[k];
        assert(rot_canvas_read(c, (rot_box){100, cy, 164, cy + 1}, sample, sizeof sample) == ROT_OK);
        for (uint32_t x = 0; x < 64; ++x) {
            assert(sample[x * 4 + 0] == (uint8_t)((uint32_t)(cy * 3) & 255U));
            assert(sample[x * 4 + 1] == (uint8_t)((uint32_t)(cy >> 4) & 255U));
            assert(sample[x * 4 + 2] == (uint8_t)((100U + x) & 255U));
            assert(sample[x * 4 + 3] == 255);
        }
    }

    struct rusage ru_end;
    assert(getrusage(RUSAGE_SELF, &ru_end) == 0);
    uint64_t end_peak = (uint64_t)ru_end.ru_maxrss * 1024ULL;
    uint64_t added_peak = end_peak > start_rss ? end_peak - start_rss : 0ULL;
    printf("200MP peak RSS delta: %.2f MiB (start %.2f MiB, peak %.2f MiB, budget %.2f MiB, limit %.2f MiB)\n",
           (double)added_peak / (1024.0 * 1024.0), (double)start_rss / (1024.0 * 1024.0),
           (double)end_peak / (1024.0 * 1024.0), (double)budget / (1024.0 * 1024.0),
           (double)(budget + 10U * 1024U * 1024U) / (1024.0 * 1024.0));
    if (!RUNNING_UNDER_ASAN) {
        assert(added_peak <= budget + 10U * 1024U * 1024U);
    }

    free(pix);
    free(qrow);
    free(qcol);
    rot_canvas_close(c);
}

static void check_pattern_readback(rot_canvas *c, int32_t ox, int32_t oy, uint32_t w, uint32_t h, uint8_t expected_q) {
    rot_box rbox = {ox - 12, oy - 10, ox + (int32_t)w + 15, oy + (int32_t)h + 9};
    uint32_t rw = (uint32_t)(rbox.x1 - rbox.x0);
    uint32_t rh = (uint32_t)(rbox.y1 - rbox.y0);
    uint8_t *rgba = malloc((size_t)rw * rh * 4U);
    uint8_t *luma = malloc((size_t)rw * rh);
    uint8_t *qual = malloc((size_t)rw * rh);
    assert(rgba != NULL && luma != NULL && qual != NULL);
    memset(rgba, 0xCC, (size_t)rw * rh * 4U);
    memset(luma, 0xCC, (size_t)rw * rh);
    memset(qual, 0xCC, (size_t)rw * rh);

    assert(rot_canvas_read(c, rbox, rgba, (size_t)rw * 4U) == ROT_OK);
    assert(rot_canvas_read_luma(c, rbox, luma, qual, rw) == ROT_OK);

    for (uint32_t ry = 0; ry < rh; ++ry) {
        int32_t gy = rbox.y0 + (int32_t)ry;
        for (uint32_t rx = 0; rx < rw; ++rx) {
            int32_t gx = rbox.x0 + (int32_t)rx;
            const uint8_t *p = rgba + ((size_t)ry * rw + rx) * 4U;
            size_t idx = (size_t)ry * rw + rx;
            bool inside = gx >= ox && gx < ox + (int32_t)w && gy >= oy && gy < oy + (int32_t)h;
            if (!inside) {
                assert(p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 0);
                assert(luma[idx] == 0 && qual[idx] == 0);
            } else {
                uint8_t r = (uint8_t)((uint32_t)(gx * 3 + gy * 7) & 255U);
                uint8_t g = (uint8_t)((uint32_t)(gx * 5 - gy * 11 + 41) & 255U);
                uint8_t bl = (uint8_t)((uint32_t)((gx >> 3) * 19 + (gy >> 3) * 23) & 255U);
                assert(p[0] == r && p[1] == g && p[2] == bl && p[3] == 255);
                assert(luma[idx] == luma_of(r, g, bl));
                assert(qual[idx] == expected_q);
            }
        }
    }
    free(rgba);
    free(luma);
    free(qual);
}

static void test_negative_and_borders(const char *spill_dir) {
    rot_canvas_config cfg = {
        .memory_bytes = 4U * TILE_BYTES,
        .spill_dir = spill_dir,
    };
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    rot_box b = {1, 2, 3, 4};
    assert(!rot_canvas_bounds(c, &b));
    assert(b.x0 == 1 && b.y0 == 2 && b.x1 == 3 && b.y1 == 4);

    const uint32_t w = 300;
    const uint32_t h = 280;
    uint8_t *pix = malloc((size_t)w * h * 4U);
    uint8_t qrow[280];
    uint8_t qcol[300];
    assert(pix != NULL);
    memset(qrow, 120, sizeof qrow);
    memset(qcol, 150, sizeof qcol);

    /* Straddle x = -256, 0 and y = -256, 0 across 3x3 tiles. */
    int32_t ox = -260;
    int32_t oy = -260;
    fill_pattern_frame(pix, w, h, ox, oy, true);
    rot_frame fr = {w, h, (size_t)w * 4U, pix, true};
    rot_view_quality vq = {.row = qrow, .column = qcol};
    assert(rot_canvas_paint(c, &fr, ox, oy, &vq) == ROT_OK);
    assert(rot_canvas_bounds(c, &b));
    assert(b.x0 == ox && b.y0 == oy && b.x1 == ox + (int32_t)w && b.y1 == oy + (int32_t)h);

    check_pattern_readback(c, ox, oy, w, h, 120);

    /* Fully outside box returns all zeroes. */
    rot_box far_box = {10000, -10000, 10032, -9968};
    uint8_t far_rgba[32 * 32 * 4];
    uint8_t far_luma[32 * 32];
    uint8_t far_qual[32 * 32];
    memset(far_rgba, 0xFF, sizeof far_rgba);
    memset(far_luma, 0xFF, sizeof far_luma);
    memset(far_qual, 0xFF, sizeof far_qual);
    assert(rot_canvas_read(c, far_box, far_rgba, 32 * 4) == ROT_OK);
    assert(rot_canvas_read_luma(c, far_box, far_luma, far_qual, 32) == ROT_OK);
    for (size_t i = 0; i < sizeof far_rgba; ++i) {
        assert(far_rgba[i] == 0);
    }
    for (size_t i = 0; i < sizeof far_luma; ++i) {
        assert(far_luma[i] == 0 && far_qual[i] == 0);
    }

    free(pix);
    rot_canvas_close(c);
}

static void test_budget_4_tiles_2000_tiles(const char *spill_dir) {
    rot_canvas_config cfg = {
        .memory_bytes = 4U * TILE_BYTES,
        .spill_dir = spill_dir,
    };
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    const int32_t tiles_x = 40;
    const int32_t tiles_y = 50; /* 2,000 tiles */
    uint8_t *tile_pix = malloc(TILE_BYTES);
    uint8_t q[ROT_CANVAS_TILE];
    assert(tile_pix != NULL);
    memset(q, 200, sizeof q);

    rot_view_quality vq = {.row = q, .column = q};
    rot_frame fr = {ROT_CANVAS_TILE, ROT_CANVAS_TILE, ROT_CANVAS_TILE * 4U, tile_pix, false};

    for (int32_t ty = -10; ty < tiles_y - 10; ++ty) {
        for (int32_t tx = -5; tx < tiles_x - 5; ++tx) {
            uint8_t base_r = (uint8_t)((uint32_t)(tx * 37 + ty * 13) & 255U);
            uint8_t base_g = (uint8_t)((uint32_t)(tx * 17 + ty * 53) & 255U);
            for (uint32_t ly = 0; ly < ROT_CANVAS_TILE; ++ly) {
                uint8_t *row = tile_pix + (size_t)ly * ROT_CANVAS_TILE * 4U;
                for (uint32_t lx = 0; lx < ROT_CANVAS_TILE; ++lx) {
                    row[lx * 4 + 0] = (uint8_t)(base_r + (lx >> 2));
                    row[lx * 4 + 1] = (uint8_t)(base_g + (ly >> 2));
                    row[lx * 4 + 2] = (uint8_t)((lx ^ ly) & 255U);
                    row[lx * 4 + 3] = 0;
                }
            }
            assert(rot_canvas_paint(c, &fr, tx * ROT_CANVAS_TILE, ty * ROT_CANVAS_TILE, &vq) == ROT_OK);
        }
    }

    rot_canvas_stats st = rot_canvas_statistics(c);
    assert(st.tiles == (size_t)(tiles_x * tiles_y));
    assert(st.memory_bytes > 4U * TILE_BYTES && st.memory_bytes <= 4U * TILE_BYTES + 1024U * 1024U);
    assert(st.spilled_bytes > 0);

    uint8_t *out = malloc(TILE_BYTES);
    assert(out != NULL);
    for (int32_t ty = -10; ty < tiles_y - 10; ++ty) {
        for (int32_t tx = -5; tx < tiles_x - 5; ++tx) {
            rot_box bx = {
                .x0 = tx * ROT_CANVAS_TILE,
                .y0 = ty * ROT_CANVAS_TILE,
                .x1 = (tx + 1) * ROT_CANVAS_TILE,
                .y1 = (ty + 1) * ROT_CANVAS_TILE,
            };
            assert(rot_canvas_read(c, bx, out, ROT_CANVAS_TILE * 4U) == ROT_OK);
            uint8_t base_r = (uint8_t)((uint32_t)(tx * 37 + ty * 13) & 255U);
            uint8_t base_g = (uint8_t)((uint32_t)(tx * 17 + ty * 53) & 255U);
            for (uint32_t ly = 0; ly < ROT_CANVAS_TILE; ++ly) {
                const uint8_t *row = out + (size_t)ly * ROT_CANVAS_TILE * 4U;
                for (uint32_t lx = 0; lx < ROT_CANVAS_TILE; ++lx) {
                    assert(row[lx * 4 + 0] == (uint8_t)(base_r + (lx >> 2)));
                    assert(row[lx * 4 + 1] == (uint8_t)(base_g + (ly >> 2)));
                    assert(row[lx * 4 + 2] == (uint8_t)((lx ^ ly) & 255U));
                    assert(row[lx * 4 + 3] == 255);
                }
            }
        }
    }

    /* Clean tiles evicted on a second read pass must not write to spill again. */
    uint64_t spill_after_first = rot_canvas_statistics(c).spilled_bytes;
    for (int32_t tx = -5; tx < 15; ++tx) {
        rot_box bx = {tx * ROT_CANVAS_TILE, -10 * ROT_CANVAS_TILE, (tx + 1) * ROT_CANVAS_TILE, -9 * ROT_CANVAS_TILE};
        assert(rot_canvas_read(c, bx, out, ROT_CANVAS_TILE * 4U) == ROT_OK);
    }
    assert(rot_canvas_statistics(c).spilled_bytes == spill_after_first);

    free(out);
    free(tile_pix);
    rot_canvas_close(c);
}

static void test_order_independence(const char *spill_dir) {
    rot_canvas_config cfg = {
        .memory_bytes = 4U * TILE_BYTES,
        .spill_dir = spill_dir,
    };
    rot_canvas *a = NULL;
    rot_canvas *b = NULL;
    assert(rot_canvas_open(&cfg, &a) == ROT_OK);
    assert(rot_canvas_open(&cfg, &b) == ROT_OK);

    const uint32_t w = 200;
    const uint32_t h = 200;
    uint8_t *p1 = malloc((size_t)w * h * 4U);
    uint8_t *p2 = malloc((size_t)w * h * 4U);
    uint8_t *p3 = malloc((size_t)w * h * 4U);
    uint8_t q1[200];
    uint8_t q2[200];
    uint8_t q3[200];
    assert(p1 != NULL && p2 != NULL && p3 != NULL);

    fill_pattern_frame(p1, w, h, 10, 20, false);
    fill_pattern_frame(p2, w, h, 300, 400, true);
    fill_pattern_frame(p3, w, h, -50, 90, false);
    for (uint32_t i = 0; i < 200; ++i) {
        q1[i] = (uint8_t)(10U + (i % 70U) * 3U);
        q2[i] = (uint8_t)(11U + ((199U - i) % 70U) * 3U);
        q3[i] = (uint8_t)(12U + ((i * 7U) % 70U) * 3U);
    }

    rot_frame f1 = {w, h, (size_t)w * 4U, p1, false};
    rot_frame f2 = {w, h, (size_t)w * 4U, p2, true};
    rot_frame f3 = {w, h, (size_t)w * 4U, p3, false};
    rot_view_quality v1 = {q1, q1, NULL};
    rot_view_quality v2 = {q2, q2, NULL};
    rot_view_quality v3 = {q3, q3, NULL};

    assert(rot_canvas_paint(a, &f1, 0, 0, &v1) == ROT_OK);
    assert(rot_canvas_paint(a, &f2, 50, 40, &v2) == ROT_OK);
    assert(rot_canvas_paint(a, &f3, 25, 80, &v3) == ROT_OK);

    assert(rot_canvas_paint(b, &f3, 25, 80, &v3) == ROT_OK);
    assert(rot_canvas_paint(b, &f1, 0, 0, &v1) == ROT_OK);
    assert(rot_canvas_paint(b, &f2, 50, 40, &v2) == ROT_OK);

    rot_box ba = {0};
    rot_box bb = {0};
    assert(rot_canvas_bounds(a, &ba) && rot_canvas_bounds(b, &bb));
    assert(ba.x0 == bb.x0 && ba.y0 == bb.y0 && ba.x1 == bb.x1 && ba.y1 == bb.y1);

    uint32_t rw = (uint32_t)(ba.x1 - ba.x0);
    uint32_t rh = (uint32_t)(ba.y1 - ba.y0);
    uint8_t *ra = malloc((size_t)rw * rh * 4U);
    uint8_t *rb = malloc((size_t)rw * rh * 4U);
    assert(ra != NULL && rb != NULL);
    assert(rot_canvas_read(a, ba, ra, (size_t)rw * 4U) == ROT_OK);
    assert(rot_canvas_read(b, bb, rb, (size_t)rw * 4U) == ROT_OK);
    assert(memcmp(ra, rb, (size_t)rw * rh * 4U) == 0);

    free(ra);
    free(rb);
    free(p1);
    free(p2);
    free(p3);
    rot_canvas_close(a);
    rot_canvas_close(b);
}

static void test_fixed_cells(const char *spill_dir) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = spill_dir};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    uint8_t p_fixed[64 * 64 * 4];
    uint8_t p_clean[64 * 64 * 4];
    uint8_t q_hi[64];
    uint8_t q_low[64];
    uint8_t fixed_map[8 * 8];
    memset(q_hi, 200, sizeof q_hi);
    memset(q_low, 5, sizeof q_low);
    memset(fixed_map, 0, sizeof fixed_map);
    fixed_map[1 * 8 + 2] = 1; /* cell x=[16..24), y=[8..16) */

    fill_solid_rgb(p_fixed, 64U * 64U, 250, 10, 10);
    fill_solid_rgb(p_clean, 64U * 64U, 10, 240, 20);
    rot_frame f_fixed = {64, 64, 64 * 4U, p_fixed, false};
    rot_frame f_clean = {64, 64, 64 * 4U, p_clean, false};
    rot_view_quality v_fixed = {q_hi, q_hi, fixed_map};
    rot_view_quality v_low = {q_low, q_low, NULL};

    assert(rot_canvas_paint(c, &f_fixed, 0, 0, &v_fixed) == ROT_OK);
    uint8_t luma[64 * 64];
    uint8_t qual[64 * 64];
    assert(rot_canvas_read_luma(c, (rot_box){0, 0, 64, 64}, luma, qual, 64) == ROT_OK);
    for (uint32_t y = 0; y < 64; ++y) {
        for (uint32_t x = 0; x < 64; ++x) {
            bool in_cell = x >= 16 && x < 24 && y >= 8 && y < 16;
            assert(qual[y * 64 + x] == (in_cell ? 1 : 200));
        }
    }

    /* Low-quality non-fixed view replaces only the fixed cell (5 > 1, 5 < 200). */
    assert(rot_canvas_paint(c, &f_clean, 0, 0, &v_low) == ROT_OK);
    uint8_t rgba[64 * 64 * 4];
    assert(rot_canvas_read(c, (rot_box){0, 0, 64, 64}, rgba, 64 * 4) == ROT_OK);
    for (uint32_t y = 0; y < 64; ++y) {
        for (uint32_t x = 0; x < 64; ++x) {
            bool in_cell = x >= 16 && x < 24 && y >= 8 && y < 16;
            const uint8_t *p = rgba + (y * 64 + x) * 4;
            assert(p[0] == (in_cell ? 10 : 250));
            assert(p[1] == (in_cell ? 240 : 10));
            assert(p[3] == 255);
        }
    }
    rot_canvas_close(c);
}

static void test_distrust_then_repaint(const char *spill_dir) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = spill_dir};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    uint8_t p_old[64 * 64 * 4];
    uint8_t p_new[64 * 64 * 4];
    uint8_t q_hi[64];
    uint8_t q_low[64];
    memset(q_hi, 200, sizeof q_hi);
    memset(q_low, 5, sizeof q_low);
    fill_solid_rgb(p_old, 64U * 64U, 250, 10, 10);
    fill_solid_rgb(p_new, 64U * 64U, 30, 40, 250);

    rot_frame f_old = {64, 64, 64 * 4U, p_old, false};
    rot_frame f_new = {64, 64, 64 * 4U, p_new, false};
    rot_view_quality v_hi = {q_hi, q_hi, NULL};
    rot_view_quality v_low = {q_low, q_low, NULL};
    assert(rot_canvas_paint(c, &f_old, 0, 0, &v_hi) == ROT_OK);

    /* Distrust [20..80) x [20..80), overlapping both seen and unseen regions. */
    assert(rot_canvas_distrust(c, (rot_box){20, 20, 80, 80}) == ROT_OK);
    uint8_t luma80[80 * 80];
    uint8_t qual80[80 * 80];
    assert(rot_canvas_read_luma(c, (rot_box){0, 0, 80, 80}, luma80, qual80, 64) == ROT_ERR_INVALID_ARG);
    assert(rot_canvas_read_luma(c, (rot_box){0, 0, 80, 80}, luma80, qual80, 80) == ROT_OK);
    for (uint32_t y = 0; y < 80; ++y) {
        for (uint32_t x = 0; x < 80; ++x) {
            if (x >= 64 || y >= 64) {
                assert(qual80[y * 80 + x] == 0);
            } else if (x >= 20 && y >= 20) {
                assert(qual80[y * 80 + x] == 1);
            } else {
                assert(qual80[y * 80 + x] == 200);
            }
        }
    }

    assert(rot_canvas_paint(c, &f_new, 0, 0, &v_low) == ROT_OK);
    uint8_t rgba[64 * 64 * 4];
    assert(rot_canvas_read(c, (rot_box){0, 0, 64, 64}, rgba, 64 * 4) == ROT_OK);
    for (uint32_t y = 0; y < 64; ++y) {
        for (uint32_t x = 0; x < 64; ++x) {
            const uint8_t *p = rgba + (y * 64 + x) * 4;
            if (x >= 20 && y >= 20) {
                assert(p[0] == 30 && p[1] == 40 && p[2] == 250);
            } else {
                assert(p[0] == 250 && p[1] == 10 && p[2] == 10);
            }
        }
    }
    rot_canvas_close(c);
}

static double smooth_channel(double x, double y, int ch) {
    double v = 128.0 + 48.0 * sin(x * 0.09 + (double)ch * 1.1) * cos(y * 0.08 - (double)ch * 0.7) +
               32.0 * cos((x + y) * 0.05 + (double)ch * 0.4);
    if (v < 0.0) {
        return 0.0;
    }
    if (v > 255.0) {
        return 255.0;
    }
    return v;
}

static void fill_smooth_view(uint8_t *pix, uint32_t w, uint32_t h, double ox, double oy, bool bgr) {
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t *p = pix + ((size_t)y * w + x) * 4U;
            uint8_t r = (uint8_t)llround(smooth_channel(ox + (double)x, oy + (double)y, 0));
            uint8_t g = (uint8_t)llround(smooth_channel(ox + (double)x, oy + (double)y, 1));
            uint8_t b = (uint8_t)llround(smooth_channel(ox + (double)x, oy + (double)y, 2));
            p[0] = bgr ? b : r;
            p[1] = g;
            p[2] = bgr ? r : b;
            p[3] = 0;
        }
    }
}

static void test_blend_accuracy_and_200_rounds(const char *spill_dir) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = spill_dir};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    const uint32_t w = 80;
    const uint32_t h = 80;
    uint8_t *pix = malloc((size_t)w * h * 4U);
    uint8_t q[80];
    assert(pix != NULL);
    memset(q, 255, sizeof q);

    rot_view_quality vq = {q, q, NULL};
    rot_frame fr = {w, h, (size_t)w * 4U, pix, true};

    double ox = 10.35;
    double oy = -5.65;
    fill_smooth_view(pix, w, h, ox, oy, true);
    assert(rot_canvas_blend(c, &fr, ox, oy, &vq) == ROT_OK);

    rot_box bounds = {0};
    assert(rot_canvas_bounds(c, &bounds));
    assert(bounds.x0 == 13 && bounds.x1 == 89);
    assert(bounds.y0 == -3 && bounds.y1 == 73);

    uint32_t bw = (uint32_t)(bounds.x1 - bounds.x0);
    uint32_t bh = (uint32_t)(bounds.y1 - bounds.y0);
    uint8_t *round1 = malloc((size_t)bw * bh * 4U);
    uint8_t *round200 = malloc((size_t)bw * bh * 4U);
    assert(round1 != NULL && round200 != NULL);
    assert(rot_canvas_read(c, bounds, round1, (size_t)bw * 4U) == ROT_OK);

    double err_sum = 0.0;
    int max_err = 0;
    for (uint32_t y = 0; y < bh; ++y) {
        int32_t cy = bounds.y0 + (int32_t)y;
        for (uint32_t x = 0; x < bw; ++x) {
            int32_t cx = bounds.x0 + (int32_t)x;
            const uint8_t *p = round1 + ((size_t)y * bw + x) * 4U;
            assert(p[3] == 255);
            for (int ch = 0; ch < 3; ++ch) {
                double e = fabs((double)p[ch] - smooth_channel((double)cx, (double)cy, ch));
                err_sum += e;
                if ((int)llround(e) > max_err) {
                    max_err = (int)llround(e);
                }
            }
        }
    }
    assert(max_err <= 1);
    assert(err_sum / (double)(bw * bh * 3U) < 0.35);

    /* 200 rounds of blending the exact same picture must have zero drift and zero darkening. */
    for (int round = 1; round < 200; ++round) {
        assert(rot_canvas_blend(c, &fr, ox, oy, &vq) == ROT_OK);
    }
    assert(rot_canvas_read(c, bounds, round200, (size_t)bw * 4U) == ROT_OK);
    assert(memcmp(round1, round200, (size_t)bw * bh * 4U) == 0);

    uint8_t *luma = malloc((size_t)bw * bh);
    uint8_t *qual = malloc((size_t)bw * bh);
    assert(luma != NULL && qual != NULL);
    assert(rot_canvas_read_luma(c, bounds, luma, qual, bw) == ROT_OK);
    for (size_t i = 0; i < (size_t)bw * bh; ++i) {
        assert(qual[i] == 255);
    }

    free(luma);
    free(qual);
    free(round1);
    free(round200);
    free(pix);
    rot_canvas_close(c);
}

static void test_blend_subpixel_unbiased(const char *spill_dir) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = spill_dir};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    const uint32_t w = 80;
    const uint32_t h = 80;
    uint8_t *pix = malloc((size_t)w * h * 4U);
    uint8_t q[80];
    assert(pix != NULL);
    memset(q, 255, sizeof q);

    rot_view_quality vq = {q, q, NULL};
    rot_frame fr = {w, h, (size_t)w * 4U, pix, false};

    /* Views narrower than 5 pixels have only outer-2 border pixels and write nothing. */
    rot_frame tiny = {4, 4, 16, pix, false};
    assert(rot_canvas_blend(c, &tiny, 0.25, 0.25, &vq) == ROT_OK);
    assert(!rot_canvas_bounds(c, NULL));

    for (int round = 0; round < 200; ++round) {
        double sx = 10.0 + (double)((round * 37) % 100) / 100.0;
        double sy = -5.0 + (double)((round * 53) % 100) / 100.0;
        fill_smooth_view(pix, w, h, sx, sy, false);
        assert(rot_canvas_blend(c, &fr, sx, sy, &vq) == ROT_OK);
    }

    rot_box inner = {16, 0, 84, 70};
    uint32_t iw = (uint32_t)(inner.x1 - inner.x0);
    uint32_t ih = (uint32_t)(inner.y1 - inner.y0);
    uint8_t *multi = malloc((size_t)iw * ih * 4U);
    assert(multi != NULL);
    assert(rot_canvas_read(c, inner, multi, (size_t)iw * 4U) == ROT_OK);

    double sum_got = 0.0;
    double sum_true = 0.0;
    for (uint32_t y = 0; y < ih; ++y) {
        for (uint32_t x = 0; x < iw; ++x) {
            const uint8_t *p = multi + ((size_t)y * iw + x) * 4U;
            for (int ch = 0; ch < 3; ++ch) {
                sum_got += (double)p[ch];
                sum_true += smooth_channel((double)(inner.x0 + (int32_t)x), (double)(inner.y0 + (int32_t)y), ch);
            }
        }
    }
    assert(fabs((sum_got - sum_true) / (double)(iw * ih * 3U)) < 0.15);

    free(multi);
    free(pix);
    rot_canvas_close(c);
}

static void verify_merged_pixels(const uint8_t *out, rot_box db, int32_t dx, int32_t dy, const uint8_t *q_dst,
                                 const uint8_t *q_src) {
    uint32_t rw = (uint32_t)(db.x1 - db.x0);
    uint32_t rh = (uint32_t)(db.y1 - db.y0);
    for (uint32_t ry = 0; ry < rh; ++ry) {
        int32_t gy = db.y0 + (int32_t)ry;
        for (uint32_t rx = 0; rx < rw; ++rx) {
            int32_t gx = db.x0 + (int32_t)rx;
            const uint8_t *p = out + ((size_t)ry * rw + rx) * 4U;
            bool in_d = gx >= -100 && gx < 500 && gy >= -100 && gy < 500;
            bool in_s = gx >= dx && gx < dx + 600 && gy >= dy && gy < dy + 600;
            if (!in_d && !in_s) {
                assert(p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 0);
                continue;
            }
            uint32_t dlx = in_d ? (uint32_t)(gx + 100) : 0;
            uint32_t dly = in_d ? (uint32_t)(gy + 100) : 0;
            uint32_t slx = in_s ? (uint32_t)(gx - dx) : 0;
            uint32_t sly = in_s ? (uint32_t)(gy - dy) : 0;
            uint8_t dq = in_d ? (q_dst[dlx] < q_dst[dly] ? q_dst[dlx] : q_dst[dly]) : 0;
            uint8_t sq = in_s ? (q_src[slx] < q_src[sly] ? q_src[slx] : q_src[sly]) : 0;
            assert(p[3] == 255);
            if (sq > dq) {
                assert(p[0] == 40);
                assert(p[1] == (uint8_t)((slx + 70U) & 255U));
                assert(p[2] == (uint8_t)((sly + 90U) & 255U));
            } else {
                assert(p[0] == 200);
                assert(p[1] == (uint8_t)(dlx & 255U));
                assert(p[2] == (uint8_t)(dly & 255U));
            }
        }
    }
}

static void test_merge_spilled_non_aligned(const char *spill_dir) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = spill_dir};
    rot_canvas *dst = NULL;
    rot_canvas *src = NULL;
    assert(rot_canvas_open(&cfg, &dst) == ROT_OK);
    assert(rot_canvas_open(&cfg, &src) == ROT_OK);

    const uint32_t w = 600;
    const uint32_t h = 600;
    uint8_t *p_dst = malloc((size_t)w * h * 4U);
    uint8_t *p_src = malloc((size_t)w * h * 4U);
    uint8_t q_dst[600];
    uint8_t q_src[600];
    assert(p_dst != NULL && p_src != NULL);

    for (uint32_t y = 0; y < h; ++y) {
        q_dst[y] = (uint8_t)(y < 300 ? 200 : 50);
        q_src[y] = (uint8_t)(y < 300 ? 100 : 220);
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t *pd = p_dst + ((size_t)y * w + x) * 4U;
            pd[0] = 200;
            pd[1] = (uint8_t)(x & 255U);
            pd[2] = (uint8_t)(y & 255U);
            pd[3] = 0;
            uint8_t *ps = p_src + ((size_t)y * w + x) * 4U;
            ps[0] = 40;
            ps[1] = (uint8_t)((x + 70U) & 255U);
            ps[2] = (uint8_t)((y + 90U) & 255U);
            ps[3] = 0;
        }
    }

    rot_frame fd = {w, h, (size_t)w * 4U, p_dst, false};
    rot_frame fs = {w, h, (size_t)w * 4U, p_src, false};
    rot_view_quality vd = {q_dst, q_dst, NULL};
    rot_view_quality vs = {q_src, q_src, NULL};

    assert(rot_canvas_paint(dst, &fd, -100, -100, &vd) == ROT_OK);
    assert(rot_canvas_paint(src, &fs, 0, 0, &vs) == ROT_OK);
    assert(rot_canvas_statistics(dst).spilled_bytes > 0);
    assert(rot_canvas_statistics(src).spilled_bytes > 0);

    int32_t dx = -137;
    int32_t dy = 193;
    assert(rot_canvas_merge(dst, src, dx, dy) == ROT_OK);

    rot_box db = {0};
    rot_box sb = {0};
    assert(rot_canvas_bounds(dst, &db) && rot_canvas_bounds(src, &sb));
    assert(db.x0 == -137 && db.y0 == -100 && db.x1 == 500 && db.y1 == 793);
    assert(sb.x0 == 0 && sb.y0 == 0 && sb.x1 == 600 && sb.y1 == 600);

    uint32_t rw = (uint32_t)(db.x1 - db.x0);
    uint32_t rh = (uint32_t)(db.y1 - db.y0);
    uint8_t *out = malloc((size_t)rw * rh * 4U);
    assert(out != NULL);
    assert(rot_canvas_read(dst, db, out, (size_t)rw * 4U) == ROT_OK);
    verify_merged_pixels(out, db, dx, dy, q_dst, q_src);

    free(out);
    free(p_dst);
    free(p_src);
    rot_canvas_close(src);
    rot_canvas_close(dst);
}

static void test_unwritable_spill_dir(const char *root_dir) {
    char bad_file[512];
    char bad_dir[512];
    char ro_dir[512];
    assert(snprintf(bad_file, sizeof bad_file, "%s/not-a-dir", root_dir) > 0);
    assert(snprintf(bad_dir, sizeof bad_dir, "%s/not-a-dir/spill", root_dir) > 0);
    assert(snprintf(ro_dir, sizeof ro_dir, "%s/readonly", root_dir) > 0);

    FILE *fp = fopen(bad_file, "wb");
    assert(fp != NULL);
    fclose(fp);
    assert(mkdir(ro_dir, 0500) == 0);

    const char *bad_paths[2] = {bad_dir, ro_dir};
    uint8_t *tile_pix = malloc(TILE_BYTES);
    uint8_t *read_buf = malloc(TILE_BYTES);
    uint8_t q[ROT_CANVAS_TILE];
    assert(tile_pix != NULL && read_buf != NULL);
    memset(q, 100, sizeof q);
    rot_view_quality vq = {q, q, NULL};
    rot_frame fr = {ROT_CANVAS_TILE, ROT_CANVAS_TILE, ROT_CANVAS_TILE * 4U, tile_pix, false};

    for (size_t p = 0; p < 2; ++p) {
        if (p == 1 && geteuid() == 0) {
            continue;
        }
        rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = bad_paths[p]};
        rot_canvas *c = NULL;
        assert(rot_canvas_open(&cfg, &c) == ROT_OK);

        for (int32_t t = 0; t < 4; ++t) {
            memset(tile_pix, (int)(40 + t * 20), TILE_BYTES);
            assert(rot_canvas_paint(c, &fr, t * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
        }
        memset(tile_pix, 200, TILE_BYTES);
        assert(rot_canvas_paint(c, &fr, 4 * ROT_CANVAS_TILE, 0, &vq) == ROT_ERR_IO);

        rot_canvas_stats st = rot_canvas_statistics(c);
        assert(st.tiles == 4 && st.memory_bytes > 4U * TILE_BYTES && st.spilled_bytes == 0);
        for (int32_t t = 0; t < 4; ++t) {
            rot_box bx = {t * ROT_CANVAS_TILE, 0, (t + 1) * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
            assert(rot_canvas_read(c, bx, read_buf, ROT_CANVAS_TILE * 4U) == ROT_OK);
            uint8_t ex = (uint8_t)(40 + t * 20);
            assert(read_buf[0] == ex && read_buf[1] == ex && read_buf[2] == ex && read_buf[3] == 255);
        }
        rot_canvas_close(c);
    }

    free(read_buf);
    free(tile_pix);
    assert(chmod(ro_dir, 0700) == 0);
    assert(rmdir(ro_dir) == 0);
    assert(unlink(bad_file) == 0);
}

static void test_spill_slot_reuse(const char *root_dir) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = root_dir};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    uint8_t *tile_pix = malloc(TILE_BYTES);
    uint8_t *read_buf = malloc(TILE_BYTES);
    uint8_t q[ROT_CANVAS_TILE];
    assert(tile_pix != NULL && read_buf != NULL);
    memset(q, 100, sizeof q);
    rot_view_quality vq = {q, q, NULL};
    rot_frame fr = {ROT_CANVAS_TILE, ROT_CANVAS_TILE, ROT_CANVAS_TILE * 4U, tile_pix, false};

    for (int32_t t = 0; t < 12; ++t) {
        fill_pattern_frame(tile_pix, ROT_CANVAS_TILE, ROT_CANVAS_TILE, t * 17, 0, false);
        assert(rot_canvas_paint(c, &fr, t * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
    }
    /* Read-bypass must read all 12 tiles without spilling the 4 dirty resident tiles. */
    uint64_t spill_after_paint = rot_canvas_statistics(c).spilled_bytes;
    assert(spill_after_paint > 0);
    for (int32_t t = 0; t < 12; ++t) {
        rot_box bx = {t * ROT_CANVAS_TILE, 0, (t + 1) * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
        assert(rot_canvas_read(c, bx, read_buf, ROT_CANVAS_TILE * 4U) == ROT_OK);
    }
    assert(rot_canvas_statistics(c).spilled_bytes == spill_after_paint);

    /* Flush all 12 tiles to spill so every tile has a slot before testing in-place reuse. */
    assert(rot_canvas_set_memory_budget(c, 0) == ROT_OK);
    assert(rot_canvas_set_memory_budget(c, 4U * TILE_BYTES) == ROT_OK);
    uint64_t steady_spill = rot_canvas_statistics(c).spilled_bytes;
    assert(steady_spill > spill_after_paint);

    /* Smaller rewrites reuse existing slots without extending the spill file. */
    for (int round = 0; round < 5; ++round) {
        memset(q, (int)(220 + round), sizeof q);
        for (int32_t t = 0; t < 12; ++t) {
            memset(tile_pix, (int)(10 + t + round), TILE_BYTES);
            assert(rot_canvas_paint(c, &fr, t * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
        }
    }
    assert(rot_canvas_statistics(c).spilled_bytes == steady_spill);

    /* Larger high-entropy rewrites exercise free-list + append with exact read-back. */
    memset(q, 250, sizeof q);
    for (int32_t t = 0; t < 12; ++t) {
        fill_xorshift_bytes(tile_pix, TILE_BYTES, (uint32_t)(t + 1) * 2654435761U);
        assert(rot_canvas_paint(c, &fr, t * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
    }
    for (int32_t t = 0; t < 12; ++t) {
        rot_box bx = {t * ROT_CANVAS_TILE, 0, (t + 1) * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
        assert(rot_canvas_read(c, bx, read_buf, ROT_CANVAS_TILE * 4U) == ROT_OK);
        fill_xorshift_bytes(tile_pix, TILE_BYTES, (uint32_t)(t + 1) * 2654435761U);
        for (size_t i = 0; i < TILE_BYTES; ++i) {
            assert(read_buf[i] == ((i & 3U) == 3U ? 255U : tile_pix[i]));
        }
    }

    free(read_buf);
    free(tile_pix);
    rot_canvas_close(c);
}

static void test_invalid_args(const char *spill_dir) {
    assert(rot_canvas_open(NULL, NULL) == ROT_ERR_INVALID_ARG);
    rot_canvas_config empty_dir = {.spill_dir = ""};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&empty_dir, &c) == ROT_ERR_INVALID_ARG);
    assert(c == NULL);

    rot_canvas_config cfg = {.spill_dir = spill_dir};
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);
    assert(rot_canvas_merge(c, c, 0, 0) == ROT_ERR_INVALID_ARG);
    assert(rot_canvas_distrust(c, (rot_box){10, 0, 5, 10}) == ROT_ERR_INVALID_ARG);
    assert(rot_canvas_read(c, (rot_box){0, 10, 10, 5}, NULL, 0) == ROT_ERR_INVALID_ARG);
    assert(rot_canvas_read(c, (rot_box){0, 0, 0, 10}, NULL, 0) == ROT_OK);
    assert(rot_canvas_read_luma(c, (rot_box){0, 0, 10, 0}, NULL, NULL, 0) == ROT_OK);

    uint8_t dummy[16] = {0};
    uint8_t q[4] = {10, 10, 10, 10};
    rot_frame fr = {4, 1, 16, dummy, false};
    rot_view_quality vq = {q, q, NULL};
    assert(rot_canvas_paint(c, &fr, INT32_MAX - 1, 0, &vq) == ROT_ERR_OVERFLOW);
    assert(rot_canvas_blend(c, &fr, NAN, 0.0, &vq) == ROT_ERR_INVALID_ARG);

    rot_canvas_close(c);
    rot_canvas_close(NULL);
}

static void test_set_memory_budget(const char *spill_dir) {
    assert(rot_canvas_set_memory_budget(NULL, 0) == ROT_ERR_INVALID_ARG);

    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = spill_dir};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    uint8_t *tile_pix = malloc(TILE_BYTES);
    uint8_t *read_buf = malloc(TILE_BYTES);
    uint8_t *luma = malloc(ROT_CANVAS_TILE * ROT_CANVAS_TILE);
    uint8_t *qual = malloc(ROT_CANVAS_TILE * ROT_CANVAS_TILE);
    uint8_t q[ROT_CANVAS_TILE];
    assert(tile_pix != NULL && read_buf != NULL && luma != NULL && qual != NULL);
    memset(q, 180, sizeof q);
    rot_view_quality vq = {q, q, NULL};
    rot_frame fr = {ROT_CANVAS_TILE, ROT_CANVAS_TILE, ROT_CANVAS_TILE * 4U, tile_pix, false};

    for (int32_t tx = 0; tx < 10; ++tx) {
        fill_pattern_frame(tile_pix, ROT_CANVAS_TILE, ROT_CANVAS_TILE, tx * 256, 0, false);
        assert(rot_canvas_paint(c, &fr, tx * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
    }
    rot_canvas_stats warm_st = rot_canvas_statistics(c);
    assert(warm_st.tiles == 10 && warm_st.memory_bytes > 4U * TILE_BYTES);

    /* Shrinking to 0 spills all resident tiles and releases pixel, scratch, and compress buffers. */
    assert(rot_canvas_set_memory_budget(c, 0) == ROT_OK);
    rot_canvas_stats cold_st = rot_canvas_statistics(c);
    assert(cold_st.tiles == 10 && cold_st.memory_bytes > 0 && cold_st.memory_bytes < TILE_BYTES);

    for (int32_t tx = 0; tx < 10; ++tx) {
        rot_box bx = {tx * ROT_CANVAS_TILE, 0, (tx + 1) * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
        assert(rot_canvas_read(c, bx, read_buf, ROT_CANVAS_TILE * 4U) == ROT_OK);
        assert(rot_canvas_read_luma(c, bx, luma, qual, ROT_CANVAS_TILE) == ROT_OK);
        fill_pattern_frame(tile_pix, ROT_CANVAS_TILE, ROT_CANVAS_TILE, tx * 256, 0, false);
        for (size_t i = 0; i < (size_t)ROT_CANVAS_TILE * ROT_CANVAS_TILE; ++i) {
            assert(read_buf[i * 4 + 0] == tile_pix[i * 4 + 0]);
            assert(read_buf[i * 4 + 1] == tile_pix[i * 4 + 1]);
            assert(read_buf[i * 4 + 2] == tile_pix[i * 4 + 2]);
            assert(read_buf[i * 4 + 3] == 255);
            assert(luma[i] == luma_of(tile_pix[i * 4 + 0], tile_pix[i * 4 + 1], tile_pix[i * 4 + 2]));
            assert(qual[i] == 180);
        }
    }
    rot_canvas_stats read_st = rot_canvas_statistics(c);
    assert(read_st.memory_bytes > cold_st.memory_bytes + TILE_BYTES);
    assert(read_st.memory_bytes < 3U * TILE_BYTES);

    /* Merging from a 0-budget source canvas reads cleanly via read_scratch. */
    rot_canvas *dst = NULL;
    assert(rot_canvas_open(&cfg, &dst) == ROT_OK);
    assert(rot_canvas_merge(dst, c, 0, 0) == ROT_OK);
    assert(rot_canvas_statistics(dst).tiles == 10);
    rot_canvas_close(dst);

    /* Re-grow budget to 6 tiles, load 6 tiles, then shrink to 1 tile row (1 tile). */
    assert(rot_canvas_set_memory_budget(c, 6U * TILE_BYTES) == ROT_OK);
    for (int32_t tx = 0; tx < 6; ++tx) {
        rot_box bx = {tx * ROT_CANVAS_TILE, 0, (tx + 1) * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
        assert(rot_canvas_read(c, bx, read_buf, ROT_CANVAS_TILE * 4U) == ROT_OK);
    }
    assert(rot_canvas_statistics(c).memory_bytes > 6U * TILE_BYTES);

    assert(rot_canvas_set_memory_budget(c, TILE_BYTES) == ROT_OK);
    rot_canvas_stats one_st = rot_canvas_statistics(c);
    assert(one_st.memory_bytes > TILE_BYTES && one_st.memory_bytes < 4U * TILE_BYTES);
    for (int32_t tx = 0; tx < 10; ++tx) {
        rot_box bx = {tx * ROT_CANVAS_TILE, 0, (tx + 1) * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
        assert(rot_canvas_read(c, bx, read_buf, ROT_CANVAS_TILE * 4U) == ROT_OK);
        fill_pattern_frame(tile_pix, ROT_CANVAS_TILE, ROT_CANVAS_TILE, tx * 256, 0, false);
        assert(read_buf[0] == tile_pix[0] && read_buf[1] == tile_pix[1] && read_buf[2] == tile_pix[2]);
    }

    free(qual);
    free(luma);
    free(read_buf);
    free(tile_pix);
    rot_canvas_close(c);
}

static void test_blend_empty_and_edge_weights(const char *spill_dir) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = spill_dir};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    uint8_t pix[64 * 64 * 4];
    uint8_t qzero[64] = {0};
    uint8_t qedge[64];
    uint8_t qhi[64];
    memset(qhi, 200, sizeof qhi);

    /* All-zero quality view must not allocate any tiles or expand bounds. */
    fill_solid_rgb(pix, 64U * 64U, 100, 120, 140);
    rot_frame fr = {64, 64, 64 * 4U, pix, false};
    rot_view_quality vzero = {qzero, qhi, NULL};
    assert(rot_canvas_blend(c, &fr, 0.25, 0.25, &vzero) == ROT_OK);
    assert(rot_canvas_statistics(c).tiles == 0);
    assert(!rot_canvas_bounds(c, NULL));
    rot_canvas_close(c);

    /* Outer-edge clean quality (sq = 3..16) must receive weight >= 2 so it is never treated as fixed. */
    uint8_t qedge_vals[3] = {3, 8, 16};
    for (size_t k = 0; k < 3; ++k) {
        rot_canvas *ec = NULL;
        assert(rot_canvas_open(&cfg, &ec) == ROT_OK);
        memset(qedge, qedge_vals[k], sizeof qedge);
        rot_view_quality vedge = {qedge, qedge, NULL};
        fill_solid_rgb(pix, 64U * 64U, 40, 180, 90);
        assert(rot_canvas_blend(ec, &fr, 0.25, 0.25, &vedge) == ROT_OK);
        rot_box eb = {0};
        assert(rot_canvas_bounds(ec, &eb));
        uint32_t ew = (uint32_t)(eb.x1 - eb.x0);
        uint32_t eh = (uint32_t)(eb.y1 - eb.y0);
        uint8_t luma[64 * 64];
        uint8_t qual[64 * 64];
        assert(rot_canvas_read_luma(ec, eb, luma, qual, ew) == ROT_OK);
        for (size_t i = 0; i < (size_t)ew * eh; ++i) {
            assert(qual[i] == 2U);
        }
        rot_canvas_close(ec);
    }
}

static void test_blend_fixed_and_distrust(const char *spill_dir) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = spill_dir};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    uint8_t pix[64 * 64 * 4];
    uint8_t qedge[64];
    uint8_t qhi[64];
    uint8_t fixed_map[8 * 8] = {0};
    memset(qedge, 8, sizeof qedge);
    memset(qhi, 200, sizeof qhi);
    fixed_map[2 * 8 + 2] = 1; /* cell x=[16..24), y=[16..24) */
    rot_frame fr = {64, 64, 64 * 4U, pix, false};

    /* Fixed overlay (sq = 1) must not bleed into clean pixels (w >= 2). */
    fill_solid_rgb(pix, 64U * 64U, 10, 220, 20);
    rot_view_quality vclean = {qhi, qhi, NULL};
    assert(rot_canvas_blend(c, &fr, 0.0, 0.0, &vclean) == ROT_OK);

    fill_solid_rgb(pix, 64U * 64U, 250, 10, 10);
    rot_view_quality vfixed = {qhi, qhi, fixed_map};
    assert(rot_canvas_blend(c, &fr, 0.0, 0.0, &vfixed) == ROT_OK);

    uint8_t rgba[64 * 64 * 4];
    uint8_t luma[64 * 64];
    uint8_t qual[64 * 64];
    assert(rot_canvas_read(c, (rot_box){0, 0, 64, 64}, rgba, 64 * 4) == ROT_OK);
    assert(rot_canvas_read_luma(c, (rot_box){0, 0, 64, 64}, luma, qual, 64) == ROT_OK);
    for (uint32_t y = 2; y < 62; ++y) {
        for (uint32_t x = 2; x < 62; ++x) {
            const uint8_t *p = rgba + (y * 64 + x) * 4;
            bool in_fixed = x >= 16 && x < 24 && y >= 16 && y < 24;
            if (in_fixed) {
                assert(p[0] == 10 && p[1] == 220 && p[2] == 20 && p[3] == 255);
                assert(qual[y * 64 + x] == 13);
            } else {
                assert(p[0] == 130 && p[1] == 115 && p[2] == 15 && p[3] == 255);
                assert(qual[y * 64 + x] == 26);
            }
        }
    }

    /* Fixed cell on unseen pixels writes w = 1, and a clean edge sighting replaces it cleanly. */
    rot_canvas *fc = NULL;
    assert(rot_canvas_open(&cfg, &fc) == ROT_OK);
    fill_solid_rgb(pix, 64U * 64U, 250, 10, 10);
    assert(rot_canvas_blend(fc, &fr, 0.0, 0.0, &vfixed) == ROT_OK);
    assert(rot_canvas_read_luma(fc, (rot_box){16, 16, 24, 24}, luma, qual, 8) == ROT_OK);
    for (size_t i = 0; i < 64; ++i) {
        assert(qual[i] == 1);
    }

    rot_view_quality vedge = {qedge, qedge, NULL};
    fill_solid_rgb(pix, 64U * 64U, 20, 40, 240);
    assert(rot_canvas_blend(fc, &fr, 0.0, 0.0, &vedge) == ROT_OK);
    assert(rot_canvas_read(fc, (rot_box){16, 16, 24, 24}, rgba, 8 * 4) == ROT_OK);
    assert(rot_canvas_read_luma(fc, (rot_box){16, 16, 24, 24}, luma, qual, 8) == ROT_OK);
    for (size_t i = 0; i < 64; ++i) {
        assert(rgba[i * 4 + 0] == 20 && rgba[i * 4 + 1] == 40 && rgba[i * 4 + 2] == 240);
        assert(qual[i] == 2);
    }

    /* Distrusted pixels (w = 1) are replaced completely by a later blend without ghosting. */
    assert(rot_canvas_distrust(fc, (rot_box){16, 16, 24, 24}) == ROT_OK);
    fill_solid_rgb(pix, 64U * 64U, 70, 200, 130);
    assert(rot_canvas_blend(fc, &fr, 0.0, 0.0, &vclean) == ROT_OK);
    assert(rot_canvas_read(fc, (rot_box){16, 16, 24, 24}, rgba, 8 * 4) == ROT_OK);
    for (size_t i = 0; i < 64; ++i) {
        assert(rgba[i * 4 + 0] == 70 && rgba[i * 4 + 1] == 200 && rgba[i * 4 + 2] == 130);
    }

    rot_canvas_close(fc);
    rot_canvas_close(c);
}

static void test_huge_sparse_distrust(const char *spill_dir) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = spill_dir};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    /* Huge box on an empty canvas returns immediately. */
    double t0 = now_seconds();
    assert(rot_canvas_distrust(c, (rot_box){-1000000000, -1000000000, 1000000000, 1000000000}) == ROT_OK);

    uint8_t pix[16 * 16 * 4];
    uint8_t q[16];
    memset(q, 200, sizeof q);
    fill_solid_rgb(pix, 16U * 16U, 90, 150, 210);
    rot_frame fr = {16, 16, 16 * 4U, pix, false};
    rot_view_quality vq = {q, q, NULL};
    assert(rot_canvas_paint(c, &fr, -500000000, -500000000, &vq) == ROT_OK);
    assert(rot_canvas_paint(c, &fr, 500000000, 500000000, &vq) == ROT_OK);

    /* Disjoint huge box and spanning huge box over sparse bounds both return instantaneously. */
    assert(rot_canvas_distrust(c, (rot_box){600000000, 600000000, 1000000000, 1000000000}) == ROT_OK);
    assert(rot_canvas_distrust(c, (rot_box){-1000000000, -1000000000, 1000000000, 1000000000}) == ROT_OK);
    assert(now_seconds() - t0 < 0.5);

    uint8_t luma[16 * 16];
    uint8_t qual[16 * 16];
    assert(rot_canvas_read_luma(c, (rot_box){-500000000, -500000000, -500000000 + 16, -500000000 + 16}, luma, qual,
                                16) == ROT_OK);
    for (size_t i = 0; i < 256; ++i) {
        assert(qual[i] == 1);
    }
    assert(rot_canvas_read_luma(c, (rot_box){500000000, 500000000, 500000000 + 16, 500000000 + 16}, luma, qual, 16) ==
           ROT_OK);
    for (size_t i = 0; i < 256; ++i) {
        assert(qual[i] == 1);
    }
    rot_canvas_close(c);
}

static void test_read_scratch_invalidation(const char *spill_dir) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = spill_dir};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    uint8_t *tile_pix = malloc(TILE_BYTES);
    uint8_t *read_buf = malloc(TILE_BYTES);
    uint8_t *luma = malloc(ROT_CANVAS_TILE * ROT_CANVAS_TILE);
    uint8_t *qual = malloc(ROT_CANVAS_TILE * ROT_CANVAS_TILE);
    uint8_t q[ROT_CANVAS_TILE];
    assert(tile_pix != NULL && read_buf != NULL && luma != NULL && qual != NULL);
    memset(q, 100, sizeof q);
    rot_view_quality vq = {q, q, NULL};
    rot_frame fr = {ROT_CANVAS_TILE, ROT_CANVAS_TILE, ROT_CANVAS_TILE * 4U, tile_pix, false};
    rot_box b0 = {0, 0, ROT_CANVAS_TILE, ROT_CANVAS_TILE};

    /* Paint 6 tiles so tile 0 spills while tiles 2..5 stay dirty resident. */
    for (int32_t tx = 0; tx < 6; ++tx) {
        fill_solid_rgb(tile_pix, (size_t)ROT_CANVAS_TILE * ROT_CANVAS_TILE, (uint8_t)(20 + tx * 10), 40, 60);
        assert(rot_canvas_paint(c, &fr, tx * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
    }

    /* Populate read_scratch with tile 0, then modify via paint and force tile 0 back to spill. */
    assert(rot_canvas_read(c, b0, read_buf, ROT_CANVAS_TILE * 4U) == ROT_OK);
    assert(read_buf[0] == 20 && read_buf[1] == 40 && read_buf[2] == 60);

    memset(q, 150, sizeof q);
    fill_solid_rgb(tile_pix, (size_t)ROT_CANVAS_TILE * ROT_CANVAS_TILE, 200, 10, 10);
    assert(rot_canvas_paint(c, &fr, 0, 0, &vq) == ROT_OK);
    for (int32_t tx = 10; tx < 14; ++tx) {
        assert(rot_canvas_paint(c, &fr, tx * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
    }
    assert(rot_canvas_read(c, b0, read_buf, ROT_CANVAS_TILE * 4U) == ROT_OK);
    assert(read_buf[0] == 200 && read_buf[1] == 10 && read_buf[2] == 10);

    /* Populate read_scratch with tile 0, then modify via blend and spill again. */
    fill_solid_rgb(tile_pix, (size_t)ROT_CANVAS_TILE * ROT_CANVAS_TILE, 10, 210, 10);
    assert(rot_canvas_blend(c, &fr, 0.0, 0.0, &vq) == ROT_OK);
    for (int32_t tx = 14; tx < 18; ++tx) {
        assert(rot_canvas_paint(c, &fr, tx * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
    }
    assert(rot_canvas_read(c, b0, read_buf, ROT_CANVAS_TILE * 4U) == ROT_OK);
    assert(read_buf[(10 * ROT_CANVAS_TILE + 10) * 4 + 1] > 10);

    /* Populate read_scratch with tile 0, then distrust and spill again. */
    assert(rot_canvas_distrust(c, b0) == ROT_OK);
    for (int32_t tx = 18; tx < 22; ++tx) {
        assert(rot_canvas_paint(c, &fr, tx * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
    }
    assert(rot_canvas_read_luma(c, b0, luma, qual, ROT_CANVAS_TILE) == ROT_OK);
    assert(qual[10 * ROT_CANVAS_TILE + 10] == 1);

    /* Populate read_scratch with tile 0, then merge a higher-quality canvas and spill again. */
    rot_canvas *src = NULL;
    assert(rot_canvas_open(&cfg, &src) == ROT_OK);
    memset(q, 240, sizeof q);
    fill_solid_rgb(tile_pix, (size_t)ROT_CANVAS_TILE * ROT_CANVAS_TILE, 30, 50, 230);
    assert(rot_canvas_paint(src, &fr, 0, 0, &vq) == ROT_OK);
    assert(rot_canvas_merge(c, src, 0, 0) == ROT_OK);
    for (int32_t tx = 22; tx < 26; ++tx) {
        assert(rot_canvas_paint(c, &fr, tx * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
    }
    assert(rot_canvas_read(c, b0, read_buf, ROT_CANVAS_TILE * 4U) == ROT_OK);
    assert(read_buf[0] == 30 && read_buf[1] == 50 && read_buf[2] == 230);

    rot_canvas_close(src);
    free(qual);
    free(luma);
    free(read_buf);
    free(tile_pix);
    rot_canvas_close(c);
}

static void test_memory_accounting_and_clean_lru(const char *spill_dir) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = spill_dir};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    assert(rot_canvas_statistics(c).memory_bytes == 0);

    uint8_t *tile_pix = malloc(TILE_BYTES);
    uint8_t *read_buf = malloc(TILE_BYTES);
    uint8_t q[ROT_CANVAS_TILE];
    assert(tile_pix != NULL && read_buf != NULL);
    memset(q, 100, sizeof q);
    rot_view_quality vq = {q, q, NULL};
    rot_frame fr = {ROT_CANVAS_TILE, ROT_CANVAS_TILE, ROT_CANVAS_TILE * 4U, tile_pix, false};

    for (int32_t tx = 0; tx < 6; ++tx) {
        fill_pattern_frame(tile_pix, ROT_CANVAS_TILE, ROT_CANVAS_TILE, tx * 256, 0, false);
        assert(rot_canvas_paint(c, &fr, tx * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
    }
    assert(rot_canvas_set_memory_budget(c, 0) == ROT_OK);
    rot_canvas_stats meta_only = rot_canvas_statistics(c);
    assert(meta_only.memory_bytes > 0 && meta_only.memory_bytes < TILE_BYTES);

    /* Arrange LRU with dirty tail (0) behind a clean resident tile (1), then paint a new tile. */
    assert(rot_canvas_set_memory_budget(c, 4U * TILE_BYTES) == ROT_OK);
    memset(q, 150, sizeof q);
    fill_xorshift_bytes(tile_pix, TILE_BYTES, 99U);
    assert(rot_canvas_paint(c, &fr, 0, 0, &vq) == ROT_OK); /* tile 0 dirty at LRU tail */
    rot_box b1 = {ROT_CANVAS_TILE, 0, 2 * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
    assert(rot_canvas_read(c, b1, read_buf, ROT_CANVAS_TILE * 4U) == ROT_OK); /* tile 1 clean */
    assert(rot_canvas_paint(c, &fr, 2 * ROT_CANVAS_TILE, 0, &vq) == ROT_OK); /* tile 2 dirty */
    assert(rot_canvas_paint(c, &fr, 3 * ROT_CANVAS_TILE, 0, &vq) == ROT_OK); /* tile 3 dirty */

    uint64_t spilled_before = rot_canvas_statistics(c).spilled_bytes;
    assert(rot_canvas_paint(c, &fr, 6 * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
    /* Clean tile 1 must be evicted before dirty LRU tail tile 0, so no new spill write occurs. */
    assert(rot_canvas_statistics(c).spilled_bytes == spilled_before);

    free(read_buf);
    free(tile_pix);
    rot_canvas_close(c);
}

static void test_relative_xdg_cache_home(const char *root_dir) {
    const char *old_xdg = getenv("XDG_CACHE_HOME");
    const char *old_home = getenv("HOME");
    char *saved_xdg = old_xdg != NULL ? strdup(old_xdg) : NULL;
    char *saved_home = old_home != NULL ? strdup(old_home) : NULL;

    assert(setenv("XDG_CACHE_HOME", "relative-xdg-cache-should-be-ignored", 1) == 0);
    assert(setenv("HOME", root_dir, 1) == 0);

    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = NULL};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    uint8_t *tile_pix = malloc(TILE_BYTES);
    uint8_t q[ROT_CANVAS_TILE];
    assert(tile_pix != NULL);
    memset(q, 100, sizeof q);
    rot_view_quality vq = {q, q, NULL};
    rot_frame fr = {ROT_CANVAS_TILE, ROT_CANVAS_TILE, ROT_CANVAS_TILE * 4U, tile_pix, false};
    fill_solid_rgb(tile_pix, (size_t)ROT_CANVAS_TILE * ROT_CANVAS_TILE, 50, 60, 70);
    for (int32_t tx = 0; tx < 6; ++tx) {
        assert(rot_canvas_paint(c, &fr, tx * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
    }
    assert(rot_canvas_statistics(c).spilled_bytes > 0);
    rot_canvas_close(c);
    free(tile_pix);

    struct stat st;
    assert(stat("relative-xdg-cache-should-be-ignored", &st) != 0);

    char cache_rot[600];
    char cache_dir[600];
    assert(snprintf(cache_rot, sizeof cache_rot, "%s/.cache/rotulus", root_dir) > 0);
    assert(snprintf(cache_dir, sizeof cache_dir, "%s/.cache", root_dir) > 0);
    assert(stat(cache_rot, &st) == 0 && S_ISDIR(st.st_mode));
    rmdir(cache_rot);
    rmdir(cache_dir);

    if (saved_xdg != NULL) {
        assert(setenv("XDG_CACHE_HOME", saved_xdg, 1) == 0);
        free(saved_xdg);
    } else {
        assert(unsetenv("XDG_CACHE_HOME") == 0);
    }
    if (saved_home != NULL) {
        assert(setenv("HOME", saved_home, 1) == 0);
        free(saved_home);
    }
}

static void bench_view_size(const char *spill_dir, uint32_t vw, uint32_t vh) {
    rot_canvas_config cfg = {
        .memory_bytes = 24U * 1024U * 1024U,
        .spill_dir = spill_dir,
    };
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    uint8_t *pix = malloc((size_t)vw * vh * 4U);
    uint8_t *qrow = malloc(vh);
    uint8_t *qcol = malloc(vw);
    assert(pix != NULL && qrow != NULL && qcol != NULL);
    make_ramp_quality(qrow, vh, 255);
    make_ramp_quality(qcol, vw, 255);
    fill_pattern_frame(pix, vw, vh, 0, 0, false);

    rot_frame fr = {vw, vh, (size_t)vw * 4U, pix, false};
    rot_view_quality vq = {qrow, qcol, NULL};

    assert(rot_canvas_paint(c, &fr, 0, 0, &vq) == ROT_OK);

    const int iters = 100;
    double t0 = now_seconds();
    for (int i = 0; i < iters; ++i) {
        assert(rot_canvas_paint(c, &fr, 0, 0, &vq) == ROT_OK);
    }
    double still_ms = (now_seconds() - t0) * 1000.0 / (double)iters;

    t0 = now_seconds();
    for (int i = 1; i <= iters; ++i) {
        assert(rot_canvas_paint(c, &fr, 0, i * 40, &vq) == ROT_OK);
    }
    double move_ms = (now_seconds() - t0) * 1000.0 / (double)iters;

    printf("bench paint %ux%u: moving 40 rows/frame = %.3f ms/paint, still = %.3f ms/paint\n", vw, vh, move_ms,
           still_ms);

    free(pix);
    free(qrow);
    free(qcol);
    rot_canvas_close(c);
}

static void fill_ui_tile(uint8_t *tile_pix, int32_t tx, int32_t ty) {
    for (uint32_t ly = 0; ly < ROT_CANVAS_TILE; ++ly) {
        uint8_t *row = tile_pix + (size_t)ly * ROT_CANVAS_TILE * 4U;
        bool text_band = (ly % 24U) >= 6U && (ly % 24U) < 18U;
        for (uint32_t lx = 0; lx < ROT_CANVAS_TILE; ++lx) {
            bool ink = text_band && ((lx + (uint32_t)tx * 7U + (ly / 24U) * 13U) % 11U) < 3U && lx >= 16 && lx < 240;
            row[lx * 4 + 0] = ink ? 30 : 248;
            row[lx * 4 + 1] = ink ? 32 : 249;
            row[lx * 4 + 2] = ink ? (uint8_t)(40 + ((tx + ty) & 15)) : 250;
            row[lx * 4 + 3] = 0;
        }
    }
}

static void bench_spill_read_kind(const char *spill_dir, const char *label, bool noisy) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = spill_dir};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);

    const int32_t cols = 10;
    const int32_t rows = 50; /* 500 tiles = 131.1 MB uncompressed */
    uint8_t *tile_pix = malloc(TILE_BYTES);
    uint8_t q[ROT_CANVAS_TILE];
    assert(tile_pix != NULL);
    memset(q, 200, sizeof q);
    rot_view_quality vq = {q, q, NULL};
    rot_frame fr = {ROT_CANVAS_TILE, ROT_CANVAS_TILE, ROT_CANVAS_TILE * 4U, tile_pix, false};

    for (int32_t ty = 0; ty < rows; ++ty) {
        for (int32_t tx = 0; tx < cols; ++tx) {
            if (noisy) {
                fill_xorshift_bytes(tile_pix, TILE_BYTES, (uint32_t)(ty * cols + tx + 1) * 2654435761U);
            } else {
                fill_ui_tile(tile_pix, tx, ty);
            }
            assert(rot_canvas_paint(c, &fr, tx * ROT_CANVAS_TILE, ty * ROT_CANVAS_TILE, &vq) == ROT_OK);
        }
    }

    uint32_t band_w = (uint32_t)(cols * ROT_CANVAS_TILE);
    uint8_t *band = malloc((size_t)band_w * ROT_CANVAS_TILE * 4U);
    assert(band != NULL);

    double t0 = now_seconds();
    for (int32_t ty = 0; ty < rows; ++ty) {
        rot_box bx = {0, ty * ROT_CANVAS_TILE, (int32_t)band_w, (ty + 1) * ROT_CANVAS_TILE};
        assert(rot_canvas_read(c, bx, band, (size_t)band_w * 4U) == ROT_OK);
    }
    double elapsed = now_seconds() - t0;
    double mb = (double)(rows * cols) * (double)TILE_BYTES / (1000.0 * 1000.0);
    double spill_mb = (double)rot_canvas_statistics(c).spilled_bytes / (1000.0 * 1000.0);
    printf("bench spill read [%s] (%d tiles, %.1f MB raw / %.1f MB spilled): %.1f MB/s (%.1f ms)\n", label, rows * cols,
           mb, spill_mb, mb / elapsed, elapsed * 1000.0);

    free(band);
    free(tile_pix);
    rot_canvas_close(c);
}

int main(int argc, char **argv) {
    bool run_bench = argc > 1 && strcmp(argv[1], "--bench") == 0;
    char root[512];
    make_test_root(root, sizeof root);

    if (run_bench) {
        bench_view_size(root, 900, 800);
        bench_view_size(root, 1800, 1600);
        bench_view_size(root, 2560, 1440);
        bench_spill_read_kind(root, "ui-compressible", false);
        bench_spill_read_kind(root, "incompressible", true);
        rmdir(root);
        return 0;
    }

    test_peak_rss_200mp(root);
    test_negative_and_borders(root);
    test_budget_4_tiles_2000_tiles(root);
    test_order_independence(root);
    test_fixed_cells(root);
    test_distrust_then_repaint(root);
    test_blend_accuracy_and_200_rounds(root);
    test_blend_subpixel_unbiased(root);
    test_merge_spilled_non_aligned(root);
    test_unwritable_spill_dir(root);
    test_spill_slot_reuse(root);
    test_invalid_args(root);
    test_set_memory_budget(root);
    test_blend_empty_and_edge_weights(root);
    test_blend_fixed_and_distrust(root);
    test_huge_sparse_distrust(root);
    test_read_scratch_invalidation(root);
    test_memory_accounting_and_clean_lru(root);
    test_relative_xdg_cache_home(root);

    rmdir(root);
    printf("test_canvas: all tests passed\n");
    return 0;
}
