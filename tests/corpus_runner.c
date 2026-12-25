#define _POSIX_C_SOURCE 200809L

#include "engine/page.h"
#include "rotulus/rotulus.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct corpus_case {
    const char *name;
    uint32_t frames;
    uint32_t expected_height;
    uint32_t expected_gaps;
    uint32_t tol_px;
} corpus_case;

static const corpus_case CASES[] = {
    {"01_light_article", 25U, 2300U, 0U, 0U},
    {"02_dark_terminal", 26U, 2250U, 0U, 0U},
    {"03_mixed_polarity_code", 25U, 2440U, 0U, 0U},
    {"04_sticky_header_footer", 25U, 2220U, 0U, 0U},
    {"05_fast_flick", 13U, 2940U, 0U, 0U},
    {"06_repeating_list", 31U, 1560U, 0U, 0U},
    {"07_overshoot_bounce", 13U, 1140U, 0U, 0U},
    {"08_fractional_125_subpixel", 13U, 1386U, 0U, 2U},
    {"09_tall_blank_gap_and_loss", 7U, 1300U, 1U, 0U},
    {"10_dense_vertical_dividers", 21U, 2100U, 0U, 0U},
};

static double now_ms(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static bool verify_source_readable(const rot_row_source *src) {
    if (src->width == 0U || src->height == 0U || src->read == NULL) {
        return false;
    }
    uint8_t *row = malloc((size_t)src->width * 4U);
    if (row == NULL) {
        return false;
    }
    rot_status st0 = src->read(src->context, 0U, 1U, row, (size_t)src->width * 4U);
    rot_status st1 = src->read(src->context, src->height - 1U, 1U, row, (size_t)src->width * 4U);
    free(row);
    return st0 == ROT_OK && st1 == ROT_OK;
}

static bool run_case(const char *root, const corpus_case *tc) {
    rot_page_config cfg = {0};
    rot_page *page = NULL;
    if (rot_page_open(&cfg, &page) != ROT_OK) {
        fprintf(stderr, "FAIL %s: rot_page_open failed\n", tc->name);
        return false;
    }

    double t0 = now_ms();
    for (uint32_t i = 0U; i < tc->frames; ++i) {
        char path[4096];
        snprintf(path, sizeof path, "%s/%s/frame-%04u.png", root, tc->name, i);
        rot_image img = {0};
        rot_status st = rot_png_read(path, &img);
        if (st != ROT_OK) {
            fprintf(stderr, "FAIL %s: could not read %s (%s)\n", tc->name, path, rot_status_name(st));
            rot_page_close(page);
            return false;
        }
        rot_frame frame = {
            .width = img.width,
            .height = img.height,
            .stride = img.stride,
            .pixels = img.rgba,
            .bgr = false,
        };
        rot_page_step step = {0};
        st = rot_page_add(page, &frame, &step);
        rot_image_free(&img);
        if (st != ROT_OK) {
            fprintf(stderr, "FAIL %s: rot_page_add frame %u failed (%s)\n", tc->name, i, rot_status_name(st));
            rot_page_close(page);
            return false;
        }
    }

    rot_row_source src = {0};
    rot_status st = rot_page_finish(page, false, 1.0, &src);
    double elapsed = now_ms() - t0;

    size_t part_count = 0U;
    (void)rot_page_parts(page, &part_count);
    rot_page_stats stats = rot_page_statistics(page);
    size_t gaps = (part_count > 0U) ? (part_count - 1U) : 0U;

    bool ok = (st == ROT_OK) && (gaps == tc->expected_gaps) && verify_source_readable(&src);
    int err_px = (st == ROT_OK) ? ((int)src.height - (int)tc->expected_height) : 999999;
    if (abs(err_px) > (int)tc->tol_px) {
        ok = false;
    }
    printf("%s  %-28s  frames=%2u  h=%4u (exp %4u, err=%+3d)  gaps=%zu (exp %u)  exact=%u approx=%u lost=%u fixed=%u  "
           "%.1f ms (%.2f ms/f)\n",
           ok ? "PASS" : "FAIL", tc->name, tc->frames, src.height, tc->expected_height, err_px, gaps, tc->expected_gaps,
           stats.exact, stats.approximate, stats.lost, stats.fixed_cells, elapsed, elapsed / (double)tc->frames);
    rot_page_close(page);
    return ok;
}

int main(void) {
    const char *cache = getenv("XDG_CACHE_HOME");
    char root[2048];
    if (cache != NULL && cache[0] != '\0') {
        snprintf(root, sizeof root, "%s/scrollshot-corpus", cache);
    } else {
        const char *home = getenv("HOME");
        snprintf(root, sizeof root, "%s/.cache/scrollshot-corpus", home != NULL ? home : ".");
    }

    int failures = 0;
    for (size_t c = 0U; c < sizeof CASES / sizeof *CASES; ++c) {
        if (!run_case(root, &CASES[c])) {
            failures += 1;
        }
    }

    if (failures > 0) {
        fprintf(stderr, "corpus_runner: %d/%zu sessions FAILED\n", failures, sizeof CASES / sizeof *CASES);
        return 1;
    }
    puts("corpus_runner: ALL 10 SESSIONS PASSED");
    return 0;
}
