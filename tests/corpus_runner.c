#define _POSIX_C_SOURCE 200809L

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
    {"01_light_article", 25U, 2300U, 0U, 12U},
    {"02_dark_terminal", 26U, 2250U, 0U, 12U},
    {"03_mixed_polarity_code", 25U, 2440U, 0U, 12U},
    {"04_sticky_header_footer", 25U, 2220U, 0U, 16U},
    {"05_fast_flick", 13U, 2940U, 0U, 16U},
    {"06_repeating_list", 31U, 1560U, 0U, 36U},
    {"07_overshoot_bounce", 13U, 1140U, 0U, 12U},
    {"08_fractional_125_subpixel", 13U, 1386U, 0U, 16U},
    {"09_tall_blank_gap_and_loss", 7U, 1300U, 1U, 40U},
    {"10_dense_vertical_dividers", 21U, 2100U, 0U, 12U},
};

static double now_ms(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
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
    for (size_t c = 0; c < sizeof CASES / sizeof *CASES; ++c) {
        const corpus_case *tc = &CASES[c];
        rot_tracker_config cfg = rot_tracker_config_default();
        rot_tracker *tr = NULL;
        if (rot_tracker_open(&cfg, &tr) != ROT_OK) {
            fprintf(stderr, "failed to open tracker\n");
            return 1;
        }

        double t0 = now_ms();
        for (uint32_t i = 0; i < tc->frames; ++i) {
            char path[4096];
            snprintf(path, sizeof path, "%s/%s/frame-%04u.png", root, tc->name, i);
            rot_image frame = {0};
            rot_status st = rot_png_read(path, &frame);
            if (st != ROT_OK) {
                fprintf(stderr, "FAIL %s: could not read %s (%s)\n", tc->name, path, rot_status_name(st));
                rot_tracker_close(tr);
                return 1;
            }
            st = rot_tracker_push(tr, &frame, false);
            rot_image_free(&frame);
            if (st != ROT_OK) {
                fprintf(stderr, "FAIL %s: push frame %u failed (%s)\n", tc->name, i, rot_status_name(st));
                rot_tracker_close(tr);
                return 1;
            }
        }
        rot_image out = {0};
        rot_gap *gaps = NULL;
        size_t gap_count = 0;
        rot_tracker_stats stats = {0};
        rot_status st = rot_tracker_assemble(tr, &out, &gaps, &gap_count, &stats);
        double elapsed = now_ms() - t0;

        bool ok = (st == ROT_OK) && (gap_count == tc->expected_gaps);
        int err_px = (st == ROT_OK) ? ((int)out.height - (int)tc->expected_height) : 999999;
        if (abs(err_px) > (int)tc->tol_px) {
            ok = false;
        }
        printf(
            "%s  %-28s  frames=%2u  h=%4u (exp %4u, err=%+3d)  gaps=%zu (exp %u)  sticky=%u/%u  %.1f ms (%.2f ms/f)\n",
            ok ? "PASS" : "FAIL", tc->name, tc->frames, out.height, tc->expected_height, err_px, gap_count,
            tc->expected_gaps, stats.sticky_top, stats.sticky_bottom, elapsed, elapsed / (double)tc->frames);
        if (!ok) {
            failures += 1;
        }
        free(gaps);
        rot_image_free(&out);
        rot_tracker_close(tr);
    }

    if (failures > 0) {
        fprintf(stderr, "corpus_runner: %d/%zu sessions FAILED\n", failures, sizeof CASES / sizeof *CASES);
        return 1;
    }
    puts("corpus_runner: ALL 10 SESSIONS PASSED");
    return 0;
}
