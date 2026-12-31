#define _POSIX_C_SOURCE 200809L

#include "engine/page.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Screens on which only a part scrolls: a column beside a sidebar, a box inside a window, one of two monitors. */

typedef struct picture {
    uint32_t w;
    uint32_t h;
    uint8_t *rgba;
} picture;

static uint64_t seed;

static uint32_t next(uint32_t below) {
    seed = seed * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return (uint32_t)(seed >> 33) % below;
}

static picture picture_of(uint32_t w, uint32_t h, uint32_t colour) {
    picture p = {w, h, malloc((size_t)w * h * 4U)};
    assert(p.rgba != NULL);
    for (size_t i = 0; i < (size_t)w * h; ++i) {
        memcpy(p.rgba + i * 4U, &colour, 4U);
    }
    return p;
}

static void put(picture *p, uint32_t x, uint32_t y, uint32_t colour) {
    memcpy(p->rgba + ((size_t)y * p->w + x) * 4U, &colour, 4U);
}

/* Lines of words, with a paragraph break now and then. */
static void write_text(picture *p, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1, uint32_t line, uint64_t from) {
    seed = from;
    for (uint32_t y = y0 + 6U; y + 12U < y1; y += line) {
        if (next(7U) == 0U) {
            continue;
        }
        uint32_t end = x1 - next((x1 - x0) / 2U);
        for (uint32_t x = x0; x + 9U < end; x += 9U) {
            if (next(6U) == 0U) {
                continue;
            }
            uint32_t shape = next(1U << 15U);
            uint32_t ink = 0xFF000000U | (next(90U) << 16U) | (next(90U) << 8U) | next(90U);
            for (uint32_t i = 0; i < 15U; ++i) {
                if ((shape >> i & 1U) != 0U) {
                    for (uint32_t k = 0; k < 4U; ++k) {
                        put(p, x + i % 3U * 2U + k % 2U, y + i / 3U * 2U + k / 2U, ink);
                    }
                }
            }
        }
    }
}

typedef struct pane {
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
    picture page;
} pane;

static void show(picture *screen, const pane *p, uint32_t at) {
    assert(at + p->h <= p->page.h);
    for (uint32_t y = 0; y < p->h; ++y) {
        memcpy(screen->rgba + ((size_t)(p->y + y) * screen->w + p->x) * 4U,
               p->page.rgba + (size_t)(at + y) * p->page.w * 4U, (size_t)p->w * 4U);
    }
}

static pane pane_of(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t length, uint64_t from) {
    pane p = {x, y, w, h, picture_of(w, length, 0xFFFFFFFFU)};
    write_text(&p.page, 24U, w - 24U, 0U, length, 18U, from);
    return p;
}

static rot_page_step add(rot_page *page, const picture *screen) {
    rot_frame frame = {.width = screen->w, .height = screen->h, .stride = screen->w * 4U, .pixels = screen->rgba};
    rot_page_step step = {0};
    assert(rot_page_add(page, &frame, &step) == ROT_OK);
    return step;
}

static picture finish(rot_page *page, const char *name, size_t *parts) {
    rot_row_source source = {0};
    assert(rot_page_finish(page, true, 1.0, &source) == ROT_OK);
    (void)rot_page_parts(page, parts);
    picture out = picture_of(source.width, source.height, 0U);
    /* In uneven pieces, as a writer may ask for them. */
    for (uint32_t y = 0; y < out.h;) {
        uint32_t rows = out.h - y < 37U ? out.h - y : 37U;
        assert(source.read(source.context, y, rows, out.rgba + (size_t)y * out.w * 4U, out.w * 4U) == ROT_OK);
        y += rows;
    }
    const char *dir = getenv("PANES_OUT");
    if (dir != NULL) {
        char path[512];
        snprintf(path, sizeof path, "%s/%s.png", dir, name);
        assert(rot_picture_write(path, ROT_FMT_PNG, &source) == ROT_OK);
    }
    return out;
}

static bool failed;

static void expect_same(const char *name, const picture *got, const picture *want) {
    size_t wrong = 0U;
    if (got->w == want->w && got->h == want->h) {
        for (size_t i = 0; i < (size_t)got->w * got->h; ++i) {
            wrong += memcmp(got->rgba + i * 4U, want->rgba + i * 4U, 4U) != 0 ? 1U : 0U;
        }
    }
    bool ok = got->w == want->w && got->h == want->h && wrong == 0U;
    printf("%s %s: %ux%u, expected %ux%u, %zu pixels wrong\n", ok ? "ok  " : "FAIL", name, got->w, got->h, want->w,
           want->h, wrong);
    failed |= !ok;
}

/* Paper, a sidebar with its own colour, a header, a bar at the bottom, and one page that scrolls between them. */
typedef struct layout {
    const char *name;
    uint32_t w;
    uint32_t h;
    uint32_t left;
    uint32_t right;
    uint32_t top;
    uint32_t bottom;
    uint32_t step;
    bool up;
} layout;

static const uint32_t paper = 0xFFF4F0E8U;

static picture surroundings(const layout *l, uint32_t w, uint32_t h) {
    picture s = picture_of(w, h, paper);
    uint32_t bar = 0xFF604020U;
    if (l->left > 0U) {
        write_text(&s, 10U, l->left - 8U, l->top, l->h - l->bottom, 22U, 5U);
    }
    if (l->right > 0U) {
        write_text(&s, l->w - l->right + 8U, l->w - 6U, l->top, l->h - l->bottom, 26U, 6U);
    }
    for (uint32_t y = 0; y < h; ++y) {
        if (y >= l->top && y < h - l->bottom) {
            continue;
        }
        for (uint32_t x = 0; x < w; ++x) {
            put(&s, x, y, bar);
        }
    }
    return s;
}

static void scroll_one(const layout *l) {
    const uint32_t steps = 24U;
    pane p = pane_of(l->left, l->top, l->w - l->left - l->right, l->h - l->top - l->bottom,
                     l->h + steps * l->step + 200U, 42U);
    picture screen = surroundings(l, l->w, l->h);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    for (uint32_t i = 0; i <= steps; ++i) {
        show(&screen, &p, (l->up ? steps - i : i) * l->step);
        (void)add(page, &screen);
        if (i % 5U == 0U) {
            (void)add(page, &screen);
        }
    }
    size_t parts = 0U;
    picture got = finish(page, l->name, &parts);
    rot_page_stats stats = rot_page_statistics(page);
    assert(parts == 1U && stats.frames == steps + steps / 5U + 2U && stats.lost == 0U);
    assert(stats.same + stats.exact + stats.approximate >= stats.frames);
    rot_page_close(page);

    uint32_t grown = steps * l->step;
    picture want = surroundings(l, l->w, l->h + grown);
    pane whole = p;
    whole.h += grown;
    show(&want, &whole, 0U);
    expect_same(l->name, &got, &want);
    free(p.page.rgba);
    free(screen.rgba);
    free(got.rgba);
    free(want.rgba);
}

static void free_pictures(picture *a, picture *b, picture *c, picture *d) {
    free(a->rgba);
    free(b->rgba);
    free(c->rgba);
    free(d->rgba);
}

/* First the list at the left scrolls, then the page beside it, as the pointer goes from one to the other. */
static void scroll_two(const char *name, bool page_first, bool in_turns) {
    const layout l = {"", 1000, 600, 300, 0, 0, 0, 40, false};
    pane list = pane_of(0U, 0U, 300U, 600U, 1400U, 7U);
    pane text = pane_of(300U, 0U, 700U, 600U, 2200U, 8U);
    picture screen = surroundings(&l, 1000U, 600U);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    pane *order[2] = {page_first ? &text : &list, page_first ? &list : &text};
    uint32_t at[2] = {0U, 0U};
    show(&screen, order[0], 0U);
    show(&screen, order[1], 0U);
    (void)add(page, &screen);
    uint32_t most = in_turns ? 5U : 15U;
    for (uint32_t turn = 0U; turn < (in_turns ? 6U : 2U); ++turn) {
        for (uint32_t i = 0U; i < most; ++i) {
            at[turn % 2U] += 40U;
            show(&screen, order[turn % 2U], at[turn % 2U]);
            (void)add(page, &screen);
        }
    }
    size_t parts = 0U;
    picture got = finish(page, name, &parts);
    rot_page_close(page);
    picture want = picture_of(1000U, 1200U, 0xFFFFFFFFU);
    list.h = text.h = 1200U;
    show(&want, &list, 0U);
    show(&want, &text, 0U);
    expect_same(name, &got, &want);
    free_pictures(&screen, &got, &want, &list.page);
    free(text.page.rgba);
}

/* The page jumps further than one view: a break bar across the picture, with the sidebar above it. */
static void scroll_with_break(const char *name, const rot_page_config *cfg) {
    const layout l = {"", 900, 600, 240, 0, 0, 0, 40, false};
    pane p = pane_of(240U, 0U, 660U, 600U, 4000U, 9U);
    picture screen = surroundings(&l, 900U, 600U);
    rot_page *page = NULL;
    assert(rot_page_open(cfg, &page) == ROT_OK);
    for (uint32_t i = 0U; i < 10U; ++i) {
        show(&screen, &p, i * 40U);
        (void)add(page, &screen);
    }
    for (uint32_t i = 0U; i < 10U; ++i) {
        show(&screen, &p, 2500U + i * 40U);
        (void)add(page, &screen);
    }
    size_t n = 0U;
    picture got = finish(page, name, &n);
    const rot_page_part *parts = rot_page_parts(page, &n);
    assert(n == 2U && parts[0].y_start == 0U && parts[1].mark_y == 960U && parts[1].mark_height > 0U);
    assert(parts[1].y_start == 960U + parts[1].mark_height && parts[0].bounds.x1 == 900 && parts[1].bounds.y1 == 960);
    uint32_t bar = parts[1].mark_height;
    picture want = surroundings(&l, 900U, 1920U + bar);
    p.h = 960U;
    show(&want, &p, 0U);
    p.y = 960U + bar;
    show(&want, &p, 2500U);
    memcpy(want.rgba + 960U * 900U * 4U, got.rgba + 960U * 900U * 4U, (size_t)bar * 900U * 4U);
    expect_same(name, &got, &want);
    rot_page_close(page);
    free_pictures(&screen, &got, &want, &p.page);
}

/* A film beside the page changes all the time and goes nowhere. */
static void scroll_beside_film(void) {
    const layout l = {"", 1100, 600, 240, 260, 0, 0, 40, false};
    pane p = pane_of(240U, 0U, 600U, 600U, 2200U, 10U);
    picture screen = surroundings(&l, 1100U, 600U);
    picture first = picture_of(200U, 150U, 0U);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    for (uint32_t i = 0U; i < 40U; ++i) {
        for (uint32_t y = 0U; y < 150U; ++y) {
            for (uint32_t x = 0U; x < 200U; ++x) {
                uint32_t v = 128U + (((x / 10U + 1U) * (y / 10U + 3U) * (i * i + 7U)) >> 2U) % 100U;
                put(&screen, 870U + x, 60U + y, 0xFF000000U | v * 0x10101U);
                if (i == 0U) {
                    put(&first, x, y, 0xFF000000U | v * 0x10101U);
                }
            }
        }
        show(&screen, &p, i < 8U ? 0U : (i - 8U) * 40U < 1000U ? (i - 8U) * 40U : 1000U);
        (void)add(page, &screen);
    }
    size_t n = 0U;
    picture got = finish(page, "film", &n);
    rot_page_close(page);
    assert(n == 1U);
    /* Which picture of the film is kept does not matter, only that there is one. */
    picture want = surroundings(&l, 1100U, 1600U);
    p.h = 1600U;
    show(&want, &p, 0U);
    for (uint32_t y = 0U; got.h == want.h && y < 150U; ++y) {
        memcpy(want.rgba + ((size_t)(60U + y) * 1100U + 870U) * 4U, got.rgba + ((size_t)(60U + y) * 1100U + 870U) * 4U,
               200U * 4U);
    }
    expect_same("film", &got, &want);
    free_pictures(&screen, &got, &want, &first);
    free(p.page.rgba);
}

/* A single movement, after which the capture ends. */
static void scroll_once(void) {
    const layout l = {"", 900, 600, 240, 0, 0, 0, 40, false};
    pane p = pane_of(240U, 0U, 660U, 600U, 1200U, 11U);
    picture screen = surroundings(&l, 900U, 600U);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    show(&screen, &p, 0U);
    (void)add(page, &screen);
    show(&screen, &p, 120U);
    (void)add(page, &screen);
    size_t n = 0U;
    picture got = finish(page, "once", &n);
    rot_page_close(page);
    picture want = surroundings(&l, 900U, 720U);
    p.h = 720U;
    show(&want, &p, 0U);
    expect_same("once", &got, &want);
    free_pictures(&screen, &got, &want, &p.page);
}

/* A table wider and longer than its box goes to the right and down. */
static void scroll_both_ways(void) {
    const layout l = {"", 1000, 600, 200, 200, 0, 0, 40, false};
    pane p = pane_of(200U, 0U, 600U, 600U, 1400U, 12U);
    free(p.page.rgba);
    p.page = picture_of(1000U, 1400U, 0xFFFFFFFFU);
    write_text(&p.page, 4U, 1000U, 0U, 1400U, 18U, 12U);
    write_text(&p.page, 500U, 1000U, 9U, 1400U, 18U, 13U);
    picture screen = surroundings(&l, 1000U, 600U);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    for (uint32_t i = 0U; i <= 20U; ++i) {
        uint32_t x = i > 10U ? 300U : i * 30U;
        uint32_t y = i > 10U ? (i - 10U) * 40U : 0U;
        for (uint32_t r = 0U; r < 600U; ++r) {
            memcpy(screen.rgba + ((size_t)r * 1000U + 200U) * 4U, p.page.rgba + ((size_t)(y + r) * 1000U + x) * 4U,
                   600U * 4U);
        }
        (void)add(page, &screen);
    }
    size_t n = 0U;
    picture got = finish(page, "both-ways", &n);
    rot_page_close(page);
    /* The surroundings at the right move over, and what was never seen is empty. */
    picture want = surroundings(&l, 1000U, 1000U);
    picture wide = picture_of(1300U, 1000U, 0U);
    for (uint32_t r = 0U; r < 1000U; ++r) {
        uint8_t *to = wide.rgba + (size_t)r * 1300U * 4U;
        memcpy(to, want.rgba + (size_t)r * 1000U * 4U, 200U * 4U);
        memcpy(to + 200U * 4U, p.page.rgba + (size_t)r * 1000U * 4U, 900U * 4U);
        memset(to + 200U * 4U, 0, r < 600U ? 0U : 300U * 4U);
        memcpy(to + 1100U * 4U, want.rgba + ((size_t)r * 1000U + 800U) * 4U, 200U * 4U);
    }
    expect_same("both-ways", &got, &wide);
    free_pictures(&screen, &got, &want, &p.page);
    free(wide.rgba);
}

/* One page across two monitors, of which the right one shows each movement a frame later. */
static void scroll_torn(const char *name, uint32_t late_every) {
    pane left = pane_of(0U, 0U, 800U, 600U, 2000U, 14U);
    pane right = pane_of(800U, 0U, 800U, 600U, 2000U, 15U);
    picture screen = picture_of(1600U, 600U, paper);
    rot_page *page = NULL;
    const rot_box outputs[2] = {{0, 0, 800, 600}, {800, 0, 1600, 600}};
    const rot_page_config cfg = {.outputs = outputs, .output_count = 2U};
    assert(rot_page_open(&cfg, &page) == ROT_OK);
    for (uint32_t i = 0U; i <= 25U; ++i) {
        uint32_t late = i % late_every == 1U ? 1U : 0U;
        show(&screen, &left, i * 40U);
        show(&screen, &right, (i - late) * 40U);
        (void)add(page, &screen);
        if (late > 0U) {
            show(&screen, &right, i * 40U);
            (void)add(page, &screen);
        }
    }
    size_t n = 0U;
    picture got = finish(page, name, &n);
    rot_page_close(page);
    picture want = picture_of(1600U, 1600U, paper);
    left.h = right.h = 1600U;
    show(&want, &left, 0U);
    show(&want, &right, 0U);
    expect_same(name, &got, &want);
    free_pictures(&screen, &got, &want, &left.page);
    free(right.page.rgba);
}

int main(void) {
    static const layout layouts[] = {
        {"sidebar-left", 900, 600, 240, 0, 0, 0, 40, false},    {"sidebar-right", 900, 600, 0, 240, 0, 0, 40, false},
        {"sidebar-both", 1100, 600, 240, 200, 0, 0, 33, false}, {"sidebar-most", 900, 600, 620, 0, 0, 0, 40, false},
        {"sidebar-up", 900, 600, 240, 0, 0, 0, 40, true},       {"sidebar-bars", 900, 600, 240, 0, 44, 30, 40, false},
        {"box", 1000, 700, 300, 180, 90, 60, 40, false},        {"small-steps", 900, 600, 240, 0, 0, 0, 5, false},
        {"two-monitors", 2000, 600, 1000, 0, 0, 0, 120, false},
    };
    for (size_t i = 0; i < sizeof layouts / sizeof *layouts; ++i) {
        scroll_one(&layouts[i]);
    }
    scroll_two("list-then-page", false, false);
    scroll_two("page-then-list", true, false);
    scroll_two("in-turns", false, true);
    scroll_with_break("break", NULL);
    const rot_box outputs[2] = {{0, 0, 240, 600}, {240, 0, 900, 600}};
    scroll_with_break("break-outputs", &(rot_page_config){.outputs = outputs, .output_count = 2U});
    scroll_beside_film();
    scroll_once();
    scroll_both_ways();
    scroll_torn("torn-seldom", 4U);
    scroll_torn("torn-often", 2U);
    assert(!failed);
    return 0;
}
