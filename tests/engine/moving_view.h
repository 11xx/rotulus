#ifndef ROT_TESTS_MOVING_VIEW_H
#define ROT_TESTS_MOVING_VIEW_H

#include "rotulus/page.h"

#include <assert.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>

/* A view that scrolls down a drawn page, large enough for a page to share its work among threads. */
enum {
    VIEW_WIDTH = 1280,
    VIEW_HEIGHT = 720,
    STEP = 48,
    FRAMES = 12,
    HEADER_ROWS = 56,
    PAGE_HEIGHT = VIEW_HEIGHT + STEP * FRAMES + 1,
};

static uint32_t mix(uint32_t v) {
    v = (v ^ (v >> 15U)) * 0x2C1B3C6DU;
    v = (v ^ (v >> 12U)) * 0x297A2D39U;
    return v ^ (v >> 15U);
}

/* Lines of dark marks of changing width on a light ground. */
static uint32_t *draw_page(void) {
    uint32_t *page = malloc((size_t)VIEW_WIDTH * PAGE_HEIGHT * sizeof *page);
    assert(page != NULL);
    for (uint32_t y = 0; y < PAGE_HEIGHT; ++y) {
        for (uint32_t x = 0; x < VIEW_WIDTH; ++x) {
            uint32_t word = mix(y / 20U * 977U + x / 40U);
            bool ink = y % 20U >= 6U && x % 40U < word % 40U && (mix(word + x / 3U * 31U + y % 20U / 3U) & 1U) != 0U;
            page[(size_t)y * VIEW_WIDTH + x] = ink ? 0xFF202428U : 0xFFF4F4F0U;
        }
    }
    return page;
}

typedef enum view_kind {
    VIEW_PLAIN = 0,
    VIEW_HEADER, /* the first rows stay in place */
    VIEW_BETWEEN, /* every other frame lies between two rows of pixels */
} view_kind;

/* Draws frame i of a view that scrolls by step into view. */
static rot_frame moving_view(const uint32_t *page_pixels, uint32_t i, uint32_t step, view_kind kind, uint32_t *view) {
    memcpy(view, page_pixels + (size_t)i * step * VIEW_WIDTH, (size_t)VIEW_WIDTH * VIEW_HEIGHT * sizeof *view);
    if (kind == VIEW_HEADER) {
        memcpy(view, page_pixels, (size_t)VIEW_WIDTH * HEADER_ROWS * sizeof *view);
    }
    for (size_t k = 0; kind == VIEW_BETWEEN && i % 2U == 1U && k < (size_t)VIEW_WIDTH * VIEW_HEIGHT; ++k) {
        const uint32_t *from = page_pixels + (size_t)i * step * VIEW_WIDTH + k;
        uint32_t below = from[VIEW_WIDTH];
        view[k] = ((from[0] >> 1U) & 0x7F7F7F7FU) + ((below >> 1U) & 0x7F7F7F7FU);
    }
    return (rot_frame){
        .width = VIEW_WIDTH,
        .height = VIEW_HEIGHT,
        .stride = VIEW_WIDTH * 4U,
        .pixels = (const uint8_t *)view,
        .bgr = true,
    };
}

/* Keeps the calling thread and those it starts on one processor, where a page does all work itself. */
static void use_one_processor(cpu_set_t *before) {
    assert(sched_getaffinity(0, sizeof *before, before) == 0);
    size_t cpu = 0;
    while (!CPU_ISSET(cpu, before)) {
        ++cpu;
    }
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(cpu, &one);
    assert(sched_setaffinity(0, sizeof one, &one) == 0);
}

#endif
