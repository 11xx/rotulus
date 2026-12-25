#define _POSIX_C_SOURCE 200809L

#include "engine/anchors.h"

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

static uint32_t rng_next(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

/* 5x7 bitmap glyphs for '0'-'9' and 'a'-'z' (each row uses bits 4..0). */
static const uint8_t glyph_digits[10][7] = {
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
    {0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F}, {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E},
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},
};

static const uint8_t glyph_lower[26][7] = {
    {0x00, 0x00, 0x0E, 0x01, 0x0F, 0x11, 0x0F}, {0x10, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x1E},
    {0x00, 0x00, 0x0E, 0x10, 0x10, 0x10, 0x0E}, {0x01, 0x01, 0x0F, 0x11, 0x11, 0x11, 0x0F},
    {0x00, 0x00, 0x0E, 0x11, 0x1F, 0x10, 0x0E}, {0x06, 0x08, 0x1E, 0x08, 0x08, 0x08, 0x08},
    {0x00, 0x00, 0x0F, 0x11, 0x0F, 0x01, 0x0E}, {0x10, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x11},
    {0x04, 0x00, 0x0C, 0x04, 0x04, 0x04, 0x0E}, {0x02, 0x00, 0x06, 0x02, 0x02, 0x12, 0x0C},
    {0x10, 0x10, 0x12, 0x14, 0x18, 0x14, 0x12}, {0x0C, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E},
    {0x00, 0x00, 0x1A, 0x15, 0x15, 0x15, 0x15}, {0x00, 0x00, 0x1E, 0x11, 0x11, 0x11, 0x11},
    {0x00, 0x00, 0x0E, 0x11, 0x11, 0x11, 0x0E}, {0x00, 0x00, 0x1E, 0x11, 0x1E, 0x10, 0x10},
    {0x00, 0x00, 0x0F, 0x11, 0x0F, 0x01, 0x01}, {0x00, 0x00, 0x16, 0x18, 0x10, 0x10, 0x10},
    {0x00, 0x00, 0x0F, 0x10, 0x0E, 0x01, 0x1E}, {0x08, 0x08, 0x1E, 0x08, 0x08, 0x09, 0x06},
    {0x00, 0x00, 0x11, 0x11, 0x11, 0x11, 0x0F}, {0x00, 0x00, 0x11, 0x11, 0x11, 0x0A, 0x04},
    {0x00, 0x00, 0x11, 0x11, 0x15, 0x15, 0x0A}, {0x00, 0x00, 0x11, 0x0A, 0x04, 0x0A, 0x11},
    {0x00, 0x00, 0x11, 0x11, 0x0F, 0x01, 0x0E}, {0x00, 0x00, 0x1F, 0x02, 0x04, 0x08, 0x1F},
};

static const char *const vocab[] = {
    "river",  "stone",  "lantern", "copper",  "field",   "harbour", "quiet",  "ledger",  "winter",  "orchard",
    "signal", "thread", "window",  "paper",   "silver",  "meadow",  "engine", "valley",  "morning", "candle",
    "bridge", "letter", "garden",  "shadow",  "market",  "tower",   "circle", "pocket",  "summer",  "island",
    "number", "answer", "travel",  "season",  "corner",  "mirror",  "forest", "timber",  "vessel",  "anchor",
    "beaker", "cobble", "docket",  "ember",   "falcon",  "gravel",  "hearth", "indigo",  "jasper",  "kettle",
    "linden", "marble", "nickel",  "osprey",  "pebble",  "quartz",  "ripple", "saddle",  "thatch",  "urchin",
    "velvet", "willow", "yarrow",  "zephyr",  "alder",   "belfry",  "cipher", "drifter", "estuary", "fennel",
    "garnet", "hollow", "inlet",   "juniper", "kestrel", "lozenge", "marrow", "nectar",  "oakum",   "plinth",
};

static void put_px(rot_plane *p, int32_t x, int32_t y, uint8_t v) {
    if (x >= 0 && y >= 0 && (uint32_t)x < p->width && (uint32_t)y < p->height) {
        p->luma[(size_t)y * p->width + (size_t)x] = v;
    }
}

static void draw_glyph(rot_plane *p, int32_t x, int32_t y, char ch, uint32_t scale, uint8_t ink) {
    const uint8_t *rows = NULL;
    if (ch >= '0' && ch <= '9') {
        rows = glyph_digits[ch - '0'];
    } else if (ch >= 'a' && ch <= 'z') {
        rows = glyph_lower[ch - 'a'];
    } else if (ch >= 'A' && ch <= 'Z') {
        rows = glyph_lower[ch - 'A'];
    } else if (ch == '.') {
        for (uint32_t dy = 0; dy < scale; ++dy) {
            for (uint32_t dx = 0; dx < scale; ++dx) {
                put_px(p, x + (int32_t)(2U * scale + dx), y + (int32_t)(6U * scale + dy), ink);
            }
        }
        return;
    } else {
        return;
    }

    for (uint32_t r = 0; r < 7; ++r) {
        for (uint32_t c = 0; c < 5; ++c) {
            if (((rows[r] >> (4U - c)) & 1U) == 0) {
                continue;
            }
            for (uint32_t dy = 0; dy < scale; ++dy) {
                for (uint32_t dx = 0; dx < scale; ++dx) {
                    put_px(p, x + (int32_t)(c * scale + dx), y + (int32_t)(r * scale + dy), ink);
                }
            }
        }
    }
}

static void draw_text(rot_plane *p, int32_t x, int32_t y, const char *s, uint32_t scale, uint8_t ink) {
    int32_t adv = (int32_t)(6U * scale);
    for (size_t i = 0; s[i] != '\0'; ++i) {
        draw_glyph(p, x + (int32_t)i * adv, y, s[i], scale, ink);
    }
}

static void smooth_plane_3x3(rot_plane *p) {
    uint8_t *copy = malloc((size_t)p->width * p->height);
    assert(copy != NULL);
    memcpy(copy, p->luma, (size_t)p->width * p->height);
    for (uint32_t y = 1; y + 1U < p->height; ++y) {
        for (uint32_t x = 1; x + 1U < p->width; ++x) {
            uint32_t sum = 4U * copy[(size_t)y * p->width + x] + copy[(size_t)y * p->width + x - 1U] +
                           copy[(size_t)y * p->width + x + 1U] + copy[(size_t)(y - 1U) * p->width + x] +
                           copy[(size_t)(y + 1U) * p->width + x];
            p->luma[(size_t)y * p->width + x] = (uint8_t)(sum >> 3);
        }
    }
    free(copy);
}

static void draw_text_page(rot_plane *p, uint32_t seed) {
    memset(p->luma, 250, (size_t)p->width * p->height);
    uint32_t st = seed;
    size_t vcount = sizeof vocab / sizeof *vocab;
    uint32_t y = 16;
    uint32_t para = 1;

    while (y + 20U < p->height) {
        char head[64];
        const char *w1 = vocab[rng_next(&st) % vcount];
        const char *w2 = vocab[rng_next(&st) % vcount];
        snprintf(head, sizeof head, "%u %s %s", para++, w1, w2);
        draw_text(p, 20, (int32_t)y, head, 2, 32);
        y += 28;
        uint32_t lines = 3U + (rng_next(&st) % 5U);
        for (uint32_t l = 0; l < lines && y + 18U < p->height; ++l) {
            int32_t x = 20;
            while (x + 80 < (int32_t)p->width) {
                const char *w = vocab[rng_next(&st) % vcount];
                draw_text(p, x, (int32_t)y, w, 2, 58);
                x += (int32_t)((strlen(w) + 1U) * 12U);
            }
            y += 22;
        }
        y += 12;
    }
}

static void draw_disk(rot_plane *p, int32_t cx, int32_t cy, int32_t rad, uint8_t v) {
    for (int32_t dy = -rad; dy <= rad; ++dy) {
        for (int32_t dx = -rad; dx <= rad; ++dx) {
            if (dx * dx + dy * dy <= rad * rad) {
                put_px(p, cx + dx, cy + dy, v);
            }
        }
    }
}

static void draw_line(rot_plane *p, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t rad, uint8_t v) {
    int32_t dx = x1 - x0;
    int32_t dy = y1 - y0;
    int32_t steps = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
    if (steps == 0) {
        draw_disk(p, x0, y0, rad, v);
        return;
    }
    for (int32_t i = 0; i <= steps; ++i) {
        int32_t x = x0 + (int32_t)((int64_t)dx * i / steps);
        int32_t y = y0 + (int32_t)((int64_t)dy * i / steps);
        draw_disk(p, x, y, rad, v);
    }
}

static void draw_map_page(rot_plane *p, uint32_t seed) {
    uint32_t st = seed;
    for (uint32_t y = 0; y < p->height; ++y) {
        uint8_t *row = p->luma + (size_t)y * p->width;
        for (uint32_t x = 0; x < p->width; ++x) {
            double v = sin((double)x * 0.008 + (double)seed) * cos((double)y * 0.009) +
                       0.5 * sin(((double)x + (double)y) * 0.005);
            row[x] = v > 0.45 ? 198 : (v < -0.45 ? 215 : 240);
        }
    }

    uint32_t roads = (p->width * p->height) / 18000U + 20U;
    for (uint32_t r = 0; r < roads; ++r) {
        double x = (double)(rng_next(&st) % p->width);
        double y = (double)(rng_next(&st) % p->height);
        double ang = (double)(rng_next(&st) % 628U) * 0.01;
        int32_t rad = (r % 4U == 0) ? 3 : 2;
        for (int s = 0; s < 10; ++s) {
            ang += ((double)(rng_next(&st) % 100U) - 50.0) * 0.012;
            double nx = x + cos(ang) * 65.0;
            double ny = y + sin(ang) * 65.0;
            draw_line(p, (int32_t)x, (int32_t)y, (int32_t)nx, (int32_t)ny, rad + 1, 145);
            draw_line(p, (int32_t)x, (int32_t)y, (int32_t)nx, (int32_t)ny, rad, rad == 3 ? 230 : 255);
            x = nx;
            y = ny;
        }
    }

    size_t vcount = sizeof vocab / sizeof *vocab;
    uint32_t labels = (p->width * p->height) / 22000U + 12U;
    for (uint32_t i = 0; i < labels; ++i) {
        int32_t lx = (int32_t)(rng_next(&st) % (p->width > 90U ? p->width - 90U : 1U));
        int32_t ly = (int32_t)(rng_next(&st) % (p->height > 20U ? p->height - 20U : 1U));
        draw_text(p, lx, ly, vocab[rng_next(&st) % vcount], 2, 60);
    }
}

static void draw_table_page(rot_plane *p) {
    memset(p->luma, 250, (size_t)p->width * p->height);
    uint32_t row_id = 0;
    for (uint32_t y = 6; y + 22U < p->height; y += 28U) {
        memset(p->luma + (size_t)(y - 4U) * p->width, 195, p->width);
        char num[32];
        snprintf(num, sizeof num, "item %04u", row_id++);
        draw_text(p, 20, (int32_t)y, num, 2, 42);
        if (p->width > 240U) {
            draw_text(p, 180, (int32_t)y, "ready", 2, 42);
        }
        if (p->width > 380U) {
            draw_text(p, 300, (int32_t)y, "12.00", 2, 42);
        }
    }
}

static void crop_plane(const rot_plane *src, uint32_t ox, uint32_t oy, rot_plane *dst) {
    assert(ox + dst->width <= src->width);
    assert(oy + dst->height <= src->height);
    for (uint32_t y = 0; y < dst->height; ++y) {
        memcpy(dst->luma + (size_t)y * dst->width, src->luma + (size_t)(oy + y) * src->width + ox, dst->width);
    }
}

static void draw_chrome(rot_plane *view) {
    uint32_t hdr_h = view->height < 64U ? view->height / 4U : 48U;
    for (uint32_t y = 0; y < hdr_h; ++y) {
        memset(view->luma + (size_t)y * view->width, 40, view->width);
    }
    draw_text(view, 16, 14, "fixed header bar", 2, 235);
    if (view->width >= 100U && view->height >= 100U) {
        uint32_t bx = view->width - 80U;
        uint32_t by = view->height - 64U;
        for (uint32_t y = by; y < by + 44U; ++y) {
            memset(view->luma + (size_t)y * view->width + bx, 70, 64U);
        }
        draw_text(view, (int32_t)(bx + 10U), (int32_t)(by + 14U), "top", 2, 245);
    }
}

static void test_flat_lines_and_tiny_planes(void) {
    rot_anchor_list list = {0};
    assert(rot_anchors_find(NULL, NULL, &list) == ROT_ERR_INVALID_ARG);
    rot_anchor_index *idx = NULL;
    assert(rot_anchor_index_open(64, &idx) == ROT_ERR_INVALID_ARG);
    assert(idx == NULL);
    assert(rot_anchor_index_open(8192, NULL) == ROT_ERR_INVALID_ARG);

    /* Planes below the 24x17 footprint return zero anchors cleanly. */
    const uint32_t tiny[][2] = {{1, 1}, {23, 17}, {24, 16}, {24, 17}};
    for (size_t i = 0; i < sizeof tiny / sizeof *tiny; ++i) {
        rot_plane tp = {0};
        assert(rot_plane_alloc(tiny[i][0], tiny[i][1], &tp) == ROT_OK);
        uint32_t st = 10U + (uint32_t)i;
        for (size_t k = 0; k < (size_t)tp.width * tp.height; ++k) {
            tp.luma[k] = (uint8_t)(rng_next(&st) & 0xFFU);
        }
        assert(rot_anchors_find(&tp, NULL, &list) == ROT_OK);
        if (i < 3U) {
            assert(list.count == 0);
        }
        rot_plane_free(&tp);
    }

    /* Flat, gentle gradient, horizontal lines, vertical lines and 2px dotted lines yield zero anchors. */
    rot_plane p = {0};
    assert(rot_plane_alloc(300, 200, &p) == ROT_OK);
    memset(p.luma, 220, (size_t)300 * 200);
    assert(rot_anchors_find(&p, NULL, &list) == ROT_OK && list.count == 0);

    for (uint32_t y = 0; y < p.height; ++y) {
        for (uint32_t x = 0; x < p.width; ++x) {
            p.luma[(size_t)y * p.width + x] = (uint8_t)(120U + (x / 100U) + (y / 100U));
        }
    }
    assert(rot_anchors_find(&p, NULL, &list) == ROT_OK && list.count == 0);

    memset(p.luma, 245, (size_t)300 * 200);
    for (uint32_t y = 20; y < 180; y += 20) {
        memset(p.luma + (size_t)y * 300, 60, 300);
    }
    assert(rot_anchors_find(&p, NULL, &list) == ROT_OK && list.count == 0);

    memset(p.luma, 245, (size_t)300 * 200);
    for (uint32_t y = 0; y < 200; ++y) {
        for (uint32_t x = 30; x < 280; x += 40) {
            p.luma[(size_t)y * 300 + x] = 50;
        }
    }
    assert(rot_anchors_find(&p, NULL, &list) == ROT_OK && list.count == 0);

    memset(p.luma, 245, (size_t)300 * 200);
    for (uint32_t y = 20; y < 180; y += 20) {
        for (uint32_t x = 0; x < 300; x += 2) {
            p.luma[(size_t)y * 300 + x] = 60;
        }
    }
    assert(rot_anchors_find(&p, NULL, &list) == ROT_OK && list.count == 0);

    rot_plane_free(&p);
    rot_anchors_free(&list);
    rot_anchors_free(NULL);
    rot_anchor_index_close(NULL);
}

static void test_sparse_and_40x40(void) {
    rot_anchor_list list = {0};

    /* Sparse view: one short line of text (crisp and antialiased) gives at least 10 anchors. */
    rot_plane sparse = {0};
    assert(rot_plane_alloc(900, 800, &sparse) == ROT_OK);
    memset(sparse.luma, 250, (size_t)900 * 800);
    draw_text(&sparse, 120, 240, "short line", 2, 40);
    assert(rot_anchors_find(&sparse, NULL, &list) == ROT_OK);
    assert(list.count >= 10U);
    size_t crisp_count = list.count;
    smooth_plane_3x3(&sparse);
    assert(rot_anchors_find(&sparse, NULL, &list) == ROT_OK);
    assert(list.count >= 10U);
    printf("sparse_line anchors: crisp=%zu smooth=%zu\n", crisp_count, list.count);
    rot_plane_free(&sparse);

    /* 40x40 views locate accurately. */
    rot_plane big = {0};
    rot_plane s1 = {0};
    rot_plane s2 = {0};
    assert(rot_plane_alloc(80, 80, &big) == ROT_OK);
    assert(rot_plane_alloc(40, 40, &s1) == ROT_OK);
    assert(rot_plane_alloc(40, 40, &s2) == ROT_OK);
    uint32_t st = 55;
    for (size_t i = 0; i < (size_t)80 * 80; ++i) {
        big.luma[i] = (uint8_t)(rng_next(&st) & 0xFFU);
    }
    crop_plane(&big, 10, 10, &s1);
    crop_plane(&big, 18, 22, &s2);

    rot_anchor_index *idx = NULL;
    assert(rot_anchor_index_open(65536, &idx) == ROT_OK);
    assert(rot_anchors_find(&s1, NULL, &list) == ROT_OK);
    assert(list.count >= 10U);
    assert(rot_anchor_index_add(idx, &list, 1, 10, 10) == ROT_OK);
    assert(rot_anchors_find(&s2, NULL, &list) == ROT_OK);
    rot_offset hits[4] = {0};
    size_t n = rot_anchor_index_locate(idx, &list, hits, 4);
    printf("small_40x40: anchors=%zu hits=%zu top=(%d,%d,v=%u)\n", list.count, n, n ? hits[0].x : 0, n ? hits[0].y : 0,
           n ? hits[0].votes : 0U);
    assert(n >= 1 && hits[0].part == 1 && hits[0].x == 18 && hits[0].y == 22 && hits[0].votes >= 3U);

    rot_anchor_index_close(idx);
    rot_anchors_free(&list);
    rot_plane_free(&big);
    rot_plane_free(&s1);
    rot_plane_free(&s2);
}

static void test_directions_and_masks(void) {
    rot_plane map = {0};
    assert(rot_plane_alloc(2200, 2000, &map) == ROT_OK);
    draw_map_page(&map, 17);

    rot_plane va = {0};
    rot_plane vb = {0};
    assert(rot_plane_alloc(900, 800, &va) == ROT_OK);
    assert(rot_plane_alloc(900, 800, &vb) == ROT_OK);
    rot_anchor_list la = {0};
    rot_anchor_list lb = {0};
    rot_anchor_index *idx = NULL;
    assert(rot_anchor_index_open(1024U * 1024U, &idx) == ROT_OK);

    crop_plane(&map, 400, 400, &va);
    assert(rot_anchors_find(&va, NULL, &la) == ROT_OK && la.count >= 500U);
    assert(rot_anchor_index_add(idx, &la, 0, -400, -400) == ROT_OK);

    /* Adding the same view twice at the same place must not double its votes. */
    rot_offset first[4] = {0};
    assert(rot_anchor_index_locate(idx, &la, first, 4) >= 1);
    assert(first[0].x == -400 && first[0].y == -400);
    uint32_t votes_before = first[0].votes;
    assert(rot_anchor_index_add(idx, &la, 0, -400, -400) == ROT_OK);
    rot_offset second[4] = {0};
    assert(rot_anchor_index_locate(idx, &la, second, 4) >= 1);
    assert(second[0].votes == votes_before);

    /* Vertical, horizontal and diagonal offsets down to 12% overlap. */
    const int32_t shifts[][2] = {
        {0, 704}, {0, -390}, {792, 0}, {-390, 0}, {580, 515}, {-380, -350},
    };
    for (size_t i = 0; i < sizeof shifts / sizeof *shifts; ++i) {
        uint32_t tx = (uint32_t)(400 + shifts[i][0]);
        uint32_t ty = (uint32_t)(400 + shifts[i][1]);
        crop_plane(&map, tx, ty, &vb);
        assert(rot_anchors_find(&vb, NULL, &lb) == ROT_OK);
        rot_offset hits[4] = {0};
        size_t nh = rot_anchor_index_locate(idx, &lb, hits, 4);
        assert(nh >= 1 && hits[0].part == 0);
        assert(hits[0].x == -400 + shifts[i][0] && hits[0].y == -400 + shifts[i][1]);
        assert(hits[0].votes >= 10U);
    }

    /* Masked area: zero anchors touch any masked pixel, and masked corruption still locates. */
    uint8_t *mask = calloc((size_t)900 * 800, 1);
    assert(mask != NULL);
    crop_plane(&map, 400, 620, &vb);
    for (uint32_t y = 100; y < 300; ++y) {
        for (uint32_t x = 150; x < 450; ++x) {
            vb.luma[(size_t)y * 900 + x] = (uint8_t)((x * 13U + y * 7U) & 0xFFU);
            mask[(size_t)y * 900 + x] = 1;
        }
    }
    assert(rot_anchors_find(&vb, mask, &lb) == ROT_OK);
    for (size_t i = 0; i < lb.count; ++i) {
        for (uint32_t dy = 0; dy < 17; ++dy) {
            for (uint32_t dx = 0; dx < 24; ++dx) {
                assert(mask[(size_t)(lb.items[i].y + dy) * 900 + (lb.items[i].x + dx)] == 0);
            }
        }
    }
    rot_offset mh[4] = {0};
    assert(rot_anchor_index_locate(idx, &lb, mh, 4) >= 1 && mh[0].x == -400 && mh[0].y == -180);

    /* Single edge-pixel mask suppresses the specific anchor touching that pixel. */
    assert(la.count > 0);
    memset(mask, 0, (size_t)900 * 800);
    uint32_t ex = la.items[0].x + 23U;
    uint32_t ey = la.items[0].y + 16U;
    mask[(size_t)ey * 900 + ex] = 1;
    assert(rot_anchors_find(&va, mask, &lb) == ROT_OK);
    for (size_t i = 0; i < lb.count; ++i) {
        assert(!(lb.items[i].x == la.items[0].x && lb.items[i].y == la.items[0].y));
    }
    free(mask);

    rot_anchor_index_close(idx);
    rot_anchors_free(&la);
    rot_anchors_free(&lb);
    rot_plane_free(&va);
    rot_plane_free(&vb);
    rot_plane_free(&map);
}

static void test_fixed_chrome_and_text_2d(void) {
    rot_plane doc = {0};
    assert(rot_plane_alloc(1800, 2000, &doc) == ROT_OK);
    draw_text_page(&doc, 31);

    rot_plane va = {0};
    rot_plane vb = {0};
    assert(rot_plane_alloc(900, 800, &va) == ROT_OK);
    assert(rot_plane_alloc(900, 800, &vb) == ROT_OK);
    rot_anchor_list la = {0};
    rot_anchor_list lb = {0};
    rot_anchor_index *idx = NULL;
    assert(rot_anchor_index_open(1024U * 1024U, &idx) == ROT_OK);

    /* Horizontal and diagonal 12% overlap on text. */
    crop_plane(&doc, 0, 0, &va);
    assert(rot_anchors_find(&va, NULL, &la) == ROT_OK);
    assert(rot_anchor_index_add(idx, &la, 0, 0, 0) == ROT_OK);

    const uint32_t text_shifts[][2] = {{792, 0}, {580, 515}, {0, 704}};
    for (size_t i = 0; i < sizeof text_shifts / sizeof *text_shifts; ++i) {
        crop_plane(&doc, text_shifts[i][0], text_shifts[i][1], &vb);
        assert(rot_anchors_find(&vb, NULL, &lb) == ROT_OK);
        rot_offset h[2] = {0};
        assert(rot_anchor_index_locate(idx, &lb, h, 2) >= 1);
        assert(h[0].x == (int32_t)text_shifts[i][0] && h[0].y == (int32_t)text_shifts[i][1]);
    }
    rot_anchor_index_close(idx);

    /* Fixed header and floating button in both views: scroll offset #1, fixed chrome (0,0) rival #2. */
    crop_plane(&doc, 0, 0, &va);
    crop_plane(&doc, 0, 320, &vb);
    draw_chrome(&va);
    draw_chrome(&vb);
    assert(rot_anchor_index_open(1024U * 1024U, &idx) == ROT_OK);
    assert(rot_anchors_find(&va, NULL, &la) == ROT_OK);
    assert(rot_anchor_index_add(idx, &la, 0, 0, 0) == ROT_OK);
    assert(rot_anchors_find(&vb, NULL, &lb) == ROT_OK);

    rot_offset ch[4] = {0};
    size_t nc = rot_anchor_index_locate(idx, &lb, ch, 4);
    printf("fixed_chrome: #0=(%d,%d,v=%u) #1=(%d,%d,v=%u) #2=(%d,%d,v=%u)\n", ch[0].x, ch[0].y, ch[0].votes,
           nc > 1 ? ch[1].x : 0, nc > 1 ? ch[1].y : 0, nc > 1 ? ch[1].votes : 0, nc > 2 ? ch[2].x : 0,
           nc > 2 ? ch[2].y : 0, nc > 2 ? ch[2].votes : 0);
    assert(nc >= 2 && ch[0].x == 0 && ch[0].y == 320);
    assert(ch[1].x == 0 && ch[1].y == 0 && ch[0].votes > ch[1].votes * 10U);

    rot_anchor_index_close(idx);
    rot_anchors_free(&la);
    rot_anchors_free(&lb);
    rot_plane_free(&va);
    rot_plane_free(&vb);
    rot_plane_free(&doc);
}

static void test_unrelated_margin(void) {
    rot_plane doc_a = {0};
    rot_plane doc_b = {0};
    assert(rot_plane_alloc(900, 9000, &doc_a) == ROT_OK);
    assert(rot_plane_alloc(900, 9000, &doc_b) == ROT_OK);
    draw_text_page(&doc_a, 101);
    draw_text_page(&doc_b, 909);

    rot_plane va = {0};
    rot_plane vb = {0};
    assert(rot_plane_alloc(900, 800, &va) == ROT_OK);
    assert(rot_plane_alloc(900, 800, &vb) == ROT_OK);
    rot_anchor_list la = {0};
    rot_anchor_list lb = {0};

    uint32_t st = 777;
    uint32_t true_min = UINT32_MAX;
    uint32_t true_min_12pct = UINT32_MAX;
    uint32_t false_max = 0;

    for (int i = 0; i < 10; ++i) {
        uint32_t ya = (uint32_t)i * 800U;
        crop_plane(&doc_a, 0, ya, &va);
        assert(rot_anchors_find(&va, NULL, &la) == ROT_OK && la.count >= 500U);

        rot_anchor_index *idx = NULL;
        assert(rot_anchor_index_open(512U * 1024U, &idx) == ROT_OK);
        assert(rot_anchor_index_add(idx, &la, 0, 0, (int32_t)ya) == ROT_OK);

        crop_plane(&doc_a, 0, ya + 400U, &vb);
        assert(rot_anchors_find(&vb, NULL, &lb) == ROT_OK);
        rot_offset hit = {0};
        assert(rot_anchor_index_locate(idx, &lb, &hit, 1) == 1);
        assert(hit.x == 0 && hit.y == (int32_t)(ya + 400U));
        if (hit.votes < true_min) {
            true_min = hit.votes;
        }

        crop_plane(&doc_a, 0, ya + 704U, &vb);
        assert(rot_anchors_find(&vb, NULL, &lb) == ROT_OK);
        assert(rot_anchor_index_locate(idx, &lb, &hit, 1) == 1);
        assert(hit.x == 0 && hit.y == (int32_t)(ya + 704U));
        if (hit.votes < true_min_12pct) {
            true_min_12pct = hit.votes;
        }

        for (int j = 0; j < 20; ++j) {
            uint32_t yb = rng_next(&st) % (doc_b.height - 800U);
            crop_plane(&doc_b, 0, yb, &vb);
            assert(rot_anchors_find(&vb, NULL, &lb) == ROT_OK);
            rot_offset fhit = {0};
            if (rot_anchor_index_locate(idx, &lb, &fhit, 1) == 1 && fhit.votes > false_max) {
                false_max = fhit.votes;
            }
        }
        rot_anchor_index_close(idx);
    }

    printf("unrelated_margin (200 pairs): true_50pct_min=%u true_12pct_min=%u false_max=%u\n", true_min, true_min_12pct,
           false_max);
    assert(false_max * 2U < true_min_12pct);
    assert(false_max * 10U < true_min);

    rot_anchors_free(&la);
    rot_anchors_free(&lb);
    rot_plane_free(&va);
    rot_plane_free(&vb);
    rot_plane_free(&doc_a);
    rot_plane_free(&doc_b);
}

static void test_table_random_shifts(void) {
    rot_plane tab = {0};
    assert(rot_plane_alloc(480, 6000, &tab) == ROT_OK);
    draw_table_page(&tab);

    rot_plane va = {0};
    rot_plane vb = {0};
    assert(rot_plane_alloc(480, 560, &va) == ROT_OK);
    assert(rot_plane_alloc(480, 560, &vb) == ROT_OK);
    rot_anchor_list la = {0};
    rot_anchor_list lb = {0};

    rot_anchor_index *idx = NULL;
    assert(rot_anchor_index_open(1024U * 1024U, &idx) == ROT_OK);
    for (uint32_t y = 0; y + 560U <= tab.height; y += 280U) {
        crop_plane(&tab, 0, y, &va);
        assert(rot_anchors_find(&va, NULL, &la) == ROT_OK);
        assert(rot_anchor_index_add(idx, &la, 0, 0, (int32_t)y) == ROT_OK);
    }

    uint32_t st = 2026;
    uint32_t ok = 0;
    uint32_t min_votes = UINT32_MAX;
    uint32_t max_rival = 0;
    for (int i = 0; i < 100; ++i) {
        uint32_t y = rng_next(&st) % (tab.height - 560U);
        crop_plane(&tab, 0, y, &vb);
        assert(rot_anchors_find(&vb, NULL, &lb) == ROT_OK);
        rot_offset hits[2] = {0};
        size_t n = rot_anchor_index_locate(idx, &lb, hits, 2);
        if (n >= 1 && hits[0].part == 0 && hits[0].x == 0 && hits[0].y == (int32_t)y) {
            ok++;
            if (hits[0].votes < min_votes) {
                min_votes = hits[0].votes;
            }
            if (n >= 2 && hits[1].votes > max_rival) {
                max_rival = hits[1].votes;
            }
        }
    }
    printf("table_random_shifts: %u/100 correct (min_true_votes=%u max_rival_votes=%u)\n", ok, min_votes, max_rival);
    assert(ok >= 95U);

    rot_anchor_index_close(idx);
    rot_anchors_free(&la);
    rot_anchors_free(&lb);
    rot_plane_free(&va);
    rot_plane_free(&vb);
    rot_plane_free(&tab);
}

static void test_halving_and_200mp(void) {
    /* Small index forced to halve multiple times still locates early and late views. */
    rot_anchor_index *small = NULL;
    assert(rot_anchor_index_open(16384, &small) == ROT_OK);
    rot_plane p = {0};
    assert(rot_plane_alloc(900, 800, &p) == ROT_OK);
    rot_anchor_list list = {0};
    for (int i = 0; i < 6; ++i) {
        draw_text_page(&p, 500U + (uint32_t)i);
        assert(rot_anchors_find(&p, NULL, &list) == ROT_OK);
        assert(rot_anchor_index_add(small, &list, 0, 0, i * 800) == ROT_OK);
    }
    draw_text_page(&p, 500U);
    assert(rot_anchors_find(&p, NULL, &list) == ROT_OK);
    rot_offset hit = {0};
    assert(rot_anchor_index_locate(small, &list, &hit, 1) == 1);
    assert(hit.part == 0 && hit.x == 0 && hit.y == 0 && hit.votes >= 5U);
    rot_anchor_index_close(small);
    rot_plane_free(&p);

    /* 200 megapixel page (100 distinct 2000x1000 tiles) in an 8 MB index still locates views. */
    rot_anchor_index *big = NULL;
    assert(rot_anchor_index_open(8U * 1024U * 1024U, &big) == ROT_OK);
    rot_plane tile = {0};
    assert(rot_plane_alloc(2000, 1000, &tile) == ROT_OK);
    for (uint32_t i = 0; i < 100; ++i) {
        draw_text_page(&tile, 1000U + i);
        assert(rot_anchors_find(&tile, NULL, &list) == ROT_OK);
        assert(rot_anchor_index_add(big, &list, 0, 0, (int32_t)(i * 1000U)) == ROT_OK);
    }
    const uint32_t probe_tiles[] = {0, 49, 99};
    rot_plane sub = {0};
    assert(rot_plane_alloc(900, 800, &sub) == ROT_OK);
    for (size_t k = 0; k < sizeof probe_tiles / sizeof *probe_tiles; ++k) {
        uint32_t t = probe_tiles[k];
        draw_text_page(&tile, 1000U + t);
        crop_plane(&tile, 350, 100, &sub);
        assert(rot_anchors_find(&sub, NULL, &list) == ROT_OK);
        rot_offset h[2] = {0};
        size_t n = rot_anchor_index_locate(big, &list, h, 2);
        assert(n >= 1 && h[0].part == 0 && h[0].x == 350 && h[0].y == (int32_t)(t * 1000U + 100U));
        assert(h[0].votes >= 20U);
        if (k == 0) {
            printf("page_200mp_8mb: tile0_votes=%u rival=%u\n", h[0].votes, n >= 2 ? h[1].votes : 0U);
        }
    }
    rot_plane_free(&sub);
    rot_plane_free(&tile);
    rot_anchor_index_close(big);
    rot_anchors_free(&list);
}

static void test_join_and_multiparts(void) {
    rot_plane doc = {0};
    assert(rot_plane_alloc(900, 2000, &doc) == ROT_OK);
    draw_text_page(&doc, 888);

    rot_plane v0 = {0};
    rot_plane v1 = {0};
    rot_plane v2 = {0};
    assert(rot_plane_alloc(900, 800, &v0) == ROT_OK);
    assert(rot_plane_alloc(900, 800, &v1) == ROT_OK);
    assert(rot_plane_alloc(900, 800, &v2) == ROT_OK);
    crop_plane(&doc, 0, 0, &v0);
    crop_plane(&doc, 0, 500, &v1);
    crop_plane(&doc, 0, 1100, &v2);

    rot_anchor_list list = {0};
    rot_anchor_list l2 = {0};
    rot_anchor_index *jidx = NULL;
    assert(rot_anchor_index_open(512U * 1024U, &jidx) == ROT_OK);
    assert(rot_anchors_find(&v0, NULL, &list) == ROT_OK);
    assert(rot_anchor_index_add(jidx, &list, 1, 0, 0) == ROT_OK);
    assert(rot_anchors_find(&v1, NULL, &list) == ROT_OK);
    assert(rot_anchor_index_add(jidx, &list, 1, 0, 500) == ROT_OK);
    assert(rot_anchor_index_add(jidx, &list, 2, 0, 0) == ROT_OK);
    assert(rot_anchors_find(&v2, NULL, &l2) == ROT_OK);
    assert(rot_anchor_index_add(jidx, &l2, 2, 0, 600) == ROT_OK);

    /* Querying v1 before join returns distinct offsets in both part 1 and part 2. */
    rot_offset dual[4] = {0};
    assert(rot_anchor_index_locate(jidx, &list, dual, 4) >= 2);
    assert((dual[0].part == 1 && dual[1].part == 2) || (dual[0].part == 2 && dual[1].part == 1));
    uint32_t single_votes = dual[0].votes;

    /* Overflow guard on add. */
    assert(rot_anchor_index_add(jidx, &list, 1, INT32_MAX, 0) == ROT_ERR_OVERFLOW);

    /* Join part 2 into part 1 shifted by (0, 500): deduplicates overlapping v1. */
    rot_anchor_index_join(jidx, 2, 1, 0, 500);
    rot_anchor_index_join(jidx, 99, 1, 0, 0);

    rot_offset after[4] = {0};
    assert(rot_anchor_index_locate(jidx, &l2, after, 4) >= 1);
    assert(after[0].part == 1 && after[0].x == 0 && after[0].y == 1100);
    assert(rot_anchor_index_locate(jidx, &list, after, 4) >= 1);
    assert(after[0].part == 1 && after[0].x == 0 && after[0].y == 500 && after[0].votes == single_votes);

    /* Self-shift part 1 by (+10, -20) and rename into a brand new part 7. */
    rot_anchor_index_join(jidx, 1, 1, 10, -20);
    assert(rot_anchor_index_locate(jidx, &l2, after, 4) >= 1);
    assert(after[0].part == 1 && after[0].x == 10 && after[0].y == 1080);
    rot_anchor_index_join(jidx, 1, 7, -10, 20);
    assert(rot_anchor_index_locate(jidx, &l2, after, 4) >= 1);
    assert(after[0].part == 7 && after[0].x == 0 && after[0].y == 1100);

    /* Distinct-offset suppression: nearby offsets < 4 px in the same part are suppressed. */
    rot_anchor_index_close(jidx);
    assert(rot_anchor_index_open(65536, &jidx) == ROT_OK);
    rot_anchor synth[3] = {
        {.key = 1001, .x = 10, .y = 10},
        {.key = 1002, .x = 20, .y = 20},
        {.key = 1003, .x = 30, .y = 30},
    };
    rot_anchor_list sl = {.items = synth, .count = 3, .capacity = 3};
    assert(rot_anchor_index_add(jidx, &sl, 0, 100, 100) == ROT_OK);
    rot_anchor_list sl2 = {.items = synth, .count = 2, .capacity = 2};
    assert(rot_anchor_index_add(jidx, &sl2, 0, 102, 101) == ROT_OK);
    assert(rot_anchor_index_add(jidx, &sl2, 0, 104, 100) == ROT_OK);
    rot_offset dhits[4] = {0};
    size_t dn = rot_anchor_index_locate(jidx, &sl, dhits, 4);
    assert(dn == 2 && dhits[0].x == 100 && dhits[0].votes == 3 && dhits[1].x == 104 && dhits[1].votes == 2);

    rot_anchor_index_close(jidx);
    rot_anchors_free(&l2);
    rot_anchors_free(&list);
    rot_plane_free(&v0);
    rot_plane_free(&v1);
    rot_plane_free(&v2);
    rot_plane_free(&doc);
}

static void assert_anchor_lists_equal(const rot_anchor_list *a, const rot_anchor_list *b) {
    assert(a->count == b->count);
    for (size_t i = 0; i < a->count; ++i) {
        assert(a->items[i].key == b->items[i].key);
        assert(a->items[i].x == b->items[i].x);
        assert(a->items[i].y == b->items[i].y);
    }
}

static void test_scalar_avx2_parity(void) {
    const uint32_t widths[] = {24, 31, 32, 33, 47, 48, 63, 64, 129, 420};
    const uint32_t masks[] = {0U, 0x1U, 0x7U, 0xFFU};
    rot_anchor_list fast = {0};
    rot_anchor_list scalar = {0};

    for (size_t wi = 0; wi < sizeof widths / sizeof *widths; ++wi) {
        uint32_t w = widths[wi];
        uint32_t h = 40U + (uint32_t)wi * 7U;
        rot_plane p = {0};
        assert(rot_plane_alloc(w, h, &p) == ROT_OK);
        uint32_t st = 900U + (uint32_t)wi;
        for (size_t i = 0; i < (size_t)w * h; ++i) {
            p.luma[i] = (uint8_t)(rng_next(&st) & 0xFFU);
        }
        uint8_t *mask = calloc((size_t)w * h, 1);
        assert(mask != NULL);
        if (w >= 40U) {
            for (uint32_t y = 8; y < 24; ++y) {
                memset(mask + (size_t)y * w + 10U, 1, 12U);
            }
        }
        for (size_t mi = 0; mi < sizeof masks / sizeof *masks; ++mi) {
            assert(rot_anchors_find_level(&p, NULL, masks[mi], &fast) == ROT_OK);
            assert(rot_anchors_find_level_scalar(&p, NULL, masks[mi], &scalar) == ROT_OK);
            assert_anchor_lists_equal(&fast, &scalar);

            assert(rot_anchors_find_level(&p, mask, masks[mi], &fast) == ROT_OK);
            assert(rot_anchors_find_level_scalar(&p, mask, masks[mi], &scalar) == ROT_OK);
            assert_anchor_lists_equal(&fast, &scalar);
        }
        free(mask);
        rot_plane_free(&p);
    }
    rot_anchors_free(&fast);
    rot_anchors_free(&scalar);
}

static void test_probe_before_halve(void) {
    /* Discover exact max_load for a 1024-byte index, then verify non-growing inserts never halve. */
    rot_anchor_index *probe = NULL;
    assert(rot_anchor_index_open(1024, &probe) == ROT_OK);
    size_t max_load = 0;
    for (uint64_t k = 1; k < 200; ++k) {
        rot_anchor item = {.key = k, .x = (uint32_t)k, .y = 0};
        rot_anchor_list one = {.items = &item, .count = 1, .capacity = 1};
        assert(rot_anchor_index_add(probe, &one, 1, 0, 0) == ROT_OK);
        if (rot_anchor_index_level(probe) > 0) {
            break;
        }
        max_load++;
    }
    rot_anchor_index_close(probe);
    assert(max_load >= 10U && max_load < 100U);

    rot_anchor_index *idx = NULL;
    assert(rot_anchor_index_open(1024, &idx) == ROT_OK);
    /* Place 4 copies of key 999999 plus (max_load - 4) unique keys so count == max_load at level 0. */
    for (uint32_t i = 0; i < 4U; ++i) {
        rot_anchor sat = {.key = 999999U, .x = i * 10U, .y = 0};
        rot_anchor_list one = {.items = &sat, .count = 1, .capacity = 1};
        assert(rot_anchor_index_add(idx, &one, 1, 0, 0) == ROT_OK);
    }
    for (size_t i = 0; i < max_load - 4U; ++i) {
        rot_anchor u = {.key = 1000U + (uint64_t)i, .x = (uint32_t)i, .y = 1};
        rot_anchor_list one = {.items = &u, .count = 1, .capacity = 1};
        assert(rot_anchor_index_add(idx, &one, 1, 0, 0) == ROT_OK);
    }
    assert(rot_anchor_index_level(idx) == 0U);

    /* Duplicate insertion at count == max_load must not halve. */
    rot_anchor dup = {.key = 1000U, .x = 0, .y = 1};
    rot_anchor_list dup_l = {.items = &dup, .count = 1, .capacity = 1};
    assert(rot_anchor_index_add(idx, &dup_l, 1, 0, 0) == ROT_OK);
    assert(rot_anchor_index_level(idx) == 0U);

    /* 5th placement of key 999999 saturates and shrinks count by 3 without halving. */
    rot_anchor sat5 = {.key = 999999U, .x = 40U, .y = 0};
    rot_anchor_list sat5_l = {.items = &sat5, .count = 1, .capacity = 1};
    assert(rot_anchor_index_add(idx, &sat5_l, 1, 0, 0) == ROT_OK);
    assert(rot_anchor_index_level(idx) == 0U);

    /* Refill the 3 freed slots back to max_load; inserting a 6th already-saturated key must not halve. */
    for (size_t i = 0; i < 3U; ++i) {
        rot_anchor refill = {.key = 5000U + (uint64_t)i, .x = (uint32_t)i, .y = 2};
        rot_anchor_list one = {.items = &refill, .count = 1, .capacity = 1};
        assert(rot_anchor_index_add(idx, &one, 1, 0, 0) == ROT_OK);
    }
    assert(rot_anchor_index_level(idx) == 0U);
    rot_anchor sat6 = {.key = 999999U, .x = 50U, .y = 0};
    rot_anchor_list sat6_l = {.items = &sat6, .count = 1, .capacity = 1};
    assert(rot_anchor_index_add(idx, &sat6_l, 1, 0, 0) == ROT_OK);
    assert(rot_anchor_index_level(idx) == 0U);

    /* One more truly new unique key now exceeds max_load and triggers level 1. */
    rot_anchor trigger = {.key = 777777U, .x = 0, .y = 3};
    rot_anchor_list trig_l = {.items = &trigger, .count = 1, .capacity = 1};
    assert(rot_anchor_index_add(idx, &trig_l, 1, 0, 0) == ROT_OK);
    assert(rot_anchor_index_level(idx) >= 1U);
    assert(rot_anchor_index_level_mask(idx) == ((UINT32_C(1) << rot_anchor_index_level(idx)) - 1U));

    rot_anchor_index_close(idx);
}

static void test_add_atomicity_and_part_cap(void) {
    rot_anchor_index *idx = NULL;
    assert(rot_anchor_index_open(511, &idx) == ROT_ERR_INVALID_ARG);
    assert(rot_anchor_index_open(512, &idx) == ROT_OK);

    rot_anchor items[3] = {
        {.key = 101, .x = 10, .y = 0},
        {.key = 102, .x = 20, .y = 0},
        {.key = 103, .x = 100, .y = 0},
    };
    rot_anchor_list list = {.items = items, .count = 3, .capacity = 3};
    for (uint32_t part = 100; part < 120; ++part) {
        assert(rot_anchor_index_add(idx, &list, part, INT32_MAX - 50, 0) == ROT_ERR_OVERFLOW);
    }

    /* Neither earlier valid items nor part slots were leaked by failed adds. */
    rot_anchor_list prefix = {.items = items, .count = 2, .capacity = 2};
    rot_offset hit = {0};
    size_t cnt = 99;
    assert(rot_anchor_index_locate_min(idx, &prefix, 1U, &hit, 1, &cnt) == ROT_OK && cnt == 0U);

    for (uint32_t part = 1; part <= 16U; ++part) {
        rot_anchor single = {.key = 200U + part, .x = 1, .y = 1};
        rot_anchor_list sl = {.items = &single, .count = 1, .capacity = 1};
        assert(rot_anchor_index_add(idx, &sl, part, 0, 0) == ROT_OK);
    }
    rot_anchor extra = {.key = 999, .x = 1, .y = 1};
    rot_anchor_list extra_l = {.items = &extra, .count = 1, .capacity = 1};
    assert(rot_anchor_index_add(idx, &extra_l, 17U, 0, 0) == ROT_ERR_NO_MEMORY);

    rot_anchor_index_close(idx);
}

static void test_find_level_exact_equivalence(void) {
    rot_anchor_index *idx = NULL;
    assert(rot_anchor_index_open(16384, &idx) == ROT_OK);
    rot_plane page = {0};
    assert(rot_plane_alloc(900, 800, &page) == ROT_OK);
    rot_anchor_list list = {0};

    for (uint32_t i = 0; i < 4; ++i) {
        draw_text_page(&page, 1200U + i);
        assert(rot_anchors_find(&page, NULL, &list) == ROT_OK);
        assert(rot_anchor_index_add(idx, &list, 1, 0, (int32_t)(i * 800U)) == ROT_OK);
    }
    uint32_t lvl = rot_anchor_index_level(idx);
    uint32_t lmask = rot_anchor_index_level_mask(idx);
    assert(lvl >= 2U && lmask == ((UINT32_C(1) << lvl) - 1U));

    /* Build a small unique probe plane whose anchors won't trigger another halving. */
    rot_plane probe = {0};
    assert(rot_plane_alloc(120, 120, &probe) == ROT_OK);
    uint32_t st = 424242U;
    for (size_t i = 0; i < (size_t)120 * 120; ++i) {
        probe.luma[i] = (uint8_t)(rng_next(&st) & 0xFFU);
    }
    uint8_t *pmask = calloc((size_t)120 * 120, 1);
    assert(pmask != NULL);
    memset(pmask, 1, 20U * 120U);

    rot_anchor_list full = {0};
    rot_anchor_list filtered = {0};
    assert(rot_anchors_find(&probe, pmask, &full) == ROT_OK);
    assert(rot_anchors_find_level(&probe, pmask, lmask, &filtered) == ROT_OK);
    assert(full.count > 0 && filtered.count > 0 && filtered.count < full.count);

    /* Add full list to idx at a fresh part without halving, then confirm exact retention equivalence. */
    assert(rot_anchor_index_add(idx, &full, 777U, 0, 0) == ROT_OK);
    assert(rot_anchor_index_level(idx) == lvl);

    size_t fi = 0;
    for (size_t i = 0; i < full.count; ++i) {
        rot_anchor_list one = {.items = &full.items[i], .count = 1, .capacity = 1};
        rot_offset hits[4] = {0};
        size_t nh = 0;
        assert(rot_anchor_index_locate_min(idx, &one, 1U, hits, 4, &nh) == ROT_OK);
        bool retained = false;
        for (size_t h = 0; h < nh; ++h) {
            if (hits[h].part == 777U && hits[h].x == 0 && hits[h].y == 0) {
                retained = true;
            }
        }
        if (retained) {
            assert(fi < filtered.count);
            assert(filtered.items[fi].key == full.items[i].key);
            assert(filtered.items[fi].x == full.items[i].x);
            assert(filtered.items[fi].y == full.items[i].y);
            fi++;
        }
    }
    assert(fi == filtered.count);

    /* Locating with full vs filtered anchors produces identical offsets and votes. */
    rot_offset h_full[4] = {0};
    rot_offset h_filt[4] = {0};
    size_t nf = 0;
    size_t nl = 0;
    assert(rot_anchor_index_locate_min(idx, &full, 2U, h_full, 4, &nf) == ROT_OK);
    assert(rot_anchor_index_locate_min(idx, &filtered, 2U, h_filt, 4, &nl) == ROT_OK);
    assert(nf == nl && nf >= 1U);
    for (size_t i = 0; i < nf; ++i) {
        assert(h_full[i].part == h_filt[i].part && h_full[i].x == h_filt[i].x && h_full[i].y == h_filt[i].y &&
               h_full[i].votes == h_filt[i].votes);
    }

    free(pmask);
    rot_anchors_free(&full);
    rot_anchors_free(&filtered);
    rot_anchors_free(&list);
    rot_plane_free(&probe);
    rot_plane_free(&page);
    rot_anchor_index_close(idx);
}

static void test_locate_min_and_heap(void) {
    /* Locate min_votes filtering + >512 vote-table heap growth + >256 candidate heap sort. */
    rot_anchor_index *idx = NULL;
    assert(rot_anchor_index_open(256U * 1024U, &idx) == ROT_OK);

    rot_anchor query_items[610];
    size_t qn = 0;
    for (uint32_t i = 0; i < 5U; ++i) {
        query_items[qn] = (rot_anchor){.key = 10000U + i, .x = i * 5U, .y = 0};
        rot_anchor_list one = {.items = &query_items[qn], .count = 1, .capacity = 1};
        assert(rot_anchor_index_add(idx, &one, 1, 100, 100) == ROT_OK);
        qn++;
    }
    for (uint32_t i = 0; i < 2U; ++i) {
        query_items[qn] = (rot_anchor){.key = 20000U + i, .x = i * 5U, .y = 10};
        rot_anchor_list one = {.items = &query_items[qn], .count = 1, .capacity = 1};
        assert(rot_anchor_index_add(idx, &one, 1, 200, 200) == ROT_OK);
        qn++;
    }
    for (uint32_t i = 0; i < 600U; ++i) {
        query_items[qn] = (rot_anchor){.key = 30000U + i, .x = 0, .y = 20};
        rot_anchor_list one = {.items = &query_items[qn], .count = 1, .capacity = 1};
        assert(rot_anchor_index_add(idx, &one, 1, 1000 + (int32_t)(i * 10U), 0) == ROT_OK);
        qn++;
    }

    rot_anchor_list qlist = {.items = query_items, .count = qn, .capacity = qn};
    rot_offset hits[300] = {0};
    size_t count = 0;

    assert(rot_anchor_index_locate_min(idx, &qlist, 2U, hits, 32, &count) == ROT_OK);
    assert(count == 2U && hits[0].x == 100 && hits[0].votes == 5U && hits[1].x == 200 && hits[1].votes == 2U);

    assert(rot_anchor_index_locate_min(idx, &qlist, 3U, hits, 32, &count) == ROT_OK);
    assert(count == 1U && hits[0].x == 100 && hits[0].votes == 5U);

    assert(rot_anchor_index_locate_min(idx, &qlist, 1U, hits, 300, &count) == ROT_OK);
    assert(count == 300U && hits[0].votes == 5U && hits[1].votes == 2U && hits[2].votes == 1U);
    assert(hits[299].votes == 1U);

    size_t keep_cnt = 77U;
    assert(rot_anchor_index_locate_min(NULL, &qlist, 1U, hits, 4, &keep_cnt) == ROT_ERR_INVALID_ARG);
    assert(rot_anchor_index_locate_min(idx, &qlist, 1U, NULL, 4, &keep_cnt) == ROT_ERR_INVALID_ARG);
    assert(keep_cnt == 77U);
    rot_anchor_index_close(idx);
}

static void test_periodic_saturation_and_join_overflow(void) {
    /* Strictly periodic grid saturates interior anchors into ROT_PART_SATURATED (0 votes). */
    rot_anchor_index *idx = NULL;
    rot_offset hits[4] = {0};
    size_t count = 0;
    rot_plane grid = {0};
    rot_plane interior = {0};
    assert(rot_plane_alloc(320, 320, &grid) == ROT_OK);
    assert(rot_plane_alloc(160, 160, &interior) == ROT_OK);
    uint8_t tile[32][32];
    uint32_t st = 31337U;
    for (uint32_t y = 0; y < 32U; ++y) {
        for (uint32_t x = 0; x < 32U; ++x) {
            tile[y][x] = (uint8_t)(rng_next(&st) & 0xFFU);
        }
    }
    for (uint32_t y = 0; y < 320U; ++y) {
        for (uint32_t x = 0; x < 320U; ++x) {
            grid.luma[(size_t)y * 320U + x] = tile[y & 31U][x & 31U];
        }
    }
    crop_plane(&grid, 64, 64, &interior);
    rot_anchor_list gl = {0};
    rot_anchor_list il = {0};
    assert(rot_anchors_find(&grid, NULL, &gl) == ROT_OK && gl.count > 0);
    assert(rot_anchors_find(&interior, NULL, &il) == ROT_OK && il.count > 0);
    assert(rot_anchor_index_open(256U * 1024U, &idx) == ROT_OK);
    assert(rot_anchor_index_add(idx, &gl, 0, 0, 0) == ROT_OK);
    assert(rot_anchor_index_locate_min(idx, &il, 1U, hits, 4, &count) == ROT_OK && count == 0U);
    rot_anchor_index_close(idx);
    rot_anchors_free(&gl);
    rot_anchors_free(&il);
    rot_plane_free(&grid);
    rot_plane_free(&interior);

    /* Checked join rejects coordinate overflow atomically without deleting or renaming part 2. */
    assert(rot_anchor_index_open(65536, &idx) == ROT_OK);
    rot_anchor p_items[2] = {
        {.key = 8001, .x = 10, .y = 10},
        {.key = 8002, .x = 20, .y = 20},
    };
    rot_anchor_list pl = {.items = p_items, .count = 2, .capacity = 2};
    assert(rot_anchor_index_add(idx, &pl, 1, 0, 0) == ROT_OK);
    assert(rot_anchor_index_add(idx, &pl, 2, INT32_MAX - 50, 0) == ROT_OK);
    assert(rot_anchor_index_join_checked(NULL, 2, 1, 0, 0) == ROT_ERR_INVALID_ARG);
    assert(rot_anchor_index_join_checked(idx, 2, 1, 100, 0) == ROT_ERR_OVERFLOW);
    assert(rot_anchor_index_join_checked(idx, 2, 2, 100, 0) == ROT_ERR_OVERFLOW);

    assert(rot_anchor_index_locate_min(idx, &pl, 2U, hits, 4, &count) == ROT_OK && count == 2U);
    bool saw_part2 = false;
    for (size_t i = 0; i < count; ++i) {
        if (hits[i].part == 2U && hits[i].x == INT32_MAX - 50 && hits[i].y == 0 && hits[i].votes == 2U) {
            saw_part2 = true;
        }
    }
    assert(saw_part2);
    rot_anchor_index_close(idx);
}

static void bench_one_kind(const char *kind, bool is_map) {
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
        rot_plane page = {0};
        rot_plane v1 = {0};
        rot_plane v2 = {0};
        assert(rot_plane_alloc(w, h + 200U, &page) == ROT_OK);
        assert(rot_plane_alloc(w, h, &v1) == ROT_OK);
        assert(rot_plane_alloc(w, h, &v2) == ROT_OK);
        if (is_map) {
            draw_map_page(&page, 400U + (uint32_t)i);
        } else {
            draw_text_page(&page, 300U + (uint32_t)i);
        }
        crop_plane(&page, 0, 0, &v1);
        crop_plane(&page, 0, 120, &v2);

        rot_anchor_list l1 = {0};
        rot_anchor_list l2 = {0};
        assert(rot_anchors_find(&v1, NULL, &l1) == ROT_OK);
        assert(rot_anchors_find(&v2, NULL, &l2) == ROT_OK);

        double best_find = 1e9;
        for (int r = 0; r < runs; ++r) {
            double t0 = now_ms();
            assert(rot_anchors_find(&v2, NULL, &l2) == ROT_OK);
            double dt = now_ms() - t0;
            if (dt < best_find) {
                best_find = dt;
            }
        }

        rot_anchor_index *idx = NULL;
        assert(rot_anchor_index_open(8U * 1024U * 1024U, &idx) == ROT_OK);
        double t_add0 = now_ms();
        assert(rot_anchor_index_add(idx, &l1, 0, 0, 0) == ROT_OK);
        double first_add = now_ms() - t_add0;

        double best_loc = 1e9;
        rot_offset hits[4] = {0};
        for (int r = 0; r < runs; ++r) {
            double t0 = now_ms();
            size_t n = rot_anchor_index_locate(idx, &l2, hits, 4);
            double dt = now_ms() - t0;
            assert(n >= 1 && hits[0].x == 0 && hits[0].y == 120);
            if (dt < best_loc) {
                best_loc = dt;
            }
        }

        double best_readd = 1e9;
        for (int r = 0; r < runs; ++r) {
            double t0 = now_ms();
            assert(rot_anchor_index_add(idx, &l2, 0, 0, 120) == ROT_OK);
            double dt = now_ms() - t0;
            if (dt < best_readd) {
                best_readd = dt;
            }
        }

        printf("anchors[%s] %ux%u: count=%zu find=%.3f ms locate=%.3f ms add_first=%.3f ms add_overlap=%.3f ms "
               "votes=%u\n",
               kind, w, h, l2.count, best_find, best_loc, first_add, best_readd, hits[0].votes);

        rot_anchor_index_close(idx);
        rot_anchors_free(&l1);
        rot_anchors_free(&l2);
        rot_plane_free(&v1);
        rot_plane_free(&v2);
        rot_plane_free(&page);
    }
}

int main(void) {
    test_flat_lines_and_tiny_planes();
    test_sparse_and_40x40();
    test_directions_and_masks();
    test_fixed_chrome_and_text_2d();
    test_unrelated_margin();
    test_table_random_shifts();
    test_halving_and_200mp();
    test_join_and_multiparts();
    test_scalar_avx2_parity();
    test_probe_before_halve();
    test_add_atomicity_and_part_cap();
    test_find_level_exact_equivalence();
    test_locate_min_and_heap();
    test_periodic_saturation_and_join_overflow();
    bench_one_kind("text", false);
    bench_one_kind("map", true);
    return 0;
}
