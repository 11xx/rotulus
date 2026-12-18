#include "rotulus/rotulus.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rot_image make_synthetic_page(uint32_t w, uint32_t h, bool dark_mode, bool add_dividers) {
    rot_image img = {0};
    assert(rot_image_alloc(w, h, &img) == ROT_OK);
    uint8_t bg = dark_mode ? 24U : 248U;
    uint8_t fg = dark_mode ? 225U : 20U;
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *row = img.rgba + (size_t)y * img.stride;
        for (uint32_t x = 0; x < w; ++x) {
            row[(size_t)x * 4U + 0U] = bg;
            row[(size_t)x * 4U + 1U] = bg;
            row[(size_t)x * 4U + 2U] = bg;
            row[(size_t)x * 4U + 3U] = 255U;
        }
    }
    /* Non-periodic synthetic text bands separated by clean gutters. */
    uint32_t state = 1234567U;
    for (uint32_t band = 20U; band + 24U < h; band += 52U) {
        for (uint32_t y = band; y < band + 22U; ++y) {
            uint8_t *row = img.rgba + (size_t)y * img.stride;
            for (uint32_t x = 24U; x + 24U < w; ++x) {
                state = state * 1664525U + 1013904223U;
                if (((state >> 24U) & 7U) == 0U) {
                    row[(size_t)x * 4U + 0U] = fg;
                    row[(size_t)x * 4U + 1U] = fg;
                    row[(size_t)x * 4U + 2U] = fg;
                }
            }
        }
    }
    if (add_dividers && w > 220U) {
        for (uint32_t y = 0; y < h; ++y) {
            uint8_t *row = img.rgba + (size_t)y * img.stride;
            uint32_t xs[2] = {12U, w / 2U};
            for (size_t k = 0; k < 2U; ++k) {
                size_t off = (size_t)xs[k] * 4U;
                row[off + 0U] = 80U;
                row[off + 1U] = 80U;
                row[off + 2U] = 80U;
            }
        }
    }
    return img;
}

static rot_image crop_rows(const rot_image *page, uint32_t y0, uint32_t h) {
    rot_image out = {0};
    assert(rot_image_alloc(page->width, h, &out) == ROT_OK);
    for (uint32_t y = 0; y < h; ++y) {
        memcpy(out.rgba + (size_t)y * out.stride, page->rgba + (size_t)(y0 + y) * page->stride,
               (size_t)page->width * 4U);
    }
    return out;
}

static void test_strips_blank_dividers_and_overlap(void) {
    rot_image page = make_synthetic_page(400U, 960U, false, true);
    rot_strip *strips = NULL;
    size_t count = 0;
    assert(rot_cut_strips(&page, 350U, 120U, 48U, &strips, &count) == ROT_OK);
    assert(count >= 3U);
    for (size_t i = 0; i + 1U < count; ++i) {
        assert(strips[i].cut_kind == ROT_CUT_BLANK_ROW);
        assert(strips[i].y_end == strips[i + 1U].y_start);
    }
    assert(strips[count - 1U].cut_kind == ROT_CUT_END);
    assert(strips[count - 1U].y_end == 960U);
    free(strips);
    rot_image_free(&page);

    /* Dense noise triggers overlap fallback, including at min max_height=64. */
    rot_image dense = {0};
    assert(rot_image_alloc(120U, 240U, &dense) == ROT_OK);
    uint32_t rng = 42U;
    for (size_t i = 0; i < (size_t)dense.stride * dense.height; ++i) {
        rng = rng * 1664525U + 1013904223U;
        dense.rgba[i] = (uint8_t)(rng >> 24U);
    }
    assert(rot_cut_strips(&dense, 64U, 32U, 16U, &strips, &count) == ROT_OK);
    assert(count >= 4U);
    assert(strips[0].cut_kind == ROT_CUT_OVERLAP);
    assert(strips[0].y_end - strips[1].y_start == 16U);
    free(strips);
    rot_image_free(&dense);
}

static void test_align_light_dark_and_tracker_gaps(void) {
    for (int mode = 0; mode < 2; ++mode) {
        rot_image page = make_synthetic_page(480U, 1200U, mode == 1, false);
        rot_tracker_config cfg = rot_tracker_config_default();
        rot_tracker *tr = NULL;
        assert(rot_tracker_open(&cfg, &tr) == ROT_OK);

        uint32_t ys[] = {0U, 64U, 130U, 130U, 110U, 200U, 290U, 380U};
        for (size_t i = 0; i < sizeof ys / sizeof *ys; ++i) {
            rot_image f = crop_rows(&page, ys[i], 360U);
            assert(rot_tracker_push(tr, &f, false) == ROT_OK);
            rot_image_free(&f);
        }

        rot_image assembled = {0};
        rot_gap *gaps = NULL;
        size_t gap_count = 0;
        rot_tracker_stats stats = {0};
        assert(rot_tracker_assemble(tr, &assembled, &gaps, &gap_count, &stats) == ROT_OK);
        assert(gap_count == 0U);
        assert(abs((int)assembled.height - (380 + 360)) <= 4);

        free(gaps);
        rot_image_free(&assembled);
        rot_tracker_close(tr);
        rot_image_free(&page);
    }

    /* Trailing blank + unrelated frames must report an explicit gap. */
    rot_image page = make_synthetic_page(320U, 800U, false, false);
    rot_image blank = {0};
    assert(rot_image_alloc(320U, 260U, &blank) == ROT_OK);
    memset(blank.rgba, 250, (size_t)blank.stride * blank.height);

    rot_tracker *tr = NULL;
    assert(rot_tracker_open(NULL, &tr) == ROT_OK);
    rot_image f0 = crop_rows(&page, 0U, 260U);
    rot_image f1 = crop_rows(&page, 50U, 260U);
    assert(rot_tracker_push(tr, &f0, false) == ROT_OK);
    assert(rot_tracker_push(tr, &f1, false) == ROT_OK);
    assert(rot_tracker_push(tr, &blank, false) == ROT_OK);
    assert(rot_tracker_push(tr, &blank, false) == ROT_OK);
    assert(!rot_tracker_is_locked(tr));

    rot_image assembled = {0};
    rot_gap *gaps = NULL;
    size_t gap_count = 0;
    assert(rot_tracker_assemble(tr, &assembled, &gaps, &gap_count, NULL) == ROT_OK);
    assert(gap_count == 1U);
    assert(gaps[0].rejected_frames == 2U);

    free(gaps);
    rot_image_free(&assembled);
    rot_image_free(&f0);
    rot_image_free(&f1);
    rot_image_free(&blank);
    rot_tracker_close(tr);
    rot_image_free(&page);
}

static void test_pixel_conversion_and_png_roundtrip(void) {
    uint8_t src[4 * 2 * 2] = {
        /* BGRA (ARGB8888 LE) pixels: row 0 = red, green; row 1 = blue, white */
        0, 0, 255, 255, 0, 255, 0, 255, 255, 0, 0, 255, 255, 255, 255, 255,
    };
    rot_image img = {0};
    assert(rot_image_convert_buffer(src, 2U, 2U, 8U, ROT_PIX_ARGB8888, true, 0, &img) == ROT_OK);
    /* y_invert flips row 1 to row 0 -> pixel (0,0) is blue (0,0,255,255). */
    assert(img.rgba[0] == 0U && img.rgba[1] == 0U && img.rgba[2] == 255U && img.rgba[3] == 255U);

    const char *tmp = "/tmp/rotulus-test-roundtrip.png";
    assert(rot_png_write(tmp, &img) == ROT_OK);
    rot_image loaded = {0};
    assert(rot_png_read(tmp, &loaded) == ROT_OK);
    assert(loaded.width == 2U && loaded.height == 2U);
    assert(memcmp(img.rgba, loaded.rgba, (size_t)img.stride * img.height) == 0);
    remove(tmp);
    rot_image_free(&loaded);
    rot_image_free(&img);
}

int main(void) {
    test_strips_blank_dividers_and_overlap();
    test_align_light_dark_and_tracker_gaps();
    test_pixel_conversion_and_png_roundtrip();
    puts("test_rotulus: OK");
    return 0;
}
