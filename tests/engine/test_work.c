#define _GNU_SOURCE

#include "../work_count.h"
#include "rotulus/page.h"
#include "rotulus/writer.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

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

/* The mean instructions for one pixel of one frame after the first few. */
static double frame_work(int counter, const uint32_t *page_pixels, uint32_t step, view_kind kind) {
    const rot_page_config cfg = {0};
    rot_page *page = NULL;
    uint32_t *view = malloc((size_t)VIEW_WIDTH * VIEW_HEIGHT * sizeof *view);
    assert(view != NULL && rot_page_open(&cfg, &page) == ROT_OK);
    double work = 0.0;
    enum { WARM = 4 };
    for (uint32_t i = 0; i < FRAMES; ++i) {
        memcpy(view, page_pixels + (size_t)i * step * VIEW_WIDTH, (size_t)VIEW_WIDTH * VIEW_HEIGHT * sizeof *view);
        if (kind == VIEW_HEADER) {
            memcpy(view, page_pixels, (size_t)VIEW_WIDTH * HEADER_ROWS * sizeof *view);
        }
        for (size_t k = 0; kind == VIEW_BETWEEN && i % 2U == 1U && k < (size_t)VIEW_WIDTH * VIEW_HEIGHT; ++k) {
            const uint32_t *from = page_pixels + (size_t)i * step * VIEW_WIDTH + k;
            uint32_t below = from[VIEW_WIDTH];
            view[k] = ((from[0] >> 1U) & 0x7F7F7F7FU) + ((below >> 1U) & 0x7F7F7F7FU);
        }
        rot_frame frame = {
            .width = VIEW_WIDTH,
            .height = VIEW_HEIGHT,
            .stride = VIEW_WIDTH * 4U,
            .pixels = (const uint8_t *)view,
            .bgr = true,
        };
        rot_page_step got = {0};
        work_start(counter);
        rot_status st = rot_page_add(page, &frame, &got);
        double count = work_stop(counter);
        assert(st == ROT_OK && got.event != ROT_PAGE_LOST && got.y >= (int32_t)(i * step));
        assert(got.y <= (int32_t)(i * step) + (kind == VIEW_BETWEEN ? 1 : 0));
        work += i >= WARM ? count : 0.0;
    }
    rot_page_close(page);
    free(view);
    return work / (double)(FRAMES - WARM) / (double)(VIEW_WIDTH * VIEW_HEIGHT);
}

static rot_status read_view(void *context, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    assert(stride == VIEW_WIDTH * 4U);
    memcpy(rgba, (const uint32_t *)context + (size_t)y * VIEW_WIDTH, rows * stride);
    return ROT_OK;
}

/* The instructions for one pixel of a PNG too small to be worth threads. */
static double png_work(int counter, uint32_t *page_pixels) {
    const char *base = getenv("TMPDIR");
    char dir[1024];
    char path[1100];
    assert(snprintf(dir, sizeof dir, "%s/rotulus-work-XXXXXX", base != NULL ? base : "/tmp") < (int)sizeof dir);
    assert(mkdtemp(dir) != NULL);
    assert(snprintf(path, sizeof path, "%s/picture.png", dir) < (int)sizeof path);
    enum { ROWS = 256 };
    rot_row_source source = {.width = VIEW_WIDTH, .height = ROWS, .context = page_pixels, .read = read_view};
    work_start(counter);
    rot_status st = rot_picture_write(path, ROT_FMT_PNG, &source);
    double count = work_stop(counter);
    assert(st == ROT_OK && unlink(path) == 0 && rmdir(dir) == 0);
    return count / (VIEW_WIDTH * ROWS);
}

int main(void) {
    int counter = work_counter_open();
    uint32_t *page = draw_page();
    double still = frame_work(counter, page, 0U, VIEW_PLAIN);
    double moving = frame_work(counter, page, STEP, VIEW_PLAIN);
    double header = frame_work(counter, page, STEP, VIEW_HEADER);
    double between = frame_work(counter, page, STEP, VIEW_BETWEEN);
    double png = png_work(counter, page);
    printf("instructions a pixel: still %.2f, moving %.2f, with a header %.2f, between rows %.2f, PNG %.2f%s\n", still,
           moving, header, between, png, counter < 0 ? " (not counted here)" : "");
    fflush(stdout);
    /* Each limit is a fifth to a half above what it takes. */
    assert(still <= 5.5);
    assert(moving <= 50.0);
    assert(header <= 170.0);
    assert(between <= 230.0);
    assert(png <= 40.0);
    free(page);
    if (counter >= 0) {
        close(counter);
    }
    return 0;
}
