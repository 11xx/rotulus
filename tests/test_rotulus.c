#define _GNU_SOURCE

#include "config.h"
#include "cursor.h"
#include "overlay_geom.h"
#include "rotulus/rotulus.h"
#include "session.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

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

    /* A last step shorter than min_shift is kept, even when the reader scrolls back afterwards. */
    for (int back = 0; back < 2; ++back) {
        rot_image tall = make_synthetic_page(480U, 1200U, false, false);
        rot_tracker *tail = NULL;
        assert(rot_tracker_open(NULL, &tail) == ROT_OK);
        uint32_t ys[] = {0U, 64U, 130U, 135U, 90U};
        for (size_t i = 0; i < (back == 0 ? 4U : 5U); ++i) {
            rot_image f = crop_rows(&tall, ys[i], 360U);
            assert(rot_tracker_push(tail, &f, false) == ROT_OK);
            rot_image_free(&f);
        }
        rot_image whole = {0};
        rot_gap *none = NULL;
        size_t none_count = 0;
        assert(rot_tracker_assemble(tail, &whole, &none, &none_count, NULL) == ROT_OK);
        assert(none_count == 0U && whole.height == 135U + 360U);
        assert(memcmp(whole.rgba, tall.rgba, (size_t)whole.stride * whole.height) == 0);
        free(none);
        rot_image_free(&whole);
        rot_tracker_close(tail);
        rot_image_free(&tall);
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
    rot_image_format installed = rot_cjxl_available() ? ROT_FMT_JXL : ROT_FMT_PNG;
    assert(rot_image_resolve_format(ROT_FMT_AUTO, "a.png") == ROT_FMT_PNG);
    assert(rot_image_resolve_format(ROT_FMT_AUTO, "a.jxl") == ROT_FMT_JXL);
    assert(rot_image_resolve_format(ROT_FMT_AUTO, "a") == installed);
    assert(rot_image_resolve_format(ROT_FMT_AUTO, NULL) == installed);
    assert(rot_image_resolve_format(ROT_FMT_JXL, "a.png") == ROT_FMT_JXL);
    assert(rot_image_resolve_format(ROT_FMT_JXL, "-") == ROT_FMT_PNG);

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

static void paint_cursor_sprite(rot_image *img, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h) {
    for (uint32_t y = y0; y < y0 + h && y < img->height; ++y) {
        uint8_t *row = img->rgba + (size_t)y * img->stride;
        for (uint32_t x = x0; x < x0 + w && x < img->width; ++x) {
            size_t off = (size_t)x * 4U;
            bool dark = ((((x - x0) / 4U) + ((y - y0) / 4U)) & 1U) == 0U;
            row[off + 0U] = dark ? 0U : 255U;
            row[off + 1U] = 0U;
            row[off + 2U] = dark ? 0U : 255U;
            row[off + 3U] = 255U;
        }
    }
}

static void test_cursor_band_clamping_and_watcher(void) {
    rot_rect region = {.x = 100, .y = 200, .width = 400, .height = 400};

    /* Single centered pointer at 1.25x scale (frame_height = 500). */
    rot_cursor_pos s1 = {.x = 250, .y = 300, .valid = true};
    uint32_t y0 = 0U;
    uint32_t y1 = 0U;
    assert(rot_cursor_damaged_band(region, 500U, &s1, 1U, &y0, &y1));
    assert(y0 == 105U);
    assert(y1 == 175U);

    /* Two samples (before/after grab) span the union of both bands. */
    rot_cursor_pos moving[2] = {
        {.x = 250, .y = 300, .valid = true},
        {.x = 260, .y = 340, .valid = true},
    };
    assert(rot_cursor_damaged_band(region, 500U, moving, 2U, &y0, &y1));
    assert(y0 == 105U);
    assert(y1 == 225U);

    /* Clamping at top edge (hotspot just above region top, tail still enters). */
    rot_cursor_pos top_edge = {.x = 200, .y = 190, .valid = true};
    assert(rot_cursor_damaged_band(region, 400U, &top_edge, 1U, &y0, &y1));
    assert(y0 == 0U);
    assert(y1 == 30U);

    /* Clamping at bottom edge (hotspot just below region bottom, top margin still enters). */
    rot_cursor_pos bot_edge = {.x = 200, .y = 605, .valid = true};
    assert(rot_cursor_damaged_band(region, 400U, &bot_edge, 1U, &y0, &y1));
    assert(y0 == 389U);
    assert(y1 == 400U);

    /* Sideways margin boundary: BESIDE=40 included on left, excluded beyond. */
    rot_cursor_pos left_in = {.x = 60, .y = 300, .valid = true};
    rot_cursor_pos left_out = {.x = 59, .y = 300, .valid = true};
    rot_cursor_pos right_in = {.x = 539, .y = 300, .valid = true};
    rot_cursor_pos right_out = {.x = 540, .y = 300, .valid = true};
    assert(rot_cursor_damaged_band(region, 400U, &left_in, 1U, &y0, &y1));
    assert(!rot_cursor_damaged_band(region, 400U, &left_out, 1U, &y0, &y1));
    assert(rot_cursor_damaged_band(region, 400U, &right_in, 1U, &y0, &y1));
    assert(!rot_cursor_damaged_band(region, 400U, &right_out, 1U, &y0, &y1));

    /* Outside vertical margins returns false. */
    rot_cursor_pos far_above = {.x = 200, .y = 160, .valid = true};
    rot_cursor_pos far_below = {.x = 200, .y = 616, .valid = true};
    assert(!rot_cursor_damaged_band(region, 400U, &far_above, 1U, &y0, &y1));
    assert(!rot_cursor_damaged_band(region, 400U, &far_below, 1U, &y0, &y1));

    /* JSON parser accepts whitespace, negative coordinates, and rejects malformed payloads. */
    rot_cursor_pos parsed = {0};
    const char *ok_json = "\n{\n    \"x\": -120,\n    \"y\": 410\n}\n";
    assert(rot_cursor_parse_json(ok_json, strlen(ok_json), &parsed));
    assert(parsed.valid && parsed.x == -120 && parsed.y == 410);
    const char *bad_json = "{\"x\": 10}";
    assert(!rot_cursor_parse_json(bad_json, strlen(bad_json), &parsed));

    /* Watcher backs off permanently after 3 consecutive failures. */
    rot_cursor_watcher w = {0};
    rot_cursor_watcher_init_path(&w, "/tmp/rotulus-nonexistent-cursor.sock", 3U, 5);
    assert(w.enabled);
    assert(!rot_cursor_watcher_sample(&w).valid && w.enabled && w.silences == 1U);
    assert(!rot_cursor_watcher_sample(&w).valid && w.enabled && w.silences == 2U);
    assert(!rot_cursor_watcher_sample(&w).valid && !w.enabled && w.silences == 3U);
    assert(!rot_cursor_watcher_sample(&w).valid && !w.enabled && w.silences == 3U);

    /* Legacy capture.mask_cursor config key remains accepted without error. */
    const char *cfg_tmp = "/tmp/rotulus-test-legacy-config.toml";
    FILE *fp = fopen(cfg_tmp, "w");
    assert(fp != NULL);
    fputs("[capture]\nmask_cursor = false\nfps = 20\n", fp);
    fclose(fp);
    rot_config cfg = {0};
    char err_buf[128] = "";
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_OK);
    assert(fabs(cfg.fps - 20.0) < 1e-6);
    remove(cfg_tmp);
}

static void test_cursor_alignment_and_assembly_avoidance(void) {
    rot_image page = make_synthetic_page(480U, 900U, false, false);

    /* (b) Alignment ignores a synthetic cursor painted inside the damaged band. */
    rot_image prev = crop_rows(&page, 0U, 360U);
    rot_image curr = crop_rows(&page, 64U, 360U);
    /* Paint a high-contrast cursor sprite at the exact same screen band in both frames so
       unmasked correlation is pulled toward dy=0 while masked alignment recovers dy=64. */
    paint_cursor_sprite(&prev, 40U, 120U, 380U, 48U);
    paint_cursor_sprite(&curr, 40U, 120U, 380U, 48U);

    rot_align_result unmasked_res = {0};
    assert(rot_align_estimate(&prev, &curr, 0U, 0U, &unmasked_res) == ROT_OK);
    assert(unmasked_res.shift_y != 64);

    rot_align_result masked_res = {0};
    assert(rot_align_estimate_masked(&prev, &curr, 0U, 0U, 112U, 176U, 112U, 176U, &masked_res) == ROT_OK);
    assert(!masked_res.blank_frame);
    assert(masked_res.shift_y == 64);
    assert(masked_res.confidence > 0.90f);

    /* Also verify moving cursor in different vertical bands across frames. */
    rot_image curr_moved = crop_rows(&page, 64U, 360U);
    paint_cursor_sprite(&curr_moved, 100U, 220U, 260U, 48U);
    rot_align_result moved_res = {0};
    assert(rot_align_estimate_masked(&prev, &curr_moved, 0U, 0U, 112U, 176U, 212U, 276U, &moved_res) == ROT_OK);
    assert(!moved_res.blank_frame);
    assert(moved_res.shift_y == 64);
    assert(moved_res.confidence > 0.90f);

    rot_image_free(&prev);
    rot_image_free(&curr);
    rot_image_free(&curr_moved);

    /* (c) Assembly replaces cursor-painted rows with clean rows from adjacent frames. */
    rot_tracker_config cfg = rot_tracker_config_default();
    rot_tracker *tr = NULL;
    assert(rot_tracker_open(&cfg, &tr) == ROT_OK);

    rot_image f0 = crop_rows(&page, 0U, 360U);
    rot_image f1 = crop_rows(&page, 64U, 360U);
    rot_image f2 = crop_rows(&page, 128U, 360U);
    /* f0 damaged at doc [140, 172): f1 is clean there. */
    paint_cursor_sprite(&f0, 120U, 140U, 40U, 32U);
    /* f1 damaged at local [180, 212) (doc [244, 276)): both f0 and f2 are clean there. */
    paint_cursor_sprite(&f1, 160U, 180U, 40U, 32U);
    /* f2 damaged at local [60, 92) (doc [188, 220)): f1 is clean there (later damaged must not clobber earlier clean). */
    paint_cursor_sprite(&f2, 200U, 60U, 40U, 32U);

    assert(rot_tracker_push_masked(tr, &f0, 132U, 180U) == ROT_OK);
    assert(rot_tracker_push_masked(tr, &f1, 172U, 220U) == ROT_OK);
    assert(rot_tracker_push_masked(tr, &f2, 52U, 100U) == ROT_OK);

    rot_image assembled = {0};
    rot_gap *gaps = NULL;
    size_t gap_count = 0U;
    assert(rot_tracker_assemble(tr, &assembled, &gaps, &gap_count, NULL) == ROT_OK);
    assert(gap_count == 0U);
    assert(assembled.height == 128U + 360U);

    /* Every assembled row must match the clean source page with zero cursor pixels remaining. */
    for (uint32_t y = 0; y < assembled.height; ++y) {
        assert(memcmp(assembled.rgba + (size_t)y * assembled.stride, page.rgba + (size_t)y * page.stride,
                      (size_t)assembled.width * 4U) == 0);
    }

    free(gaps);
    rot_image_free(&assembled);
    rot_image_free(&f0);
    rot_image_free(&f1);
    rot_image_free(&f2);
    rot_tracker_close(tr);

    /* Fallback when every frame covering a row is damaged: row is still populated, never left blank. */
    assert(rot_tracker_open(&cfg, &tr) == ROT_OK);
    rot_image top_dmg = crop_rows(&page, 0U, 360U);
    rot_image next_clean = crop_rows(&page, 80U, 360U);
    paint_cursor_sprite(&top_dmg, 100U, 10U, 32U, 32U);
    assert(rot_tracker_push_masked(tr, &top_dmg, 4U, 48U) == ROT_OK);
    assert(rot_tracker_push_masked(tr, &next_clean, 0U, 0U) == ROT_OK);
    assert(rot_tracker_assemble(tr, &assembled, &gaps, &gap_count, NULL) == ROT_OK);
    assert(gap_count == 0U);
    assert(memcmp(assembled.rgba + (size_t)20U * assembled.stride, top_dmg.rgba + (size_t)20U * top_dmg.stride,
                  (size_t)assembled.width * 4U) == 0);

    free(gaps);
    rot_image_free(&assembled);
    rot_tracker_close(tr);

    /* Stationary duplicate frame with cursor moved away heals the initial keyframe's damaged band. */
    assert(rot_tracker_open(&cfg, &tr) == ROT_OK);
    rot_image top_clean = crop_rows(&page, 0U, 360U);
    assert(rot_tracker_push_masked(tr, &top_dmg, 4U, 48U) == ROT_OK);
    assert(rot_tracker_push_masked(tr, &top_clean, 0U, 0U) == ROT_OK);
    assert(rot_tracker_push_masked(tr, &next_clean, 0U, 0U) == ROT_OK);
    assert(rot_tracker_assemble(tr, &assembled, &gaps, &gap_count, NULL) == ROT_OK);
    assert(gap_count == 0U);
    for (uint32_t y = 0; y < assembled.height; ++y) {
        assert(memcmp(assembled.rgba + (size_t)y * assembled.stride, page.rgba + (size_t)y * page.stride,
                      (size_t)assembled.width * 4U) == 0);
    }

    free(gaps);
    rot_image_free(&assembled);
    rot_image_free(&top_dmg);
    rot_image_free(&top_clean);
    rot_image_free(&next_clean);
    rot_tracker_close(tr);
    rot_image_free(&page);
}

static void test_overlay_config_and_geometry(void) {
    assert(rot_overlay_strip_rgba(0xF6C17780U) == 0x8077C1F6U);

    uint32_t rgba = 0U;
    assert(rot_parse_hex_rgba("#F6C177", &rgba) && rgba == 0xF6C177FFU);
    assert(rot_parse_hex_rgba("31748F", &rgba) && rgba == 0x31748FFFU);
    assert(rot_parse_hex_rgba("#EB6F9280", &rgba) && rgba == 0xEB6F9280U);
    assert(rot_parse_hex_rgba("00FF00AA", &rgba) && rgba == 0x00FF00AAU);
    rgba = 0x12345678U;
    assert(!rot_parse_hex_rgba(NULL, &rgba) && rgba == 0x12345678U);
    assert(!rot_parse_hex_rgba("", &rgba));
    assert(!rot_parse_hex_rgba("#12345", &rgba));
    assert(!rot_parse_hex_rgba("#1234567", &rgba));
    assert(!rot_parse_hex_rgba("#GGGGGG", &rgba));
    assert(!rot_parse_hex_rgba("0x123456", &rgba));
    assert(!rot_parse_hex_rgba("+123456", &rgba));
    assert(!rot_parse_hex_rgba(" 12345", &rgba));
    assert(!rot_parse_hex_rgba("123456", NULL));

    uint32_t width = 0U;
    assert(rot_parse_overlay_width("1", &width) && width == 1U);
    assert(rot_parse_overlay_width("4", &width) && width == 4U);
    assert(rot_parse_overlay_width("64", &width) && width == 64U);
    width = 9U;
    assert(!rot_parse_overlay_width(NULL, &width) && width == 9U);
    assert(!rot_parse_overlay_width("", &width));
    assert(!rot_parse_overlay_width("0", &width));
    assert(!rot_parse_overlay_width("-3", &width));
    assert(!rot_parse_overlay_width("65", &width));
    assert(!rot_parse_overlay_width("4px", &width));
    assert(!rot_parse_overlay_width(" 4", &width));
    assert(!rot_parse_overlay_width("+4", &width));
    assert(!rot_parse_overlay_width("4", NULL));

    const char *cfg_tmp = "/tmp/rotulus-test-overlay-config.toml";
    FILE *fp = fopen(cfg_tmp, "w");
    assert(fp != NULL);
    fputs("[overlay]\nenabled = true\ncolor = \"#31748F80\" # accent\nwidth = 6\n", fp);
    fclose(fp);
    rot_config cfg = {0};
    char err_buf[128] = "";
    assert(rot_config_load(cfg_tmp, &cfg, err_buf, sizeof err_buf) == ROT_OK);
    assert(cfg.overlay_enabled && cfg.overlay_color_rgba == 0x31748F80U && cfg.overlay_width == 6U);
    remove(cfg_tmp);

    /* Interior region: 4 strips surround region with a 1px outward gap and no corner overlap. */
    rot_overlay_rect rects[ROT_OVERLAY_STRIP_COUNT];
    rot_rect interior = {.x = 100, .y = 200, .width = 300, .height = 400};
    assert(rot_overlay_compute_rects(interior, 4U, rects));
    assert(rects[0].x == 95 && rects[0].y == 195 && rects[0].width == 310 && rects[0].height == 4);
    assert(rects[1].x == 95 && rects[1].y == 601 && rects[1].width == 310 && rects[1].height == 4);
    assert(rects[2].x == 95 && rects[2].y == 199 && rects[2].width == 4 && rects[2].height == 402);
    assert(rects[3].x == 401 && rects[3].y == 199 && rects[3].width == 4 && rects[3].height == 402);

    /* Origin and near-zero coordinates keep negative offsets intact for Wayland subsurface clipping. */
    rot_rect origin = {.x = 0, .y = 0, .width = 100, .height = 80};
    assert(rot_overlay_compute_rects(origin, 4U, rects));
    assert(rects[0].x == -5 && rects[0].y == -5 && rects[0].width == 110 && rects[0].height == 4);
    assert(rects[1].x == -5 && rects[1].y == 81 && rects[1].width == 110 && rects[1].height == 4);
    assert(rects[2].x == -5 && rects[2].y == -1 && rects[2].width == 4 && rects[2].height == 82);
    assert(rects[3].x == 101 && rects[3].y == -1 && rects[3].width == 4 && rects[3].height == 82);

    rot_rect near_zero = {.x = 1, .y = 2, .width = 50, .height = 60};
    assert(rot_overlay_compute_rects(near_zero, 5U, rects));
    assert(rects[0].x == -5 && rects[0].y == -4 && rects[0].width == 62 && rects[0].height == 5);
    assert(rects[2].x == -5 && rects[2].y == 1 && rects[2].width == 5 && rects[2].height == 62);
    assert(rects[3].x == 52 && rects[3].y == 1 && rects[3].width == 5 && rects[3].height == 62);

    /* Invalid and overflowing geometries are rejected cleanly. */
    assert(!rot_overlay_compute_rects(origin, 0U, rects));
    assert(!rot_overlay_compute_rects((rot_rect){.x = 0, .y = 0, .width = 0U, .height = 10U}, 4U, rects));
    assert(!rot_overlay_compute_rects((rot_rect){.x = INT32_MIN, .y = 0, .width = 10U, .height = 10U}, 4U, rects));
    assert(!rot_overlay_compute_rects((rot_rect){.x = INT32_MAX, .y = 0, .width = 10U, .height = 10U}, 4U, rects));
    assert(!rot_overlay_compute_rects(origin, 4U, NULL));
}

static volatile sig_atomic_t g_test_last_sig = 0;

static void test_on_signal(int sig) {
    g_test_last_sig = sig;
}

static void sleep_ms(long ms) {
    struct timespec req = {
        .tv_sec = ms / 1000L,
        .tv_nsec = (ms % 1000L) * 1000000L,
    };
    nanosleep(&req, NULL);
}

static void write_text_file(const char *path, const char *content) {
    FILE *fp = fopen(path, "w");
    assert(fp != NULL);
    assert(fputs(content, fp) >= 0);
    assert(fclose(fp) == 0);
}

static bool file_exists(const char *path) {
    struct stat st = {0};
    return stat(path, &st) == 0;
}

static void read_fd_into_buf(int fd, char *buf, size_t cap) {
    if (cap == 0U) {
        return;
    }
    size_t total = 0U;
    while (total + 1U < cap) {
        ssize_t n = read(fd, buf + total, cap - 1U - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }
    buf[total] = '\0';
}

typedef struct fake_session_child {
    pid_t pid;
    int sig_fd;
} fake_session_child;

static fake_session_child spawn_fake_session_child(const char *rot_dir, bool claim_json, const char *phase,
                                                   const char *geometry) {
    int ready_pipe[2] = {-1, -1};
    int sig_pipe[2] = {-1, -1};
    assert(pipe(ready_pipe) == 0);
    assert(pipe(sig_pipe) == 0);

    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        close(ready_pipe[0]);
        close(sig_pipe[0]);
        g_test_last_sig = 0;
        struct sigaction sa = {0};
        sa.sa_handler = test_on_signal;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGUSR1, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);

        rot_session_handle h = {0};
        if (claim_json) {
            assert(rot_session_claim_at(rot_dir, phase, geometry, &h, NULL) == ROT_SESSION_OK);
        }
        char ok = '1';
        assert(write(ready_pipe[1], &ok, 1U) == 1);
        close(ready_pipe[1]);

        while (g_test_last_sig == 0) {
            pause();
        }
        int received = (int)g_test_last_sig;
        assert(write(sig_pipe[1], &received, sizeof received) == (ssize_t)sizeof received);
        close(sig_pipe[1]);
        if (claim_json) {
            rot_session_release(&h);
        }
        _exit(0);
    }

    close(ready_pipe[1]);
    close(sig_pipe[1]);
    char ok = 0;
    assert(read(ready_pipe[0], &ok, 1U) == 1 && ok == '1');
    close(ready_pipe[0]);
    return (fake_session_child){.pid = pid, .sig_fd = sig_pipe[0]};
}

static int reap_fake_session_child(fake_session_child *child) {
    int received = 0;
    ssize_t n = read(child->sig_fd, &received, sizeof received);
    close(child->sig_fd);
    child->sig_fd = -1;
    assert(n == (ssize_t)sizeof received);
    int status = 0;
    while (waitpid(child->pid, &status, 0) < 0 && errno == EINTR) {
    }
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return received;
}

static int run_rotulus_cli(const char *xdg_dir, const char *path_override, const char *const argv[], char *out_buf,
                           size_t out_cap, char *err_buf, size_t err_cap) {
    char out_tmpl[] = "/tmp/rotulus-cli-out-XXXXXX";
    char err_tmpl[] = "/tmp/rotulus-cli-err-XXXXXX";
    int out_fd = mkstemp(out_tmpl);
    int err_fd = mkstemp(err_tmpl);
    assert(out_fd >= 0 && err_fd >= 0);

    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        char arg_storage[16][256];
        char *exec_argv[16] = {0};
        size_t argc = 0U;
        while (argv[argc] != NULL) {
            assert(argc + 1U < sizeof exec_argv / sizeof *exec_argv);
            int n = snprintf(arg_storage[argc], sizeof arg_storage[argc], "%s", argv[argc]);
            assert(n >= 0 && (size_t)n < sizeof arg_storage[argc]);
            exec_argv[argc] = arg_storage[argc];
            argc += 1U;
        }
        exec_argv[argc] = NULL;

        assert(setenv("XDG_RUNTIME_DIR", xdg_dir, 1) == 0);
        unsetenv("WAYLAND_DISPLAY");
        unsetenv("HYPRLAND_INSTANCE_SIGNATURE");
        if (path_override != NULL) {
            assert(setenv("PATH", path_override, 1) == 0);
        }
        assert(dup2(out_fd, STDOUT_FILENO) >= 0);
        assert(dup2(err_fd, STDERR_FILENO) >= 0);
        close(out_fd);
        close(err_fd);
        execv("./build/rotulus", exec_argv);
        _exit(127);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }

    lseek(out_fd, 0, SEEK_SET);
    lseek(err_fd, 0, SEEK_SET);
    read_fd_into_buf(out_fd, out_buf, out_cap);
    read_fd_into_buf(err_fd, err_buf, err_cap);
    close(out_fd);
    close(err_fd);
    unlink(out_tmpl);
    unlink(err_tmpl);
    assert(WIFEXITED(status));
    return WEXITSTATUS(status);
}

static void cleanup_session_dir(const char *rot_dir) {
    char path[4096];
    snprintf(path, sizeof path, "%s/session.json", rot_dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/session.pid", rot_dir);
    unlink(path);
    snprintf(path, sizeof path, "%s/session.lock", rot_dir);
    unlink(path);
    rmdir(rot_dir);
}

static void test_session_json_and_lifecycle(void) {
    rot_session_info src = {
        .pid = 4242,
        .phase = "capturing",
        .geometry = "100,200 800x600",
        .has_geometry = true,
        .started_at_ms = 1797804430000LL,
    };
    char buf[512];
    FILE *fp = fmemopen(buf, sizeof buf, "w");
    assert(fp != NULL);
    rot_session_write_json(fp, &src);
    assert(fclose(fp) == 0);

    rot_session_info parsed = {0};
    assert(rot_session_parse_json(buf, strlen(buf), &parsed));
    assert(parsed.pid == 4242);
    assert(strcmp(parsed.phase, "capturing") == 0);
    assert(parsed.has_geometry && strcmp(parsed.geometry, "100,200 800x600") == 0);
    assert(parsed.started_at_ms == 1797804430000LL);

    src.has_geometry = false;
    src.geometry[0] = '\0';
    snprintf(src.phase, sizeof src.phase, "selecting");
    fp = fmemopen(buf, sizeof buf, "w");
    assert(fp != NULL);
    rot_session_write_json(fp, &src);
    assert(fclose(fp) == 0);
    assert(strstr(buf, "\"geometry\": null") != NULL);
    assert(rot_session_parse_json(buf, strlen(buf), &parsed));
    assert(strcmp(parsed.phase, "selecting") == 0 && !parsed.has_geometry && parsed.geometry[0] == '\0');

    src.has_geometry = true;
    snprintf(src.geometry, sizeof src.geometry, "a\"b\\c");
    fp = fmemopen(buf, sizeof buf, "w");
    assert(fp != NULL);
    rot_session_write_json(fp, &src);
    assert(fclose(fp) == 0);
    assert(rot_session_parse_json(buf, strlen(buf), &parsed));
    assert(parsed.has_geometry && strcmp(parsed.geometry, "a\"b\\c") == 0);

    rot_session_info sentinel = {.pid = 77, .phase = "keep", .geometry = "1,2 3x4", .has_geometry = true};
    parsed = sentinel;
    const char *bad_payloads[] = {
        "{}",
        "{\"schema\": \"wrong\", \"pid\": 1, \"phase\": \"capturing\"}",
        "{\"schema\": \"rotulus/session-1\", \"pid\": 0, \"phase\": \"capturing\"}",
        "{\"schema\": \"rotulus/session-1\", \"pid\": -5, \"phase\": \"capturing\"}",
        "{\"schema\": \"rotulus/session-1\", \"pid\": 5}",
        "{\"schema\": \"rotulus/session-1\", \"pid\": 5, \"phase\": \"capturing\", \"started_at\": 1.5}",
        "{\"schema\": \"rotulus/session-1\", \"pid\": 5, \"phase\": \"capturing\", \"extra\": 1}",
        "{\"schema\": \"rotulus/session-1\", \"pid\": 5, \"phase\": \"capturing\"} trailing",
    };
    for (size_t i = 0U; i < sizeof bad_payloads / sizeof *bad_payloads; ++i) {
        assert(!rot_session_parse_json(bad_payloads[i], strlen(bad_payloads[i]), &parsed));
        assert(parsed.pid == sentinel.pid && strcmp(parsed.phase, sentinel.phase) == 0);
    }

    char xdg_tmpl[] = "/tmp/rotulus-sess-life-XXXXXX";
    assert(mkdtemp(xdg_tmpl) != NULL);
    char rot_dir[512];
    snprintf(rot_dir, sizeof rot_dir, "%s/rotulus", xdg_tmpl);
    char json_path[640];
    char pid_path[640];
    snprintf(json_path, sizeof json_path, "%s/session.json", rot_dir);
    snprintf(pid_path, sizeof pid_path, "%s/session.pid", rot_dir);

    /* Reading a nonexistent runtime dir returns NONE without creating it. */
    rot_session_info info = {0};
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_NONE);
    assert(!file_exists(rot_dir));

    rot_session_handle h = {0};
    assert(rot_session_claim_at(rot_dir, "selecting", NULL, &h, NULL) == ROT_SESSION_OK);
    assert(file_exists(json_path) && file_exists(pid_path));
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_OK);
    assert(info.pid == getpid());
    assert(strcmp(info.phase, "selecting") == 0);
    assert(!info.has_geometry);
    assert(info.started_at_ms > 0);
    int64_t initial_started = info.started_at_ms;

    assert(rot_session_update(&h, "capturing", "10,20 300x400") == ROT_SESSION_OK);
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_OK);
    assert(strcmp(info.phase, "capturing") == 0);
    assert(info.has_geometry && strcmp(info.geometry, "10,20 300x400") == 0);
    assert(info.started_at_ms == initial_started);

    assert(rot_session_update(&h, "assembling", "10,20 300x400") == ROT_SESSION_OK);
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_OK);
    assert(strcmp(info.phase, "assembling") == 0);
    assert(info.started_at_ms == initial_started);

    rot_session_release(&h);
    rot_session_release(&h);
    assert(!file_exists(json_path) && !file_exists(pid_path));
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_NONE);

    cleanup_session_dir(rot_dir);
    rmdir(xdg_tmpl);
}

static void test_session_conflict_stale_and_ownership(void) {
    char xdg_tmpl[] = "/tmp/rotulus-sess-conf-XXXXXX";
    assert(mkdtemp(xdg_tmpl) != NULL);
    char rot_dir[512];
    snprintf(rot_dir, sizeof rot_dir, "%s/rotulus", xdg_tmpl);
    char json_path[640];
    char pid_path[640];
    snprintf(json_path, sizeof json_path, "%s/session.json", rot_dir);
    snprintf(pid_path, sizeof pid_path, "%s/session.pid", rot_dir);

    fake_session_child child = spawn_fake_session_child(rot_dir, true, "capturing", "5,10 200x300");

    rot_session_handle h = {0};
    pid_t conflict = 0;
    assert(rot_session_claim_at(rot_dir, "starting", "0,0 50x50", &h, &conflict) == ROT_SESSION_CONFLICT);
    assert(conflict == child.pid);

    /* Releasing or updating with a different owner PID must leave the active session intact. */
    rot_session_handle forged = {.owner_pid = getpid(), .started_at_ms = 1, .active = true};
    snprintf(forged.dir, sizeof forged.dir, "%s", rot_dir);
    assert(rot_session_update(&forged, "assembling", "0,0 1x1") == ROT_SESSION_CONFLICT);
    rot_session_release(&forged);
    assert(file_exists(json_path) && file_exists(pid_path));
    rot_session_info info = {0};
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_OK && info.pid == child.pid);

    /* Ownership check applies independently to session.json and session.pid. */
    char my_pid_buf[32];
    snprintf(my_pid_buf, sizeof my_pid_buf, "%ld\n", (long)getpid());
    write_text_file(pid_path, my_pid_buf);
    forged.active = true;
    rot_session_release(&forged);
    assert(file_exists(json_path));
    assert(!file_exists(pid_path));

    assert(kill(child.pid, SIGTERM) == 0);
    assert(reap_fake_session_child(&child) == SIGTERM);
    pid_t dead_pid = child.pid;

    /* Dead PID files are cleaned up and reclaimed cleanly. */
    char stale_buf[256];
    snprintf(stale_buf, sizeof stale_buf,
             "{\"schema\": \"rotulus/session-1\", \"pid\": %ld, \"phase\": \"capturing\", "
             "\"geometry\": null, \"started_at\": 100}\n",
             (long)dead_pid);
    write_text_file(json_path, stale_buf);
    snprintf(stale_buf, sizeof stale_buf, "%ld\n", (long)dead_pid);
    write_text_file(pid_path, stale_buf);
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_NONE);
    assert(!file_exists(json_path) && !file_exists(pid_path));

    snprintf(stale_buf, sizeof stale_buf,
             "{\"schema\": \"rotulus/session-1\", \"pid\": %ld, \"phase\": \"selecting\", "
             "\"geometry\": null, \"started_at\": 100}\n",
             (long)dead_pid);
    write_text_file(json_path, stale_buf);
    assert(rot_session_claim_at(rot_dir, "starting", "1,2 30x40", &h, &conflict) == ROT_SESSION_OK);
    assert(conflict == 0);
    rot_session_release(&h);

    /* Zombie PID is treated as stale and reclaimed before waitpid. */
    pid_t zpid = fork();
    assert(zpid >= 0);
    if (zpid == 0) {
        _exit(0);
    }
    char zstat_path[64];
    snprintf(zstat_path, sizeof zstat_path, "/proc/%ld/stat", (long)zpid);
    for (int i = 0; i < 100 && rot_session_pid_alive(zpid); ++i) {
        sleep_ms(10);
    }
    assert(!rot_session_pid_alive(zpid));
    snprintf(stale_buf, sizeof stale_buf,
             "{\"schema\": \"rotulus/session-1\", \"pid\": %ld, \"phase\": \"capturing\", "
             "\"geometry\": null, \"started_at\": 100}\n",
             (long)zpid);
    write_text_file(json_path, stale_buf);
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_NONE);
    assert(!file_exists(json_path));
    int zstatus = 0;
    while (waitpid(zpid, &zstatus, 0) < 0 && errno == EINTR) {
    }

    /* Legacy session.pid-only fallback and stale session.json alongside live session.pid. */
    fake_session_child legacy = spawn_fake_session_child(rot_dir, false, "capturing", NULL);
    snprintf(stale_buf, sizeof stale_buf, "%ld\n", (long)legacy.pid);
    write_text_file(pid_path, stale_buf);
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_OK);
    assert(info.pid == legacy.pid && strcmp(info.phase, "capturing") == 0 && !info.has_geometry &&
           info.started_at_ms > 0);
    assert(rot_session_claim_at(rot_dir, "starting", "1,2 3x4", &h, &conflict) == ROT_SESSION_CONFLICT);
    assert(conflict == legacy.pid);

    snprintf(stale_buf, sizeof stale_buf,
             "{\"schema\": \"rotulus/session-1\", \"pid\": %ld, \"phase\": \"capturing\", "
             "\"geometry\": null, \"started_at\": 100}\n",
             (long)dead_pid);
    write_text_file(json_path, stale_buf);
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_OK && info.pid == legacy.pid);
    assert(!file_exists(json_path));

    assert(kill(legacy.pid, SIGTERM) == 0);
    assert(reap_fake_session_child(&legacy) == SIGTERM);
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_NONE);
    assert(!file_exists(pid_path));

    /* Corrupt session.json without session.pid is removed cleanly. */
    write_text_file(json_path, "{not valid json");
    assert(rot_session_read_at(rot_dir, &info) == ROT_SESSION_NONE);
    assert(!file_exists(json_path));

    cleanup_session_dir(rot_dir);
    rmdir(xdg_tmpl);
}

static void test_session_cli_commands(void) {
    assert(access("./build/rotulus", X_OK) == 0);

    char xdg_tmpl[] = "/tmp/rotulus-sess-cli-XXXXXX";
    assert(mkdtemp(xdg_tmpl) != NULL);
    char rot_dir[512];
    snprintf(rot_dir, sizeof rot_dir, "%s/rotulus", xdg_tmpl);
    char json_path[640];
    char pid_path[640];
    snprintf(json_path, sizeof json_path, "%s/session.json", rot_dir);
    snprintf(pid_path, sizeof pid_path, "%s/session.pid", rot_dir);

    char out_buf[1024];
    char err_buf[1024];

    /* Idle status, finish, cancel exit 1 without creating runtime dir. */
    const char *status_argv[] = {"rotulus", "status", NULL};
    const char *finish_argv[] = {"rotulus", "finish", NULL};
    const char *cancel_argv[] = {"rotulus", "cancel", NULL};
    const char *toggle_argv[] = {"rotulus", "scroll", NULL};
    assert(run_rotulus_cli(xdg_tmpl, NULL, status_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 1);
    assert(strcmp(out_buf, "no active scroll capture\n") == 0);
    assert(!file_exists(rot_dir));
    assert(run_rotulus_cli(xdg_tmpl, NULL, finish_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 1);
    assert(strcmp(out_buf, "no active scroll capture\n") == 0);
    assert(run_rotulus_cli(xdg_tmpl, NULL, cancel_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 1);
    assert(strcmp(out_buf, "no active scroll capture\n") == 0);

    /* Detached --no-session is rejected with exit 2. */
    const char *bad_no_sess[] = {"rotulus", "scroll", "--no-session", NULL};
    assert(run_rotulus_cli(xdg_tmpl, NULL, bad_no_sess, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 2);

    /* Active foreground session: status, conflict exit 3, --no-session bypass, toggle scroll finishes it. */
    fake_session_child fg1 = spawn_fake_session_child(rot_dir, true, "capturing", "100,200 800x600");
    assert(run_rotulus_cli(xdg_tmpl, NULL, status_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    rot_session_info parsed = {0};
    assert(rot_session_parse_json(out_buf, strlen(out_buf), &parsed));
    assert(parsed.pid == fg1.pid && strcmp(parsed.phase, "capturing") == 0 && parsed.has_geometry &&
           strcmp(parsed.geometry, "100,200 800x600") == 0 && parsed.started_at_ms > 0);

    char expected_conflict[128];
    snprintf(expected_conflict, sizeof expected_conflict, "rotulus: scroll capture already active (pid %ld)\n",
             (long)fg1.pid);
    const char *fg_conflict[] = {"rotulus", "scroll", "--foreground", "--geometry", "0,0 100x100", NULL};
    assert(run_rotulus_cli(xdg_tmpl, NULL, fg_conflict, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 3);
    assert(strcmp(err_buf, expected_conflict) == 0);

    const char *dur_conflict[] = {"rotulus", "scroll", "--duration", "0.1", "--geometry", "0,0 100x100", NULL};
    assert(run_rotulus_cli(xdg_tmpl, NULL, dur_conflict, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 3);
    assert(strcmp(err_buf, expected_conflict) == 0);

    const char *no_sess_fg[] = {"rotulus", "scroll", "--foreground", "--no-session", "--geometry", "0,0 100x100", NULL};
    assert(run_rotulus_cli(xdg_tmpl, NULL, no_sess_fg, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 2);
    assert(run_rotulus_cli(xdg_tmpl, NULL, status_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);

    assert(run_rotulus_cli(xdg_tmpl, NULL, toggle_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(reap_fake_session_child(&fg1) == SIGUSR1);
    assert(run_rotulus_cli(xdg_tmpl, NULL, status_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 1);

    /* Explicit rotulus finish sends SIGUSR1 to a live foreground session. */
    fake_session_child fg2 = spawn_fake_session_child(rot_dir, true, "capturing", "50,60 400x300");
    assert(run_rotulus_cli(xdg_tmpl, NULL, finish_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(reap_fake_session_child(&fg2) == SIGUSR1);

    /* Selecting phase reports null geometry and rotulus cancel sends SIGTERM. */
    fake_session_child fg3 = spawn_fake_session_child(rot_dir, true, "selecting", NULL);
    assert(run_rotulus_cli(xdg_tmpl, NULL, status_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(strstr(out_buf, "\"geometry\": null") != NULL);
    assert(rot_session_parse_json(out_buf, strlen(out_buf), &parsed));
    assert(parsed.pid == fg3.pid && strcmp(parsed.phase, "selecting") == 0 && !parsed.has_geometry);
    assert(run_rotulus_cli(xdg_tmpl, NULL, cancel_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(reap_fake_session_child(&fg3) == SIGTERM);

    /* Stale session.json is cleaned up by rotulus status. */
    char stale_buf[256];
    snprintf(stale_buf, sizeof stale_buf,
             "{\"schema\": \"rotulus/session-1\", \"pid\": %ld, \"phase\": \"capturing\", "
             "\"geometry\": null, \"started_at\": 100}\n",
             (long)fg3.pid);
    write_text_file(json_path, stale_buf);
    snprintf(stale_buf, sizeof stale_buf, "%ld\n", (long)fg3.pid);
    write_text_file(pid_path, stale_buf);
    assert(run_rotulus_cli(xdg_tmpl, NULL, status_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 1);
    assert(!file_exists(json_path) && !file_exists(pid_path));

    /* Legacy session.pid-only session is visible to rotulus status and finished by rotulus finish. */
    fake_session_child legacy_cli = spawn_fake_session_child(rot_dir, false, "capturing", NULL);
    snprintf(stale_buf, sizeof stale_buf, "%ld\n", (long)legacy_cli.pid);
    write_text_file(pid_path, stale_buf);
    assert(run_rotulus_cli(xdg_tmpl, NULL, status_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(rot_session_parse_json(out_buf, strlen(out_buf), &parsed));
    assert(parsed.pid == legacy_cli.pid && strcmp(parsed.phase, "capturing") == 0 && !parsed.has_geometry);
    assert(run_rotulus_cli(xdg_tmpl, NULL, finish_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(reap_fake_session_child(&legacy_cli) == SIGUSR1);
    unlink(pid_path);

    /* Detached scroll claims session before parent exits, visible immediately to status and cancelled cleanly. */
    char bin_dir[512];
    char slurp_path[640];
    char slurp_pid_path[640];
    snprintf(bin_dir, sizeof bin_dir, "%s/bin", xdg_tmpl);
    snprintf(slurp_path, sizeof slurp_path, "%s/slurp", bin_dir);
    snprintf(slurp_pid_path, sizeof slurp_pid_path, "%s/slurp.pid", xdg_tmpl);
    assert(mkdir(bin_dir, 0700) == 0);
    char slurp_script[1024];
    snprintf(slurp_script, sizeof slurp_script, "#!/bin/sh\necho $$ > '%s'\nexec sleep 30\n", slurp_pid_path);
    write_text_file(slurp_path, slurp_script);
    assert(chmod(slurp_path, 0755) == 0);

    const char *orig_path = getenv("PATH");
    char custom_path[4096];
    snprintf(custom_path, sizeof custom_path, "%s:%s", bin_dir, orig_path != NULL ? orig_path : "/usr/bin:/bin");
    assert(run_rotulus_cli(xdg_tmpl, custom_path, toggle_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(run_rotulus_cli(xdg_tmpl, custom_path, status_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    assert(rot_session_parse_json(out_buf, strlen(out_buf), &parsed));
    assert(strcmp(parsed.phase, "selecting") == 0 && !parsed.has_geometry);
    /* Let fake slurp record its pid before cancelling so we can assert it exits cleanly too. */
    for (int i = 0; i < 100 && !file_exists(slurp_pid_path); ++i) {
        sleep_ms(10);
    }
    assert(run_rotulus_cli(xdg_tmpl, custom_path, cancel_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf) == 0);
    int idle_rc = 0;
    for (int i = 0; i < 200; ++i) {
        idle_rc = run_rotulus_cli(xdg_tmpl, custom_path, status_argv, out_buf, sizeof out_buf, err_buf, sizeof err_buf);
        if (idle_rc == 1) {
            break;
        }
        sleep_ms(10);
    }
    assert(idle_rc == 1);
    if (file_exists(slurp_pid_path)) {
        FILE *sfp = fopen(slurp_pid_path, "r");
        assert(sfp != NULL);
        long spid = 0;
        assert(fscanf(sfp, "%ld", &spid) == 1 && spid > 0);
        fclose(sfp);
        for (int i = 0; i < 100 && rot_session_pid_alive((pid_t)spid); ++i) {
            sleep_ms(10);
        }
        assert(!rot_session_pid_alive((pid_t)spid));
        unlink(slurp_pid_path);
    }

    unlink(slurp_path);
    rmdir(bin_dir);
    cleanup_session_dir(rot_dir);
    rmdir(xdg_tmpl);
}

int main(void) {
    test_strips_blank_dividers_and_overlap();
    test_align_light_dark_and_tracker_gaps();
    test_pixel_conversion_and_png_roundtrip();
    test_cursor_band_clamping_and_watcher();
    test_cursor_alignment_and_assembly_avoidance();
    test_overlay_config_and_geometry();
    test_session_json_and_lifecycle();
    test_session_conflict_stale_and_ownership();
    test_session_cli_commands();
    puts("test_rotulus: OK");
    return 0;
}
