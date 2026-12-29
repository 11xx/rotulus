#define _GNU_SOURCE

#include "../work_count.h"
#include "moving_view.h"
#include "rotulus/writer.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

/* The mean instructions for one pixel of one frame after the first few. */
static double frame_work(int counter, const uint32_t *page_pixels, uint32_t step, view_kind kind) {
    const rot_page_config cfg = {0};
    rot_page *page = NULL;
    uint32_t *view = malloc((size_t)VIEW_WIDTH * VIEW_HEIGHT * sizeof *view);
    assert(view != NULL && rot_page_open(&cfg, &page) == ROT_OK);
    double work = 0.0;
    enum { WARM = 4 };
    for (uint32_t i = 0; i < FRAMES; ++i) {
        rot_frame frame = moving_view(page_pixels, i, step, kind, view);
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
    /* Only the instructions of this thread are counted. */
    cpu_set_t before;
    use_one_processor(&before);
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
    assert(moving <= 45.0);
    assert(header <= 110.0);
    assert(between <= 200.0);
    assert(png <= 40.0);
    free(page);
    if (counter >= 0) {
        close(counter);
    }
    return 0;
}
