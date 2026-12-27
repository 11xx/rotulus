#define _POSIX_C_SOURCE 200809L

#include "engine/page.h"
#include "rotulus/rotulus.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

static bool verify_source_pixels(const rot_row_source *src) {
    if (src->width == 0U || src->height == 0U || src->read == NULL) {
        return false;
    }
    size_t stride = (size_t)src->width * 4U;
    uint8_t *row = malloc(stride);
    if (row == NULL) {
        return false;
    }
    uint32_t step = src->height > 64U ? (src->height / 64U) : 1U;
    bool have_color = false;
    uint8_t first_rgb[3] = {0};
    bool non_blank = false;
    bool ok = true;

    for (uint32_t y = 0U; y < src->height;) {
        if (src->read(src->context, y, 1U, row, stride) != ROT_OK) {
            ok = false;
            break;
        }
        for (uint32_t x = 0U; x < src->width; ++x) {
            const uint8_t *p = row + (size_t)x * 4U;
            if (p[3] != 255U && !(src->has_unseen && p[3] == 0U)) {
                ok = false;
                break;
            }
            if (p[3] == 255U) {
                if (!have_color) {
                    first_rgb[0] = p[0];
                    first_rgb[1] = p[1];
                    first_rgb[2] = p[2];
                    have_color = true;
                } else if (p[0] != first_rgb[0] || p[1] != first_rgb[1] || p[2] != first_rgb[2]) {
                    non_blank = true;
                }
            }
        }
        if (!ok || y + 1U == src->height) {
            break;
        }
        y = (y + step < src->height) ? (y + step) : (src->height - 1U);
    }
    free(row);
    return ok && have_color && non_blank;
}

static bool verify_marks(const rot_row_source *src, const rot_page_part *parts, size_t part_count,
                         uint32_t expected_gaps) {
    if (expected_gaps == 0U) {
        return true;
    }
    rot_mark_found *found = NULL;
    size_t found_count = 0U;
    if (rot_marks_find(src, &found, &found_count) != ROT_OK) {
        return false;
    }
    bool ok = (found_count == expected_gaps);
    for (size_t k = 1U; ok && k < part_count; ++k) {
        if (found[k - 1U].rows.y0 != parts[k].mark_y ||
            found[k - 1U].rows.y1 != parts[k].mark_y + parts[k].mark_height ||
            found[k - 1U].mark.break_number != (uint32_t)k || found[k - 1U].mark.break_count != expected_gaps) {
            ok = false;
        }
    }
    rot_marks_free(found);
    return ok;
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
        int pn = snprintf(path, sizeof path, "%s/%s/frame-%04u.png", root, tc->name, i);
        if (pn <= 0 || (size_t)pn >= sizeof path) {
            fprintf(stderr, "FAIL %s: frame path too long\n", tc->name);
            rot_page_close(page);
            return false;
        }
        rot_image img = {0};
        rot_status st = rot_png_read(path, &img);
        if (st != ROT_OK) {
            fprintf(stderr, "FAIL %s: could not read frame %u (%s)\n", tc->name, i, rot_status_name(st));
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
    rot_status st = rot_page_finish(page, true, 1.0, &src);
    double elapsed = now_ms() - t0;

    size_t part_count = 0U;
    const rot_page_part *parts = rot_page_parts(page, &part_count);
    rot_page_stats stats = rot_page_statistics(page);
    size_t gaps = (part_count > 0U) ? (part_count - 1U) : 0U;

    uint32_t mark_rows = 0U;
    for (size_t k = 0U; k < part_count; ++k) {
        mark_rows += parts[k].mark_height;
    }
    uint32_t content_h = (src.height >= mark_rows) ? (src.height - mark_rows) : 0U;

    bool ok = (st == ROT_OK) && (gaps == tc->expected_gaps) && verify_source_pixels(&src) &&
              verify_marks(&src, parts, part_count, tc->expected_gaps);
    int err_px = (st == ROT_OK) ? ((int)content_h - (int)tc->expected_height) : 999999;
    if (abs(err_px) > (int)tc->tol_px) {
        ok = false;
    }
    printf(
        "%s  %-28s  frames=%2u  h=%4u (content %4u exp %4u, err=%+3d)  gaps=%zu (exp %u)  exact=%u approx=%u lost=%u "
        "fixed=%u  %.1f ms (%.2f ms/f)\n",
        ok ? "PASS" : "FAIL", tc->name, tc->frames, src.height, content_h, tc->expected_height, err_px, gaps,
        tc->expected_gaps, stats.exact, stats.approximate, stats.lost, stats.fixed_cells, elapsed,
        elapsed / (double)tc->frames);
    rot_page_close(page);
    return ok;
}

int main(void) {
    const char *cache = getenv("XDG_CACHE_HOME");
    const char *suffix = "";
    if (cache == NULL || cache[0] == '\0') {
        cache = getenv("HOME");
        if (cache == NULL) {
            cache = ".";
        }
        suffix = "/.cache";
    }

    const char *const dirs[] = {"rotulus-corpus", "scrollshot-corpus"};
    char root[2048];
    bool found = false;
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; ++i) {
        int n = snprintf(root, sizeof root, "%s%s/%s", cache, suffix, dirs[i]);
        if (n <= 0 || (size_t)n >= sizeof root) {
            fputs("corpus_runner: corpus path too long\n", stderr);
            return 1;
        }
        struct stat st = {0};
        if (stat(root, &st) == 0) {
            if (!S_ISDIR(st.st_mode)) {
                fprintf(stderr, "corpus_runner: %s is not a directory\n", dirs[i]);
                return 1;
            }
            found = true;
            break;
        }
        if (errno != ENOENT) {
            perror(dirs[i]);
            return 1;
        }
    }
    if (!found) {
        const char *req = getenv("ROTULUS_CORPUS_REQUIRED");
        if (req != NULL && req[0] != '\0' && strcmp(req, "0") != 0) {
            fputs("corpus_runner: required corpus directory missing\n", stderr);
            return 1;
        }
        puts("corpus_runner: skipped (no recorded corpus in cache, set ROTULUS_CORPUS_REQUIRED=1 to require)");
        return 0;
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
