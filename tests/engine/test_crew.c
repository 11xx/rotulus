#define _GNU_SOURCE

#include "engine/crew.h"
#include "moving_view.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum {
    MOST_PARTS = 300,
};

typedef struct tally {
    uint32_t parts;
    uint32_t runs[MOST_PARTS]; /* of each part, which only the thread that has the part writes */
    uint32_t inner[MOST_PARTS];
} tally;

static void count_run(void *context, uint32_t part) {
    tally *t = context;
    assert(part < t->parts);
    t->runs[part] += 1U;
}

static void count_inner(void *context, uint32_t part) {
    uint32_t *sum = context;
    *sum += part + 1U;
}

static void run_inner(void *context, uint32_t part) {
    tally *t = context;
    /* On this thread alone, so it needs no care. */
    rot_crew_run(4U, count_inner, &t->inner[part]);
}

static void check_loops(uint32_t rounds) {
    static const uint32_t sizes[] = {0U, 1U, 2U, 3U, 7U, 64U, MOST_PARTS};
    for (uint32_t round = 0U; round < rounds; ++round) {
        tally t = {.parts = sizes[round % (sizeof sizes / sizeof *sizes)]};
        rot_crew_run(t.parts, count_run, &t);
        for (uint32_t i = 0U; i < MOST_PARTS; ++i) {
            assert(t.runs[i] == (i < t.parts ? 1U : 0U));
        }
    }
    tally t = {.parts = MOST_PARTS};
    rot_crew_run(MOST_PARTS, run_inner, &t);
    for (uint32_t i = 0U; i < MOST_PARTS; ++i) {
        assert(t.inner[i] == 1U + 2U + 3U + 4U);
    }
}

static void test_shares(void) {
    static const uint32_t totals[] = {0U, 1U, 5U, 1440U, UINT32_MAX};
    for (size_t i = 0U; i < sizeof totals / sizeof *totals; ++i) {
        for (uint32_t parts = 1U; parts <= 40U; ++parts) {
            assert(rot_crew_share(totals[i], parts, 0U) == 0U);
            assert(rot_crew_share(totals[i], parts, parts) == totals[i]);
            for (uint32_t part = 0U; part < parts; ++part) {
                assert(rot_crew_share(totals[i], parts, part) <= rot_crew_share(totals[i], parts, part + 1U));
            }
        }
    }
    assert(rot_crew_parts(0U, 0U) == 1U && rot_crew_parts(UINT64_MAX, 7U) == 7U);
    assert(rot_crew_parts(UINT64_MAX, UINT32_MAX) <= UINT16_MAX);
}

static void test_alone(void) {
    assert(rot_crew_enter(NULL) == NULL);
    check_loops(20U);
    rot_crew_close(NULL);
}

static void test_together(void) {
    rot_crew *crew = rot_crew_open();
    assert(rot_crew_enter(crew) == NULL);
    check_loops(20000U);
    /* Loops that come so late that everyone sleeps. */
    for (uint32_t i = 0U; i < 5U; ++i) {
        nanosleep(&(struct timespec){.tv_nsec = 2000000L}, NULL);
        check_loops(7U);
    }
    assert(rot_crew_enter(NULL) == crew);
    rot_crew_close(crew);
    for (uint32_t i = 0U; i < 50U; ++i) {
        rot_crew_close(rot_crew_open());
    }
}

static void test_one_processor(void) {
    cpu_set_t before;
    use_one_processor(&before);
    assert(rot_crew_open() == NULL);
    assert(sched_setaffinity(0, sizeof before, &before) == 0);
}

typedef struct outcome {
    rot_page_step steps[FRAMES];
    uint32_t width;
    uint32_t height;
    uint8_t *pixels;
} outcome;

static outcome scroll(const uint32_t *page_pixels, view_kind kind) {
    outcome out = {0};
    const rot_page_config cfg = {0};
    rot_page *page = NULL;
    uint32_t *view = malloc((size_t)VIEW_WIDTH * VIEW_HEIGHT * sizeof *view);
    assert(view != NULL && rot_page_open(&cfg, &page) == ROT_OK);
    for (uint32_t i = 0U; i < FRAMES; ++i) {
        rot_frame frame = moving_view(page_pixels, i, STEP, kind, view);
        assert(rot_page_add(page, &frame, &out.steps[i]) == ROT_OK);
    }
    rot_row_source source = {0};
    assert(rot_page_finish(page, false, 1.0, &source) == ROT_OK);
    out.width = source.width;
    out.height = source.height;
    size_t stride = (size_t)source.width * 4U;
    out.pixels = malloc(stride * source.height);
    assert(out.pixels != NULL);
    for (uint32_t y = 0U; y < source.height; y += 64U) {
        uint32_t rows = source.height - y < 64U ? source.height - y : 64U;
        assert(source.read(source.context, y, rows, out.pixels + y * stride, stride) == ROT_OK);
    }
    rot_page_close(page);
    free(view);
    return out;
}

static void test_threads_change_nothing(void) {
    uint32_t *page_pixels = draw_page();
    for (int kind = VIEW_PLAIN; kind <= VIEW_BETWEEN; ++kind) {
        cpu_set_t before;
        use_one_processor(&before);
        outcome alone = scroll(page_pixels, (view_kind)kind);
        assert(sched_setaffinity(0, sizeof before, &before) == 0);
        outcome together = scroll(page_pixels, (view_kind)kind);
        for (uint32_t i = 0U; i < FRAMES; ++i) {
            const rot_page_step *a = &alone.steps[i];
            const rot_page_step *b = &together.steps[i];
            assert(a->event == b->event && a->part == b->part && a->x == b->x && a->y == b->y && a->exact == b->exact);
        }
        assert(alone.width == together.width && alone.height == together.height);
        assert(memcmp(alone.pixels, together.pixels, (size_t)alone.width * alone.height * 4U) == 0);
        free(alone.pixels);
        free(together.pixels);
    }
    free(page_pixels);
}

int main(void) {
    test_shares();
    test_alone();
    test_together();
    test_one_processor();
    test_threads_change_nothing();
    puts("test_crew: ok");
    return 0;
}
