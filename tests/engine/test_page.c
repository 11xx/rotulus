#define _POSIX_C_SOURCE 200809L

#include "engine/page.h"

#include <assert.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

typedef struct rng_state {
    uint64_t s;
} rng_state;

static uint32_t rng_next(rng_state *r) {
    r->s = r->s * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return (uint32_t)(r->s >> 32);
}

static uint32_t rng_range(rng_state *r, uint32_t lo, uint32_t hi) {
    return lo + (rng_next(r) % (hi - lo + 1U));
}

typedef struct synth_doc {
    uint32_t w;
    uint32_t h;
    uint8_t *rgba;
} synth_doc;

static synth_doc doc_alloc(uint32_t w, uint32_t h) {
    synth_doc d = {.w = w, .h = h, .rgba = calloc((size_t)w * (size_t)h, 4U)};
    assert(d.rgba != NULL);
    return d;
}

/* Writes to the spill file that still work; 0 for no end. */
static size_t pwrites_until_full;
ssize_t __real_pwrite(int fd, const void *buf, size_t count, off_t offset);
ssize_t __wrap_pwrite(int fd, const void *buf, size_t count, off_t offset);

ssize_t __wrap_pwrite(int fd, const void *buf, size_t count, off_t offset) {
    if (pwrites_until_full == 1U) {
        errno = ENOSPC;
        return -1;
    }
    pwrites_until_full -= pwrites_until_full > 0U;
    return __real_pwrite(fd, buf, count, offset);
}

static void doc_free(synth_doc *d) {
    free(d->rgba);
    *d = (synth_doc){0};
}

static void fill_rect(synth_doc *d, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint8_t r, uint8_t g,
                      uint8_t b) {
    if (x1 > d->w) {
        x1 = d->w;
    }
    if (y1 > d->h) {
        y1 = d->h;
    }
    for (uint32_t y = y0; y < y1; ++y) {
        uint8_t *row = d->rgba + (size_t)y * d->w * 4U;
        for (uint32_t x = x0; x < x1; ++x) {
            row[x * 4U + 0U] = r;
            row[x * 4U + 1U] = g;
            row[x * 4U + 2U] = b;
            row[x * 4U + 3U] = 255U;
        }
    }
}

/* Generates a textured document with pseudo-text lines, blocks, and blank side margins. */
static synth_doc make_rich_doc(uint32_t w, uint32_t h, uint64_t seed, uint32_t margin_x) {
    synth_doc d = doc_alloc(w, h);
    fill_rect(&d, 0, 0, w, h, 248, 247, 244);
    rng_state rng = {.s = seed};

    for (uint32_t y = 8; y + 12 < h; y += 16) {
        uint32_t x = margin_x;
        while (x + 12 + margin_x < w) {
            uint32_t gw = rng_range(&rng, 4, 14);
            uint32_t gh = rng_range(&rng, 6, 11);
            uint8_t cr = (uint8_t)rng_range(&rng, 20, 140);
            uint8_t cg = (uint8_t)rng_range(&rng, 20, 140);
            uint8_t cb = (uint8_t)rng_range(&rng, 20, 140);
            for (uint32_t gy = 0; gy < gh && y + gy < h; ++gy) {
                for (uint32_t gx = 0; gx < gw && x + gx + margin_x < w; ++gx) {
                    if ((rng_next(&rng) & 3U) != 0U) {
                        uint8_t *p = d.rgba + ((size_t)(y + gy) * w + (x + gx)) * 4U;
                        p[0] = (uint8_t)(cr + (rng_next(&rng) & 31U));
                        p[1] = (uint8_t)(cg + (rng_next(&rng) & 31U));
                        p[2] = (uint8_t)(cb + (rng_next(&rng) & 31U));
                        p[3] = 255U;
                    }
                }
            }
            x += gw + rng_range(&rng, 3, 9);
        }
    }
    return d;
}

static rot_frame doc_view(const synth_doc *d, uint32_t x, uint32_t y, uint32_t vw, uint32_t vh) {
    assert(x + vw <= d->w && y + vh <= d->h);
    return (rot_frame){
        .width = vw,
        .height = vh,
        .stride = (size_t)d->w * 4U,
        .pixels = d->rgba + ((size_t)y * d->w + x) * 4U,
        .bgr = false,
    };
}

static uint8_t *read_whole_source(const rot_row_source *src) {
    uint8_t *buf = calloc((size_t)src->width * (size_t)src->height, 4U);
    assert(buf != NULL);
    rot_status st = src->read(src->context, 0U, src->height, buf, (size_t)src->width * 4U);
    assert(st == ROT_OK);
    return buf;
}

static void assert_doc_equal(const uint8_t *got, uint32_t gw, uint32_t gh, const synth_doc *doc, uint32_t ox,
                             uint32_t oy) {
    for (uint32_t y = 0; y < gh; ++y) {
        const uint8_t *gr = got + (size_t)y * gw * 4U;
        const uint8_t *dr = doc->rgba + ((size_t)(oy + y) * doc->w + ox) * 4U;
        for (uint32_t x = 0; x < gw; ++x) {
            if (gr[x * 4U + 3U] == 0U) {
                continue;
            }
            assert(gr[x * 4U + 0U] == dr[x * 4U + 0U]);
            assert(gr[x * 4U + 1U] == dr[x * 4U + 1U]);
            assert(gr[x * 4U + 2U] == dr[x * 4U + 2U]);
        }
    }
}

/* Rule 1: identical frame -> ROT_PAGE_SAME. */
static void test_rule1_same(void) {
    synth_doc d = make_rich_doc(240, 480, 11, 16);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);

    rot_frame f0 = doc_view(&d, 0, 0, 240, 200);
    rot_page_step s = {0};
    assert(rot_page_add(page, &f0, &s) == ROT_OK);
    assert(s.event == ROT_PAGE_FOLLOWED && s.part == 0 && s.x == 0 && s.y == 0 && s.exact);

    assert(rot_page_add(page, &f0, &s) == ROT_OK);
    assert(s.event == ROT_PAGE_SAME && s.part == 0 && s.x == 0 && s.y == 0);

    rot_frame f1 = doc_view(&d, 0, 40, 240, 200);
    assert(rot_page_add(page, &f1, &s) == ROT_OK);
    assert(s.event == ROT_PAGE_FOLLOWED && s.y == 40 && s.exact);

    assert(rot_page_add(page, &f1, &s) == ROT_OK);
    assert(s.event == ROT_PAGE_SAME && s.y == 40);

    rot_page_stats st = rot_page_statistics(page);
    assert(st.frames == 4 && st.same == 2 && st.exact == 2 && st.approximate == 0 && st.lost == 0);

    rot_page_close(page);
    doc_free(&d);
}

/* Rule 2: two identical places must not be guessed; continuity may settle it, jump holds. */
static void test_rule2_ambiguity_and_continuity(void) {
    synth_doc d = make_rich_doc(240, 900, 22, 16);
    /* Copy [0..220) to [600..820) so two regions are pixel-identical. */
    memcpy(d.rgba + (size_t)600 * d.w * 4U, d.rgba, (size_t)220 * d.w * 4U);

    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    rot_page_step s = {0};

    /* Capture entire page steadily so both identical regions exist in the index. */
    for (uint32_t y = 0; y <= 680; y += 40) {
        rot_frame f = doc_view(&d, 0, y, 240, 200);
        assert(rot_page_add(page, &f, &s) == ROT_OK);
        assert(s.event == ROT_PAGE_FOLLOWED && s.y == (int32_t)y && s.exact);
    }

    /* Jump cleanly to unique middle, then jump to the duplicated region: must hold (LOST). */
    rot_frame mid = doc_view(&d, 0, 320, 240, 200);
    assert(rot_page_add(page, &mid, &s) == ROT_OK);
    assert(s.event == ROT_PAGE_FOLLOWED && s.y == 320);

    rot_frame dup = doc_view(&d, 0, 10, 240, 200);
    assert(rot_page_add(page, &dup, &s) == ROT_OK);
    assert(s.event == ROT_PAGE_LOST);

    /* Scroll continuously toward y=600: continuity settles y=600 over y=0. */
    rot_frame a1 = doc_view(&d, 0, 520, 240, 200);
    rot_frame a2 = doc_view(&d, 0, 560, 240, 200);
    rot_frame a3 = doc_view(&d, 0, 600, 240, 200);
    assert(rot_page_add(page, &a1, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.y == 520);
    assert(rot_page_add(page, &a2, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.y == 560);
    assert(rot_page_add(page, &a3, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.y == 600);

    rot_page_close(page);
    doc_free(&d);
}

/* Rule 3 & 5: fractional movement + noise -> approximate matching & blending; averaged flag set. */
static void test_rule3_approximate_video(void) {
    synth_doc d = make_rich_doc(240, 700, 33, 12);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);

    uint8_t *buf = malloc((size_t)240 * 200 * 4U);
    assert(buf != NULL);
    rng_state rng = {.s = 99};

    for (int i = 0; i < 16; ++i) {
        double fy = (double)i * 18.4;
        for (uint32_t y = 0; y < 200; ++y) {
            double sy = fy + (double)y;
            uint32_t y0 = (uint32_t)floor(sy);
            uint32_t y1 = y0 + 1U < d.h ? y0 + 1U : y0;
            double t = sy - (double)y0;
            for (uint32_t x = 0; x < 240; ++x) {
                const uint8_t *p0 = d.rgba + ((size_t)y0 * d.w + x) * 4U;
                const uint8_t *p1 = d.rgba + ((size_t)y1 * d.w + x) * 4U;
                uint8_t *dst = buf + ((size_t)y * 240 + x) * 4U;
                for (int c = 0; c < 3; ++c) {
                    int n = (int)(rng_next(&rng) % 7U) - 3;
                    int v = (int)llround((1.0 - t) * p0[c] + t * p1[c]) + n;
                    dst[c] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
                }
                dst[3] = 255U;
            }
        }
        rot_frame f = {.width = 240, .height = 200, .stride = 240 * 4U, .pixels = buf};
        rot_page_step s = {0};
        assert(rot_page_add(page, &f, &s) == ROT_OK);
        assert(s.event == ROT_PAGE_FOLLOWED);
        assert(abs(s.y - (int32_t)llround(fy)) <= 2);
        if (i > 0) {
            assert(!s.exact);
        }
    }

    rot_row_source src = {0};
    assert(rot_page_finish(page, true, 1.0, &src) == ROT_OK);
    size_t count = 0;
    const rot_page_part *parts = rot_page_parts(page, &count);
    assert(count == 1 && parts[0].averaged);

    rot_page_stats st = rot_page_statistics(page);
    assert(st.approximate >= 14U && st.lost == 0U);

    free(buf);
    rot_page_close(page);
    doc_free(&d);
}

/* Rule 4 & 8: LOST, recovery, blank views, BROKEN, JOINED, finish layout & bars. */
static void test_rule4_and_rule8_lost_broken_joined(void) {
    synth_doc d = make_rich_doc(240, 1200, 44, 12);
    synth_doc blank = doc_alloc(240, 200);
    fill_rect(&blank, 0, 0, 240, 200, 250, 250, 250);

    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    rot_page_step s = {0};

    /* Part 0: y = 0, 50, 100. */
    for (uint32_t y = 0; y <= 100; y += 50) {
        rot_frame f = doc_view(&d, 0, y, 240, 200);
        assert(rot_page_add(page, &f, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.part == 0);
    }

    /* Blank frame: proves nothing -> LOST; repeated blank while lost stays LOST without moving. */
    rot_frame bf = doc_view(&blank, 0, 0, 240, 200);
    assert(rot_page_add(page, &bf, &s) == ROT_OK && s.event == ROT_PAGE_LOST);
    assert(rot_page_add(page, &bf, &s) == ROT_OK && s.event == ROT_PAGE_LOST);

    /* Unrelated jump then coming back to Part 0 loses nothing. */
    rot_frame stray = doc_view(&d, 0, 900, 240, 200);
    assert(rot_page_add(page, &stray, &s) == ROT_OK && s.event == ROT_PAGE_LOST);
    rot_frame back = doc_view(&d, 0, 150, 240, 200);
    assert(rot_page_add(page, &back, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.part == 0 && s.y == 150);

    /* Jump far ahead to y = 500, then scroll to 540 -> BROKEN (Part 1). */
    rot_frame p1a = doc_view(&d, 0, 500, 240, 200);
    rot_frame p1b = doc_view(&d, 0, 540, 240, 200);
    assert(rot_page_add(page, &p1a, &s) == ROT_OK && s.event == ROT_PAGE_LOST);
    assert(rot_page_add(page, &p1b, &s) == ROT_OK && s.event == ROT_PAGE_BROKEN && s.part == 1);

    /* Scroll back to bridge Part 0 [0..350) and Part 1 [500..740): bridge at y = 320? No, 320..520 bridges both! */
    rot_frame bridge = doc_view(&d, 0, 320, 240, 200);
    /* Wait: 320..520 overlaps Part 0 by 30 px (320..350) and Part 1 by 20 px (500..520). Use 270 then 360 to ensure >=10% overlap. */
    rot_frame ext0 = doc_view(&d, 0, 230, 240, 200); /* Part 0 now [0..430) */
    assert(rot_page_add(page, &ext0, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.part == 0 && s.y == 230);
    rot_frame bridge2 = doc_view(&d, 0, 360, 240, 200); /* [360..560): 70 px on Part 0, 60 px on Part 1! */
    assert(rot_page_add(page, &bridge2, &s) == ROT_OK && s.event == ROT_PAGE_JOINED && s.part == 0 && s.y == 360);
    (void)bridge;

    /* Now create a genuine separate Part 2 at y = 900, 940 to test finish with bars. */
    rot_frame p2a = doc_view(&d, 0, 900, 240, 200);
    rot_frame p2b = doc_view(&d, 0, 940, 240, 200);
    assert(rot_page_add(page, &p2a, &s) == ROT_OK && s.event == ROT_PAGE_LOST);
    assert(rot_page_add(page, &p2b, &s) == ROT_OK && s.event == ROT_PAGE_BROKEN);

    rot_row_source src = {0};
    assert(rot_page_finish(page, true, 1.0, &src) == ROT_OK);
    size_t pcount = 0;
    const rot_page_part *parts = rot_page_parts(page, &pcount);
    assert(pcount == 2U);
    assert(parts[0].y_start == 0U && parts[0].mark_height == 0U);
    assert(parts[1].mark_height == rot_mark_height(240U, 1.0));
    assert(parts[1].mark_y == 740U);
    assert(parts[1].y_start == 740U + parts[1].mark_height);
    assert(parts[1].lost_before == 1U);
    assert(src.width == 240U && src.height == 740U + parts[1].mark_height + 240U);
    assert(!src.has_unseen);

    /* Verify row reads work in chunks and random order (including partial bar slices). */
    uint8_t *whole = read_whole_source(&src);
    assert_doc_equal(whole, 240U, 740U, &d, 0U, 0U);
    assert_doc_equal(whole + (size_t)parts[1].y_start * 240U * 4U, 240U, 240U, &d, 0U, 900U);

    uint8_t *band = calloc(240U * 10U, 4U);
    assert(band != NULL);
    assert(src.read(src.context, parts[1].mark_y + 4U, 10U, band, 240U * 4U) == ROT_OK);
    assert(memcmp(band, whole + (size_t)(parts[1].mark_y + 4U) * 240U * 4U, 240U * 10U * 4U) == 0);

    /* Real Data Matrix break bar must decode cleanly from the finished row source. */
    rot_mark_found *found = NULL;
    size_t found_count = 0U;
    assert(rot_marks_find(&src, &found, &found_count) == ROT_OK);
    assert(found_count == 1U);
    assert(found[0].mark.break_number == 1U && found[0].mark.break_count == 1U);
    assert(found[0].mark.lost_frames == 1U && found[0].mark.rows_above == 740U);
    assert(found[0].rows.y0 == parts[1].mark_y && found[0].rows.y1 == parts[1].mark_y + parts[1].mark_height);
    free(found);

    /* Adding after finish must fail. */
    assert(rot_page_add(page, &p2b, &s) == ROT_ERR_INVALID_ARG);

    free(band);
    free(whole);
    rot_page_close(page);
    doc_free(&blank);
    doc_free(&d);
}

/* Rule 5: faded edges on top and bottom are removed by middle-of-view quality. */
static void test_rule5_faded_edges(void) {
    synth_doc d = make_rich_doc(240, 800, 55, 8);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);

    uint8_t *buf = malloc((size_t)240 * 240 * 4U);
    assert(buf != NULL);
    const uint32_t fade = 40U;
    for (uint32_t y = 0; y <= 560; y += 35) {
        for (uint32_t r = 0; r < 240; ++r) {
            double a = 1.0;
            if (y > 0U && r < fade) {
                a = (double)r / (double)fade;
            }
            if (y < 560U && r >= 240U - fade) {
                double ab = (double)(239U - r) / (double)fade;
                if (ab < a) {
                    a = ab;
                }
            }
            const uint8_t *sr = d.rgba + (size_t)(y + r) * 240U * 4U;
            uint8_t *dr = buf + (size_t)r * 240U * 4U;
            for (uint32_t x = 0; x < 240; ++x) {
                dr[x * 4U + 0U] = (uint8_t)llround(sr[x * 4U + 0U] * a + 248.0 * (1.0 - a));
                dr[x * 4U + 1U] = (uint8_t)llround(sr[x * 4U + 1U] * a + 247.0 * (1.0 - a));
                dr[x * 4U + 2U] = (uint8_t)llround(sr[x * 4U + 2U] * a + 244.0 * (1.0 - a));
                dr[x * 4U + 3U] = 255U;
            }
        }
        rot_frame f = {.width = 240, .height = 240, .stride = 240 * 4U, .pixels = buf};
        rot_page_step s = {0};
        assert(rot_page_add(page, &f, &s) == ROT_OK);
        assert(s.event == ROT_PAGE_FOLLOWED && s.y == (int32_t)y && s.exact);
    }

    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    assert(src.width == 240U && src.height == 800U && !src.has_unseen);
    uint8_t *whole = read_whole_source(&src);
    assert_doc_equal(whole, 240U, 800U, &d, 0U, 0U);

    free(whole);
    free(buf);
    rot_page_close(page);
    doc_free(&d);
}

/* Rule 6: fixed header, fixed footer (step < footer height), floating button, resting pointer, blank margin. */
static void test_rule6_fixed_elements(void) {
    synth_doc d = make_rich_doc(256, 900, 66, 24);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);

    uint8_t *buf = malloc((size_t)256 * 256 * 4U);
    assert(buf != NULL);

    /* Scroll down with step 20 (< 32 px footer height!) and fixed header (24 px), footer (32 px), button, pointer. */
    for (uint32_t y = 0; y <= 640; y += 20) {
        for (uint32_t r = 0; r < 256; ++r) {
            memcpy(buf + (size_t)r * 256U * 4U, d.rgba + (size_t)(y + r) * 256U * 4U, 256U * 4U);
        }
        /* Fixed header: rows 0..23, distinct stripe pattern. */
        for (uint32_t r = 0; r < 24; ++r) {
            for (uint32_t x = 0; x < 256; ++x) {
                uint8_t *p = buf + ((size_t)r * 256U + x) * 4U;
                p[0] = 30U;
                p[1] = (uint8_t)(40U + r * 3U);
                p[2] = 60U;
            }
        }
        /* Fixed footer: rows 224..255, distinct gradient so garbling would be caught immediately. */
        for (uint32_t r = 224; r < 256; ++r) {
            for (uint32_t x = 0; x < 256; ++x) {
                uint8_t *p = buf + ((size_t)r * 256U + x) * 4U;
                p[0] = (uint8_t)(50U + (r - 224U) * 5U);
                p[1] = 35U;
                p[2] = 45U;
            }
        }
        /* Floating button in middle: [184..216) x [112..144). */
        for (uint32_t r = 112; r < 144; ++r) {
            for (uint32_t x = 184; x < 216; ++x) {
                uint8_t *p = buf + ((size_t)r * 256U + x) * 4U;
                p[0] = 220U;
                p[1] = 60U;
                p[2] = 60U;
            }
        }
        /* Resting mouse pointer arrow at (80, 120), 12x16. */
        for (uint32_t dy = 0; dy < 16; ++dy) {
            for (uint32_t dx = 0; dx <= dy && dx < 12; ++dx) {
                uint8_t *p = buf + ((size_t)(120U + dy) * 256U + (80U + dx)) * 4U;
                p[0] = 10U;
                p[1] = 10U;
                p[2] = 10U;
            }
        }

        rot_frame f = {.width = 256, .height = 256, .stride = 256 * 4U, .pixels = buf};
        rot_page_step s = {0};
        assert(rot_page_add(page, &f, &s) == ROT_OK);
        assert(s.event == ROT_PAGE_FOLLOWED && s.y == (int32_t)y && s.exact);
    }

    rot_page_stats st = rot_page_statistics(page);
    assert(st.fixed_cells > 0U);
    /* Blank left/right margins (x=0..23, y=24..223) must not be marked fixed. */
    /* Total fixed cells: header 32*3=96 + footer 32*4=128 + button 4*4=16 + cursor <=6 = ~246, far below 1024. */
    assert(st.fixed_cells >= 220U && st.fixed_cells < 300U);

    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    assert(src.width == 256U && src.height == 896U && !src.has_unseen);
    uint8_t *whole = read_whole_source(&src);

    /* Header appears once at top [0..24). */
    for (uint32_t r = 0; r < 24; ++r) {
        const uint8_t *p = whole + ((size_t)r * 256U + 100U) * 4U;
        assert(p[0] == 30U && p[1] == (uint8_t)(40U + r * 3U) && p[2] == 60U);
    }
    /* Body [24..864) matches ground truth completely (button, cursor, intermediate header/footer all gone!). */
    assert_doc_equal(whole + (size_t)24 * 256U * 4U, 256U, 840U, &d, 0U, 24U);
    /* Footer appears once and ungarbled at bottom [864..896). */
    for (uint32_t r = 0; r < 32; ++r) {
        const uint8_t *p = whole + ((size_t)(864U + r) * 256U + 100U) * 4U;
        assert(p[0] == (uint8_t)(50U + r * 5U) && p[1] == 35U && p[2] == 45U);
    }

    free(whole);
    free(buf);
    rot_page_close(page);
    doc_free(&d);
}

/* Rule 7: animation, late-loading picture, and text fading in neither break nor trigger fixed cells. */
static void test_rule7_inplace_changes(void) {
    synth_doc d = make_rich_doc(240, 500, 77, 16);
    /* Put a blank placeholder at [80..160) x [80..140) initially, and prepare a rich patch for late load. */
    synth_doc loaded = doc_alloc(240, 500);
    memcpy(loaded.rgba, d.rgba, (size_t)240 * 500 * 4U);
    fill_rect(&d, 80, 80, 160, 140, 248, 247, 244);

    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    uint8_t *buf = malloc((size_t)240 * 240 * 4U);
    assert(buf != NULL);

    /* Stationary animation + fade-in over 4 frames at y=0. */
    for (int step = 0; step < 5; ++step) {
        memcpy(buf, d.rgba, (size_t)240 * 240 * 4U);
        double fade = (double)step / 4.0;
        for (uint32_t y = 80; y < 140; ++y) {
            for (uint32_t x = 80; x < 160; ++x) {
                const uint8_t *sp = loaded.rgba + ((size_t)y * 240U + x) * 4U;
                uint8_t *dp = buf + ((size_t)y * 240U + x) * 4U;
                dp[0] = (uint8_t)llround(248.0 * (1.0 - fade) + sp[0] * fade);
                dp[1] = (uint8_t)llround(247.0 * (1.0 - fade) + sp[1] * fade);
                dp[2] = (uint8_t)llround(244.0 * (1.0 - fade) + sp[2] * fade);
            }
        }
        rot_frame f = {.width = 240, .height = 240, .stride = 240 * 4U, .pixels = buf};
        rot_page_step s = {0};
        assert(rot_page_add(page, &f, &s) == ROT_OK);
        assert(s.event == ROT_PAGE_FOLLOWED && s.y == 0 && s.exact);
    }

    /* Continue scrolling while an animated square at page [160..192) x [200..232) changes every frame. */
    for (uint32_t y = 30; y <= 240; y += 30) {
        for (uint32_t r = 0; r < 240; ++r) {
            memcpy(buf + (size_t)r * 240U * 4U, loaded.rgba + (size_t)(y + r) * 240U * 4U, 240U * 4U);
        }
        if (y <= 200U && y + 240U >= 232U) {
            uint8_t col = (uint8_t)((y * 3U) & 255U);
            for (uint32_t py = 200U; py < 232U; ++py) {
                for (uint32_t px = 160U; px < 192U; ++px) {
                    uint8_t *dp = buf + ((size_t)(py - y) * 240U + px) * 4U;
                    dp[0] = col;
                    dp[1] = (uint8_t)(255U - col);
                    dp[2] = 120U;
                }
            }
        }
        rot_frame f = {.width = 240, .height = 240, .stride = 240 * 4U, .pixels = buf};
        rot_page_step s = {0};
        assert(rot_page_add(page, &f, &s) == ROT_OK);
        assert(s.event == ROT_PAGE_FOLLOWED && s.y == (int32_t)y && s.exact);
    }

    rot_page_stats st = rot_page_statistics(page);
    assert(st.fixed_cells == 0U);
    assert(st.lost == 0U);

    /* Late-loaded picture at [80..160) x [80..140) should have replaced the blank placeholder. */
    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    uint8_t *whole = read_whole_source(&src);
    assert_doc_equal(whole + (size_t)80 * 240U * 4U, 240U, 60U, &loaded, 0U, 80U);

    free(whole);
    free(buf);
    rot_page_close(page);
    doc_free(&loaded);
    doc_free(&d);
}

/* Rule 8 & 9: 2D unseen corners -> has_unseen == true; real disk spill error leaves capture usable. */
static void test_rule9_errors_and_unseen(void) {
    synth_doc d = make_rich_doc(400, 1200, 88, 10);

    /* Invalid spill_dir (regular file /dev/null as directory) triggers real ROT_ERR_IO once spilling starts. */
    rot_page_config bad_cfg = {
        .memory_bytes = 2U * 1024U * 1024U,
        .spill_dir = "/dev/null/cannot-spill",
    };
    rot_page *io_page = NULL;
    assert(rot_page_open(&bad_cfg, &io_page) == ROT_OK);
    rot_page_step s = {.event = ROT_PAGE_JOINED, .part = 99};
    rot_frame bad = {0};
    assert(rot_page_add(io_page, &bad, &s) == ROT_ERR_INVALID_ARG);
    assert(s.event == ROT_PAGE_JOINED && s.part == 99);

    bool hit_io_err = false;
    uint32_t ok_frames = 0U;
    for (uint32_t y = 0; y <= 960; y += 80) {
        rot_frame f = doc_view(&d, 0, y, 256, 200);
        rot_page_step prev = s;
        rot_status st = rot_page_add(io_page, &f, &s);
        if (st == ROT_ERR_IO) {
            assert(s.event == prev.event && s.x == prev.x && s.y == prev.y);
            hit_io_err = true;
            break;
        }
        assert(st == ROT_OK && s.event == ROT_PAGE_FOLLOWED);
        ok_frames++;
    }
    assert(hit_io_err && ok_frames >= 1U);

    /* What was captured before the disk error must remain finishable and readable. */
    rot_row_source io_src = {0};
    assert(rot_page_finish(io_page, false, 1.0, &io_src) == ROT_OK);
    assert(io_src.width == 256U && io_src.height >= 200U);
    uint8_t *io_whole = read_whole_source(&io_src);
    assert_doc_equal(io_whole, io_src.width, io_src.height, &d, 0U, 0U);
    free(io_whole);
    rot_page_close(io_page);

    /* L-shaped 2D walk: (0,0) -> (0,80) -> (80,80) leaves (80..240, 0..80) unseen! */
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    rot_frame f0 = doc_view(&d, 0, 0, 160, 160);
    rot_frame f1 = doc_view(&d, 0, 80, 160, 160);
    rot_frame f2 = doc_view(&d, 80, 80, 160, 160);
    assert(rot_page_add(page, &f0, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED);
    assert(rot_page_add(page, &f1, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.y == 80);
    assert(rot_page_add(page, &f2, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.x == 80 && s.y == 80);

    /* Mismatched frame dimensions must return ROT_ERR_INVALID_ARG. */
    rot_frame wrong_sz = doc_view(&d, 0, 0, 140, 160);
    assert(rot_page_add(page, &wrong_sz, &s) == ROT_ERR_INVALID_ARG);

    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    assert(src.width == 240U && src.height == 240U && src.has_unseen);

    uint8_t *whole = read_whole_source(&src);
    /* Top-right unseen corner must have alpha 0; seen pixels must match ground truth. */
    assert(whole[((size_t)10 * 240U + 200U) * 4U + 3U] == 0U);
    assert(whole[((size_t)10 * 240U + 10U) * 4U + 3U] == 255U);
    assert_doc_equal(whole, 240U, 240U, &d, 0U, 0U);

    free(whole);
    rot_page_close(page);
    doc_free(&d);
}

/* 1,000-step 2D random walk compared pixel by pixel against ground truth. */
static void test_thousand_random_walks(void) {
    const uint32_t dw = 640U;
    const uint32_t dh = 640U;
    const uint32_t vw = 128U;
    const uint32_t vh = 128U;
    synth_doc d = make_rich_doc(dw, dh, 1001, 4);

    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    rng_state rng = {.s = 20261225};
    int32_t x = 256;
    int32_t y = 256;
    int32_t min_x = x;
    int32_t min_y = y;
    int32_t max_x = x;
    int32_t max_y = y;
    int32_t origin_x = x;
    int32_t origin_y = y;

    uint8_t *seen_truth = calloc((size_t)dw * (size_t)dh, 1U);
    assert(seen_truth != NULL);

    for (int step = 0; step < 1000; ++step) {
        if (step > 0) {
            int32_t dx = (int32_t)rng_range(&rng, 0, 80) - 40;
            int32_t dy = (int32_t)rng_range(&rng, 0, 80) - 40;
            if (x + dx < 0) {
                dx = -x;
            }
            if (x + dx > (int32_t)(dw - vw)) {
                dx = (int32_t)(dw - vw) - x;
            }
            if (y + dy < 0) {
                dy = -y;
            }
            if (y + dy > (int32_t)(dh - vh)) {
                dy = (int32_t)(dh - vh) - y;
            }
            x += dx;
            y += dy;
        }
        if (x < min_x) {
            min_x = x;
        }
        if (y < min_y) {
            min_y = y;
        }
        if (x > max_x) {
            max_x = x;
        }
        if (y > max_y) {
            max_y = y;
        }
        for (uint32_t ry = 0; ry < vh; ++ry) {
            memset(seen_truth + (size_t)(y + (int32_t)ry) * dw + (size_t)x, 1, vw);
        }

        rot_frame f = doc_view(&d, (uint32_t)x, (uint32_t)y, vw, vh);
        rot_page_step s = {0};
        assert(rot_page_add(page, &f, &s) == ROT_OK);
        assert(s.event == ROT_PAGE_FOLLOWED || s.event == ROT_PAGE_SAME);
        assert(s.part == 0U && s.exact);
        assert(s.x == x - origin_x && s.y == y - origin_y);
    }

    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    uint32_t exp_w = (uint32_t)(max_x - min_x) + vw;
    uint32_t exp_h = (uint32_t)(max_y - min_y) + vh;
    assert(src.width == exp_w && src.height == exp_h);

    uint8_t *whole = read_whole_source(&src);
    bool exp_unseen = false;
    for (uint32_t ry = 0; ry < exp_h; ++ry) {
        for (uint32_t rx = 0; rx < exp_w; ++rx) {
            bool ts = seen_truth[(size_t)(min_y + (int32_t)ry) * dw + (size_t)(min_x + (int32_t)rx)] != 0U;
            const uint8_t *gp = whole + ((size_t)ry * exp_w + rx) * 4U;
            const uint8_t *dp = d.rgba + ((size_t)(min_y + (int32_t)ry) * dw + (size_t)(min_x + (int32_t)rx)) * 4U;
            if (!ts) {
                exp_unseen = true;
                assert(gp[0] == 0U && gp[1] == 0U && gp[2] == 0U && gp[3] == 0U);
            } else {
                assert(gp[3] == 255U);
                assert(gp[0] == dp[0] && gp[1] == dp[1] && gp[2] == dp[2]);
            }
        }
    }
    assert(src.has_unseen == exp_unseen);

    free(whole);
    free(seen_truth);
    rot_page_close(page);
    doc_free(&d);
}

static synth_doc make_periodic_table_doc(uint32_t w, uint32_t h) {
    synth_doc d = doc_alloc(w, h);
    fill_rect(&d, 0, 0, w, h, 250, 249, 246);
    rng_state rng = {.s = 777};
    for (uint32_t r = 0; r * 28U + 28U <= h; ++r) {
        uint32_t y = r * 28U;
        fill_rect(&d, 0, y, w, y + 1U, 200, 204, 212);
        bool ident = (r >= 10U && r <= 32U);
        for (uint32_t x = 140U; x + 8U < w; x += 48U) {
            fill_rect(&d, x, y + 8U, x + 22U, y + 18U, 50, 56, 70);
        }
        if (ident) {
            fill_rect(&d, 16U, y + 8U, 90U, y + 18U, 60, 62, 68);
        } else {
            for (uint32_t b = 0U; b < 6U; ++b) {
                uint32_t px = 16U + b * 14U + (rng_next(&rng) % 4U);
                uint8_t c = (uint8_t)rng_range(&rng, 25, 110);
                fill_rect(&d, px, y + 6U, px + 8U, y + 20U, c, (uint8_t)(c + 10U), (uint8_t)(c + 20U));
            }
        }
    }
    return d;
}

/* Periodic identical rows: continuous scroll follows; jump into identical rows must not false-join. */
static void test_periodic_table_jump_and_cont(void) {
    synth_doc d = make_periodic_table_doc(240, 1200);
    rot_page *p_cont = NULL;
    assert(rot_page_open(NULL, &p_cont) == ROT_OK);
    rot_page_step s = {0};
    for (uint32_t y = 0; y <= 960; y += 24) {
        rot_frame f = doc_view(&d, 0, y, 240, 224);
        assert(rot_page_add(p_cont, &f, &s) == ROT_OK);
        assert(s.event == ROT_PAGE_FOLLOWED && s.part == 0U && s.y == (int32_t)y && s.exact);
    }
    rot_page_close(p_cont);

    rot_page *p_jump = NULL;
    assert(rot_page_open(NULL, &p_jump) == ROT_OK);
    for (uint32_t y = 0; y <= 72; y += 24) {
        rot_frame f = doc_view(&d, 0, y, 240, 224);
        assert(rot_page_add(p_jump, &f, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.part == 0U);
    }
    /* Jump far into the identical-row band: must hold rather than falsely join part 0. */
    rot_frame j0 = doc_view(&d, 0, 440, 240, 224);
    assert(rot_page_add(p_jump, &j0, &s) == ROT_OK && s.event == ROT_PAGE_LOST);
    rot_page_close(p_jump);
    doc_free(&d);
}

/* Autohide header on frame 0 vanishes while scrolling down and must not ghost into the body. */
static void test_autohide_header_clean(void) {
    synth_doc d = make_rich_doc(240, 640, 313, 12);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    uint8_t *buf = malloc((size_t)240 * 240 * 4U);
    assert(buf != NULL);

    for (uint32_t i = 0; i <= 10; ++i) {
        uint32_t y = i * 32U;
        for (uint32_t r = 0; r < 240; ++r) {
            memcpy(buf + (size_t)r * 240U * 4U, d.rgba + (size_t)(y + r) * 240U * 4U, 240U * 4U);
        }
        if (i == 0U) {
            for (uint32_t r = 0; r < 32; ++r) {
                for (uint32_t x = 0; x < 240; ++x) {
                    uint8_t *p = buf + ((size_t)r * 240U + x) * 4U;
                    p[0] = 36U;
                    p[1] = 44U;
                    p[2] = 60U;
                }
            }
        }
        rot_frame f = {.width = 240, .height = 240, .stride = 240 * 4U, .pixels = buf};
        rot_page_step s = {0};
        assert(rot_page_add(page, &f, &s) == ROT_OK);
        assert(s.event == ROT_PAGE_FOLLOWED && s.y == (int32_t)y && s.exact);
    }

    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    uint8_t *whole = read_whole_source(&src);
    assert_doc_equal(whole + (size_t)32 * 240U * 4U, 240U, src.height - 32U, &d, 0U, 32U);
    free(whole);
    free(buf);
    rot_page_close(page);
    doc_free(&d);
}

/* Flicker (+-1 luma) with a moving pointer keeps exact integer placement and erases the pointer. */
static void test_flicker_and_moving_pointer(void) {
    synth_doc d = make_rich_doc(240, 640, 419, 12);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    uint8_t *buf = malloc((size_t)240 * 240 * 4U);
    assert(buf != NULL);

    for (uint32_t i = 0; i <= 10; ++i) {
        uint32_t y = i * 32U;
        int delta = (i & 1U) != 0U ? 1 : -1;
        for (uint32_t r = 0; r < 240; ++r) {
            const uint8_t *sr = d.rgba + (size_t)(y + r) * 240U * 4U;
            uint8_t *dr = buf + (size_t)r * 240U * 4U;
            for (uint32_t x = 0; x < 240; ++x) {
                for (int c = 0; c < 3; ++c) {
                    int v = (int)sr[x * 4U + (size_t)c] + delta;
                    dr[x * 4U + (size_t)c] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
                }
                dr[x * 4U + 3U] = 255U;
            }
        }
        uint32_t px = 64U + (i * 15U) % 96U;
        uint32_t py = 148U + (i * 17U) % 20U;
        for (uint32_t dy = 0; dy < 14; ++dy) {
            for (uint32_t dx = 0; dx <= dy && dx < 10; ++dx) {
                uint8_t *p = buf + ((size_t)(py + dy) * 240U + (px + dx)) * 4U;
                p[0] = 16U;
                p[1] = 16U;
                p[2] = 16U;
            }
        }
        rot_frame f = {.width = 240, .height = 240, .stride = 240 * 4U, .pixels = buf};
        rot_page_step s = {0};
        assert(rot_page_add(page, &f, &s) == ROT_OK);
        assert(s.event == ROT_PAGE_FOLLOWED && s.x == 0 && s.y == (int32_t)y && s.exact);
    }

    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    uint8_t *whole = read_whole_source(&src);
    for (uint32_t y = 32; y + 128U < src.height; ++y) {
        for (uint32_t x = 32; x < 208; ++x) {
            const uint8_t *gp = whole + ((size_t)y * 240U + x) * 4U;
            const uint8_t *dp = d.rgba + ((size_t)y * 240U + x) * 4U;
            for (int c = 0; c < 3; ++c) {
                int diff = (int)gp[c] - (int)dp[c];
                assert(diff >= -1 && diff <= 1);
            }
        }
    }
    free(whole);
    free(buf);
    rot_page_close(page);
    doc_free(&d);
}

/* Narrow terminal with repeating left prompts must break cleanly on non-overlapping jumps. */
static void test_narrow_terminal_prefix_jump(void) {
    synth_doc d = doc_alloc(240, 1200);
    fill_rect(&d, 0, 0, 240, 1200, 20, 22, 28);
    rng_state rng = {.s = 505};
    for (uint32_t row = 0; row * 20U + 20U <= 1200U; ++row) {
        uint32_t y = row * 20U;
        uint8_t pr = (row % 5U == 0U) ? 120U : 108U;
        uint8_t pg = (row % 5U == 0U) ? 220U : 178U;
        uint8_t pb = (row % 5U == 0U) ? 140U : 232U;
        for (uint32_t x = 14U; x < 110U; x += 8U) {
            fill_rect(&d, x, y + 4U, x + 5U, y + 14U, pr, pg, pb);
        }
        for (uint32_t x = 124U; x + 8U < 230U; x += 10U) {
            if ((rng_next(&rng) & 3U) != 0U) {
                uint8_t c = (uint8_t)rng_range(&rng, 160, 240);
                fill_rect(&d, x, y + 4U, x + 6U, y + 14U, c, c, (uint8_t)(c - 15U));
            }
        }
    }

    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    rot_page_step s = {0};
    for (uint32_t y = 0; y <= 150; y += 30) {
        rot_frame f = doc_view(&d, 0, y, 240, 240);
        assert(rot_page_add(page, &f, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.part == 0U);
    }
    /* Non-overlapping jump by 300 px (multiple of 100-px prompt period) must break, never false-join. */
    rot_frame j0 = doc_view(&d, 0, 500, 240, 240);
    rot_frame j1 = doc_view(&d, 0, 530, 240, 240);
    assert(rot_page_add(page, &j0, &s) == ROT_OK && s.event == ROT_PAGE_LOST);
    assert(rot_page_add(page, &j1, &s) == ROT_OK && s.event == ROT_PAGE_BROKEN && s.part == 1U);

    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    size_t pcount = 0U;
    (void)rot_page_parts(page, &pcount);
    assert(pcount == 2U);

    rot_page_close(page);
    doc_free(&d);
}

/* Post-spill live ENOSPC/EFBIG failure must still finish and read back cleanly via read-bypass. */
static void test_post_spill_enospc_finish(void) {
    synth_doc d = make_rich_doc(256, 2400, 901, 12);
    rot_page_config cfg = {
        .memory_bytes = 2U * 1024U * 1024U,
        .spill_dir = NULL,
    };
    rot_page *page = NULL;
    assert(rot_page_open(&cfg, &page) == ROT_OK);

    rot_page_step s = {0};
    uint32_t y = 0U;
    uint32_t spilled_y = 0U;
    for (; y <= 2000U; y += 80U) {
        rot_frame f = doc_view(&d, 0U, y, 256U, 200U);
        assert(rot_page_add(page, &f, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED);
        if (rot_page_statistics(page).spilled_bytes > 0U) {
            spilled_y = y;
            y += 80U;
            break;
        }
    }
    uint64_t cur_spilled = rot_page_statistics(page).spilled_bytes;
    assert(cur_spilled > 0U && spilled_y > 0U);

    struct rlimit old_lim = {0};
    assert(getrlimit(RLIMIT_FSIZE, &old_lim) == 0);
    void (*old_sig)(int) = signal(SIGXFSZ, SIG_IGN);
    struct rlimit tight = {.rlim_cur = (rlim_t)cur_spilled, .rlim_max = old_lim.rlim_max};
    assert(setrlimit(RLIMIT_FSIZE, &tight) == 0);

    bool hit_err = false;
    for (; y <= 2200U; y += 80U) {
        rot_frame f = doc_view(&d, 0U, y, 256U, 200U);
        rot_page_step prev = s;
        rot_status st = rot_page_add(page, &f, &s);
        if (st == ROT_ERR_NO_SPACE) {
            assert(s.event == prev.event && s.x == prev.x && s.y == prev.y);
            hit_err = true;
            break;
        }
        assert(st == ROT_OK && s.event == ROT_PAGE_FOLLOWED);
    }
    assert(hit_err);

    /* Keep tight RLIMIT_FSIZE active through finish and full readback to prove zero spill writes on salvage. */
    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    assert(src.width == 256U && src.height >= spilled_y + 200U);
    uint8_t *whole = read_whole_source(&src);
    assert_doc_equal(whole, src.width, src.height, &d, 0U, 0U);

    assert(setrlimit(RLIMIT_FSIZE, &old_lim) == 0);
    signal(SIGXFSZ, old_sig);
    free(whole);
    rot_page_close(page);
    doc_free(&d);
}

/* Low-texture (gradient < 16 everywhere) brightness flicker must snap to 0 px exact with no 1 px slip. */
static void test_low_texture_flicker_exact(void) {
    synth_doc d = doc_alloc(240, 560);
    /* Bilinear random 6x6 grid: aperiodic high block variance (> 9) with every 1-px gradient <= 11 (< 16). */
    enum {
        CELL = 6,
        GW = 41,
        GH = 95,
    };
    uint8_t grid[GH][GW];
    rng_state rng = {.s = 606};
    for (uint32_t gy = 0; gy < GH; ++gy) {
        for (uint32_t gx = 0; gx < GW; ++gx) {
            grid[gy][gx] = (uint8_t)rng_range(&rng, 136U, 200U);
        }
    }
    for (uint32_t y = 0; y < 560U; ++y) {
        uint32_t gy = y / CELL;
        double ty = (double)(y % CELL) / (double)CELL;
        for (uint32_t x = 0; x < 240U; ++x) {
            uint32_t gx = x / CELL;
            double tx = (double)(x % CELL) / (double)CELL;
            double v0 = (1.0 - tx) * grid[gy][gx] + tx * grid[gy][gx + 1U];
            double v1 = (1.0 - tx) * grid[gy + 1U][gx] + tx * grid[gy + 1U][gx + 1U];
            uint8_t c = (uint8_t)llround((1.0 - ty) * v0 + ty * v1);
            uint8_t *p = d.rgba + ((size_t)y * 240U + x) * 4U;
            p[0] = c;
            p[1] = c;
            p[2] = c;
            p[3] = 255U;
        }
    }

    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    uint8_t *buf = malloc((size_t)240 * 240 * 4U);
    assert(buf != NULL);

    for (uint32_t i = 0; i <= 10U; ++i) {
        uint32_t y = i * 24U;
        int delta = (i & 1U) != 0U ? 1 : -1;
        for (uint32_t r = 0; r < 240U; ++r) {
            const uint8_t *sr = d.rgba + (size_t)(y + r) * 240U * 4U;
            uint8_t *dr = buf + (size_t)r * 240U * 4U;
            for (uint32_t x = 0; x < 240U; ++x) {
                for (int c = 0; c < 3; ++c) {
                    int v = (int)sr[x * 4U + (size_t)c] + delta;
                    dr[x * 4U + (size_t)c] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
                }
                dr[x * 4U + 3U] = 255U;
            }
        }
        rot_frame f = {.width = 240, .height = 240, .stride = 240 * 4U, .pixels = buf};
        rot_page_step s = {0};
        assert(rot_page_add(page, &f, &s) == ROT_OK);
        assert(s.event == ROT_PAGE_FOLLOWED && s.x == 0 && s.y == (int32_t)y && s.exact);
    }

    free(buf);
    rot_page_close(page);
    doc_free(&d);
}

/* Short-clip frame-0 center occluder, stationary 1-frame occluder, and outer-edge moving overlay are rejected. */
static void test_short_clip_occluder_and_edge_overlay(void) {
    synth_doc d = make_rich_doc(240, 480, 707, 12);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    uint8_t *buf = malloc((size_t)240 * 240 * 4U);
    assert(buf != NULL);

    /* 4-frame scroll: frame-0 center occluder (q=255), plus moving overlay in outer-left q<80 band on frames 1..3. */
    for (uint32_t i = 0; i < 4U; ++i) {
        uint32_t y = i * 32U;
        for (uint32_t r = 0; r < 240U; ++r) {
            memcpy(buf + (size_t)r * 240U * 4U, d.rgba + (size_t)(y + r) * 240U * 4U, 240U * 4U);
        }
        if (i == 0U) {
            for (uint32_t r = 112; r < 128; ++r) {
                for (uint32_t x = 112; x < 128; ++x) {
                    uint8_t *p = buf + ((size_t)r * 240U + x) * 4U;
                    p[0] = 12U;
                    p[1] = 12U;
                    p[2] = 12U;
                }
            }
        } else {
            uint32_t ox = 16U + (i & 1U) * 10U;
            uint32_t oy = 60U + i * 24U;
            for (uint32_t r = oy; r < oy + 14U; ++r) {
                for (uint32_t x = ox; x < ox + 14U; ++x) {
                    uint8_t *p = buf + ((size_t)r * 240U + x) * 4U;
                    p[0] = 18U;
                    p[1] = 22U;
                    p[2] = 26U;
                }
            }
        }
        rot_frame f = {.width = 240, .height = 240, .stride = 240 * 4U, .pixels = buf};
        rot_page_step s = {0};
        assert(rot_page_add(page, &f, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.y == (int32_t)y && s.exact);
    }

    /* Stationary frame at y=96 with a 1-frame dark occluder must not overwrite clean background. */
    for (uint32_t r = 0; r < 240U; ++r) {
        memcpy(buf + (size_t)r * 240U * 4U, d.rgba + (size_t)(96U + r) * 240U * 4U, 240U * 4U);
    }
    for (uint32_t r = 100; r < 116; ++r) {
        for (uint32_t x = 100; x < 116; ++x) {
            uint8_t *p = buf + ((size_t)r * 240U + x) * 4U;
            p[0] = 10U;
            p[1] = 10U;
            p[2] = 10U;
        }
    }
    rot_frame sf = {.width = 240, .height = 240, .stride = 240 * 4U, .pixels = buf};
    rot_page_step s = {0};
    assert(rot_page_add(page, &sf, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.y == 96 && s.exact);

    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    uint8_t *whole = read_whole_source(&src);
    assert_doc_equal(whole, src.width, src.height, &d, 0U, 0U);

    free(whole);
    free(buf);
    rot_page_close(page);
    doc_free(&d);
}

/* BGR input frames must produce exact RGB output and identical-frame detection. */
static void test_bgr_frames(void) {
    synth_doc rgb = make_rich_doc(240, 480, 808, 12);
    synth_doc bgr = doc_alloc(240, 480);
    for (size_t i = 0; i < (size_t)240 * 480; ++i) {
        bgr.rgba[i * 4U + 0U] = rgb.rgba[i * 4U + 2U];
        bgr.rgba[i * 4U + 1U] = rgb.rgba[i * 4U + 1U];
        bgr.rgba[i * 4U + 2U] = rgb.rgba[i * 4U + 0U];
        bgr.rgba[i * 4U + 3U] = 255U;
    }

    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    rot_page_step s = {0};
    for (uint32_t y = 0; y <= 240U; y += 60U) {
        rot_frame f = doc_view(&bgr, 0U, y, 240U, 200U);
        f.bgr = true;
        assert(rot_page_add(page, &f, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.y == (int32_t)y && s.exact);
        if (y == 60U) {
            assert(rot_page_add(page, &f, &s) == ROT_OK && s.event == ROT_PAGE_SAME);
        }
    }

    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    uint8_t *whole = read_whole_source(&src);
    assert_doc_equal(whole, src.width, src.height, &rgb, 0U, 0U);

    free(whole);
    rot_page_close(page);
    doc_free(&bgr);
    doc_free(&rgb);
}

/* rot_page_live_info reports state, alive part count, and active part dimensions live. */
static void test_live_info(void) {
    rot_page_live info = {.parts = 99U, .active_width = 99U, .active_height = 99U, .state = ROT_STATE_LOST};
    rot_page_live_info(NULL, &info);
    assert(info.parts == 0U && info.active_width == 0U && info.active_height == 0U && info.state == ROT_STATE_EMPTY);

    synth_doc d = make_rich_doc(240, 1000, 818, 12);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    rot_page_live_info(page, NULL);
    rot_page_live_info(page, &info);
    assert(info.parts == 0U && info.state == ROT_STATE_EMPTY);

    rot_page_step s = {0};
    rot_frame f0 = doc_view(&d, 0U, 0U, 240U, 200U);
    assert(rot_page_add(page, &f0, &s) == ROT_OK);
    rot_page_live_info(page, &info);
    assert(info.parts == 1U && info.active_width == 240U && info.active_height == 200U &&
           info.state == ROT_STATE_TRACKING);

    rot_frame f1 = doc_view(&d, 0U, 60U, 240U, 200U);
    assert(rot_page_add(page, &f1, &s) == ROT_OK);
    rot_page_live_info(page, &info);
    assert(info.parts == 1U && info.active_width == 240U && info.active_height == 260U &&
           info.state == ROT_STATE_TRACKING);

    rot_frame j0 = doc_view(&d, 0U, 600U, 240U, 200U);
    assert(rot_page_add(page, &j0, &s) == ROT_OK && s.event == ROT_PAGE_LOST);
    rot_page_live_info(page, &info);
    assert(info.parts == 1U && info.state == ROT_STATE_LOST);

    rot_frame j1 = doc_view(&d, 0U, 640U, 240U, 200U);
    assert(rot_page_add(page, &j1, &s) == ROT_OK && s.event == ROT_PAGE_BROKEN);
    rot_page_live_info(page, &info);
    assert(info.parts == 2U && info.active_width == 240U && info.active_height == 240U &&
           info.state == ROT_STATE_TRACKING);

    rot_page_close(page);
    doc_free(&d);
}

/* Tiny and non-multiple-of-8 viewports stitch and finish cleanly without boundary UB. */
static void test_tiny_and_non_mult8_viewports(void) {
    synth_doc d = make_rich_doc(260, 260, 828, 4);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    rot_page_step s = {0};

    rot_frame a0 = doc_view(&d, 0U, 0U, 133U, 117U);
    rot_frame a1 = doc_view(&d, 17U, 23U, 133U, 117U);
    rot_frame a2 = doc_view(&d, 34U, 46U, 133U, 117U);
    assert(rot_page_add(page, &a0, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.exact);
    assert(rot_page_add(page, &a1, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.x == 17 && s.y == 23 && s.exact);
    assert(rot_page_add(page, &a2, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.x == 34 && s.y == 46 && s.exact);

    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    assert(src.width == 167U && src.height == 163U && src.has_unseen);
    uint8_t *whole = read_whole_source(&src);
    assert_doc_equal(whole, src.width, src.height, &d, 0U, 0U);
    free(whole);
    rot_page_close(page);

    /* Tiny 2x2 viewport exercises minimal ramp and blank/finish paths cleanly. */
    rot_page *tiny = NULL;
    assert(rot_page_open(NULL, &tiny) == ROT_OK);
    rot_frame t0 = doc_view(&d, 4U, 4U, 2U, 2U);
    assert(rot_page_add(tiny, &t0, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED);
    assert(rot_page_add(tiny, &t0, &s) == ROT_OK && s.event == ROT_PAGE_SAME);
    rot_row_source tsrc = {0};
    assert(rot_page_finish(tiny, false, 1.0, &tsrc) == ROT_OK);
    assert(tsrc.width == 2U && tsrc.height == 2U && !tsrc.has_unseen);
    uint8_t *twhole = read_whole_source(&tsrc);
    assert_doc_equal(twhole, 2U, 2U, &d, 4U, 4U);
    free(twhole);
    rot_page_close(tiny);
    doc_free(&d);
}

/* A single bridge frame overlapping 3 parts must merge all 3 into Part 0 atomically. */
static void test_multiway_join(void) {
    synth_doc d = make_rich_doc(640, 640, 838, 8);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    rot_page_step s = {0};

    /* Part 0: [0..240) x [0..260). */
    rot_frame p0a = doc_view(&d, 0U, 0U, 240U, 240U);
    rot_frame p0b = doc_view(&d, 0U, 20U, 240U, 240U);
    assert(rot_page_add(page, &p0a, &s) == ROT_OK && s.part == 0U);
    assert(rot_page_add(page, &p0b, &s) == ROT_OK && s.part == 0U);

    /* Part 1: [320..560) x [0..260). */
    rot_frame p1a = doc_view(&d, 320U, 0U, 240U, 240U);
    rot_frame p1b = doc_view(&d, 320U, 20U, 240U, 240U);
    assert(rot_page_add(page, &p1a, &s) == ROT_OK && s.event == ROT_PAGE_LOST);
    assert(rot_page_add(page, &p1b, &s) == ROT_OK && s.event == ROT_PAGE_BROKEN && s.part == 1U);

    /* Part 2: [160..400) x [320..580). */
    rot_frame p2a = doc_view(&d, 160U, 320U, 240U, 240U);
    rot_frame p2b = doc_view(&d, 160U, 340U, 240U, 240U);
    assert(rot_page_add(page, &p2a, &s) == ROT_OK && s.event == ROT_PAGE_LOST);
    assert(rot_page_add(page, &p2b, &s) == ROT_OK && s.event == ROT_PAGE_BROKEN && s.part == 2U);

    rot_page_live info = {0};
    rot_page_live_info(page, &info);
    assert(info.parts == 3U);

    /* Bridge frame at (160, 140) overlaps Parts 0, 1, and 2 simultaneously. */
    rot_frame bridge = doc_view(&d, 160U, 140U, 240U, 240U);
    assert(rot_page_add(page, &bridge, &s) == ROT_OK);
    assert(s.event == ROT_PAGE_JOINED && s.part == 0U && s.x == 160 && s.y == 140 && s.exact);
    rot_page_live_info(page, &info);
    assert(info.parts == 1U);

    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    size_t pcount = 0U;
    (void)rot_page_parts(page, &pcount);
    assert(pcount == 1U && src.width == 560U && src.height == 580U);
    uint8_t *whole = read_whole_source(&src);
    assert_doc_equal(whole, src.width, src.height, &d, 0U, 0U);

    free(whole);
    rot_page_close(page);
    doc_free(&d);
}

/* Shielding an earlier cell must not leave refresh_fixed stale for a fixed cell promoted later in the same pass. */
static void test_fused_shield_and_late_fixed_promotion(void) {
    synth_doc d = make_rich_doc(256, 640, 848, 12);
    uint8_t *buf = malloc((size_t)256 * 256 * 4U);
    assert(buf != NULL);

    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    rot_page_step s = {0};

    static const uint32_t ys[4] = {0U, 80U, 160U, 240U};
    for (size_t i = 0U; i < 4U; ++i) {
        for (uint32_t r = 0U; r < 256U; ++r) {
            memcpy(buf + (size_t)r * 256U * 4U, d.rgba + (size_t)(ys[i] + r) * 256U * 4U, (size_t)256U * 4U);
        }
        /* Paint a 32x32 red floating button at [184..216) x [112..144) on every frame. */
        for (uint32_t y = 112U; y < 144U; ++y) {
            for (uint32_t x = 184U; x < 216U; ++x) {
                uint8_t *p = buf + ((size_t)y * 256U + x) * 4U;
                p[0] = 220U;
                p[1] = 20U;
                p[2] = 20U;
                p[3] = 255U;
            }
        }
        /* Add a 1-frame dark cursor above the button on frame 2 to trigger lazy refresh_fixed copying first. */
        if (i == 2U) {
            for (uint32_t y = 32U; y < 44U; ++y) {
                for (uint32_t x = 40U; x < 52U; ++x) {
                    uint8_t *p = buf + ((size_t)y * 256U + x) * 4U;
                    p[0] = 20U;
                    p[1] = 20U;
                    p[2] = 20U;
                    p[3] = 255U;
                }
            }
        }
        rot_frame f = {.width = 256U, .height = 256U, .stride = 256U * 4U, .pixels = buf, .bgr = false};
        assert(rot_page_add(page, &f, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED && s.y == (int32_t)ys[i] &&
               s.exact);
    }

    rot_page_stats st = rot_page_statistics(page);
    assert(st.fixed_cells >= 4U);

    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    assert(src.width == 256U && src.height == 496U);
    uint8_t *whole = read_whole_source(&src);

    /* From frame 2's top (y=160) to before frame 3's button (y=352): cursor (192..204) and button (192..224, 272..304)
     * must all match the clean document with zero leaked overlay pixels. */
    for (uint32_t y = 160U; y < 352U; ++y) {
        const uint8_t *gr = whole + (size_t)y * 256U * 4U;
        const uint8_t *dr = d.rgba + (size_t)y * 256U * 4U;
        for (uint32_t x = 0U; x < 256U; ++x) {
            assert(gr[x * 4U + 3U] == 255U);
            assert(gr[x * 4U + 0U] == dr[x * 4U + 0U]);
            assert(gr[x * 4U + 1U] == dr[x * 4U + 1U]);
            assert(gr[x * 4U + 2U] == dr[x * 4U + 2U]);
        }
    }

    free(whole);
    free(buf);
    rot_page_close(page);
    doc_free(&d);
}

static size_t opaque_pixels(rot_page *page, rot_row_source *src) {
    assert(rot_page_finish(page, false, 1.0, src) == ROT_OK);
    uint8_t *buf = read_whole_source(src);
    size_t seen = 0;
    for (size_t i = 0; i < (size_t)src->width * src->height; ++i) {
        seen += buf[i * 4U + 3U] != 0U;
    }
    free(buf);
    return seen;
}

/* A frame that the disk refuses is not in the picture, not even in part. */
static void test_refused_frame_leaves_page(void) {
    synth_doc d = make_rich_doc(1024, 512, 838, 8);
    const rot_page_config cfg = {.memory_bytes = 3200000};
    rot_status st = ROT_ERR_NO_SPACE;
    size_t nth = 1;
    for (; st != ROT_OK; ++nth) {
        rot_page *page = NULL;
        assert(rot_page_open(&cfg, &page) == ROT_OK);
        rot_page_step s = {0};
        rot_frame a = doc_view(&d, 0, 0, 1024, 256);
        rot_frame b = doc_view(&d, 0, 80, 1024, 256);
        assert(rot_page_add(page, &a, &s) == ROT_OK);
        pwrites_until_full = nth;
        st = rot_page_add(page, &b, &s);
        assert(st == ROT_OK || st == ROT_ERR_NO_SPACE);
        rot_row_source src = {0};
        size_t seen = opaque_pixels(page, &src);
        uint32_t rows = st == ROT_OK ? 336U : 256U;
        assert(src.width == 1024U && src.height == rows && !src.has_unseen && seen == (size_t)1024U * rows);
        assert(rot_page_statistics(page).frames == (st == ROT_OK ? 2U : 1U));
        pwrites_until_full = 0;
        rot_page_close(page);
    }
    assert(nth > 3U);
    doc_free(&d);
}

/* A frame that joins three parts does so entirely or leaves all three as they were. */
static void test_refused_join_leaves_parts(void) {
    synth_doc d = make_rich_doc(640, 640, 838, 8);
    const rot_page_config cfg = {.memory_bytes = 1500000};
    const uint32_t at[7][2] = {{0, 0}, {0, 20}, {320, 0}, {320, 20}, {160, 320}, {160, 340}, {160, 140}};
    bool fits = false;
    size_t nth = 1;
    for (; !fits; ++nth) {
        rot_page *page = NULL;
        assert(rot_page_open(&cfg, &page) == ROT_OK);
        rot_page_step s = {0};
        for (size_t i = 0; i < 6U; ++i) {
            rot_frame f = doc_view(&d, at[i][0], at[i][1], 240, 240);
            assert(rot_page_add(page, &f, &s) == ROT_OK);
        }
        rot_page_live live = {0};
        rot_page_live_info(page, &live);
        assert(live.parts == 3U);

        rot_frame bridge = doc_view(&d, at[6][0], at[6][1], 240, 240);
        pwrites_until_full = nth;
        rot_status st = rot_page_add(page, &bridge, &s);
        pwrites_until_full = 0;
        assert(st == ROT_OK || st == ROT_ERR_NO_SPACE);
        fits = st == ROT_OK;
        if (!fits) {
            assert(rot_page_add(page, &bridge, &s) == ROT_ERR_NO_SPACE);
        }
        rot_page_live_info(page, &live);
        rot_row_source src = {0};
        size_t seen = opaque_pixels(page, &src);
        if (st == ROT_OK) {
            assert(live.parts == 1U && s.event == ROT_PAGE_JOINED && seen == 211200U);
        } else {
            assert(live.parts == 3U && src.width == 240U && src.height == 780U && seen == 187200U);
        }
        rot_page_close(page);
    }
    assert(nth > 5U);
    doc_free(&d);
}

/* A picture that replaces its placeholder on a resting page is confirmed by the next identical frame. */
static void check_late_image(bool last_look) {
    synth_doc d = make_rich_doc(240, 240, 707, 12);
    fill_rect(&d, 96, 96, 144, 144, 190, 190, 190);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    rot_frame f = doc_view(&d, 0, 0, 240, 240);
    rot_page_step s = {0};
    assert(rot_page_add(page, &f, &s) == ROT_OK);
    for (uint32_t y = 96; y < 144; ++y) {
        for (uint32_t x = 96; x < 144; ++x) {
            uint8_t v = (x + y) % 2U ? 32U : 220U;
            fill_rect(&d, x, y, x + 1U, y + 1U, v, v, v);
        }
    }
    rot_page_live live = {0};
    rot_page_live_info(page, &live);
    assert(!live.unconfirmed);
    assert(rot_page_add(page, &f, &s) == ROT_OK && s.event == ROT_PAGE_FOLLOWED);
    rot_page_live_info(page, &live);
    assert(live.unconfirmed);
    if (last_look) {
        rot_frame other = doc_view(&d, 0, 0, 240, 240);
        uint8_t *px = malloc((size_t)240U * 240U * 4U);
        assert(px != NULL);
        memset(px, 90, (size_t)240U * 240U * 4U);
        other.pixels = px;
        other.stride = (size_t)240U * 4U;
        assert(rot_page_confirm(page, &other) == ROT_OK);
        free(px);
        rot_page_live_info(page, &live);
        assert(live.unconfirmed && rot_page_confirm(page, &f) == ROT_OK);
    } else {
        assert(rot_page_add(page, &f, &s) == ROT_OK && s.event == ROT_PAGE_SAME);
    }
    rot_page_live_info(page, &live);
    rot_page_stats stats = rot_page_statistics(page);
    assert(!live.unconfirmed && stats.exact == 2U && stats.frames == (last_look ? 2U : 3U));
    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    uint8_t *buf = read_whole_source(&src);
    assert(memcmp(buf, d.rgba, (size_t)240 * 240 * 4U) == 0);
    free(buf);
    rot_page_close(page);
    doc_free(&d);
}

/* The last spill, which makes room for writing the picture, is counted too. */
static void test_spill_of_finish_counts(void) {
    synth_doc d = make_rich_doc(256, 1600, 838, 8);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    rot_page_step s = {0};
    for (uint32_t y = 0; y <= 1240U; y += 80U) {
        rot_frame f = doc_view(&d, 0, y, 256, 240);
        assert(rot_page_add(page, &f, &s) == ROT_OK);
    }
    assert(rot_page_statistics(page).spilled_bytes == 0U);
    rot_row_source src = {0};
    assert(rot_page_finish(page, false, 1.0, &src) == ROT_OK);
    assert(rot_page_statistics(page).spilled_bytes > 0U);
    rot_page_close(page);
    doc_free(&d);
}

int main(void) {
    test_rule1_same();
    test_rule2_ambiguity_and_continuity();
    test_rule3_approximate_video();
    test_rule4_and_rule8_lost_broken_joined();
    test_rule5_faded_edges();
    test_rule6_fixed_elements();
    test_rule7_inplace_changes();
    test_rule9_errors_and_unseen();
    test_thousand_random_walks();
    test_periodic_table_jump_and_cont();
    test_autohide_header_clean();
    test_flicker_and_moving_pointer();
    test_narrow_terminal_prefix_jump();
    test_post_spill_enospc_finish();
    test_low_texture_flicker_exact();
    test_short_clip_occluder_and_edge_overlay();
    test_bgr_frames();
    test_live_info();
    test_tiny_and_non_mult8_viewports();
    test_multiway_join();
    test_fused_shield_and_late_fixed_promotion();
    test_refused_frame_leaves_page();
    test_refused_join_leaves_parts();
    check_late_image(false);
    check_late_image(true);
    test_spill_of_finish_counts();
    printf("test_page: all tests passed\n");
    return 0;
}
