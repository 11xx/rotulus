#include "rotulus/rotulus.h"

#include <math.h>
#include <stdlib.h>

static uint32_t row_luma_x256(const uint8_t *rgba) {
    /* 0.299 R + 0.587 G + 0.114 B scaled by 256 for fast integer luma. */
    return (uint32_t)rgba[0] * 77U + (uint32_t)rgba[1] * 150U + (uint32_t)rgba[2] * 29U;
}

static rot_status compute_quiet_rows(const rot_image *img, bool *quiet_rows) {
    uint32_t w = img->width;
    uint32_t h = img->height;
    if (w <= 1U) {
        for (uint32_t y = 0; y < h; ++y) {
            quiet_rows[y] = true;
        }
        return ROT_OK;
    }

    uint32_t margin = (w >= 40U) ? ((w / 20U < 4U) ? w / 20U : 4U) : 0U;
    uint32_t x0 = margin;
    uint32_t inner_w = w - 2U * margin;
    if (inner_w <= 1U) {
        x0 = 0U;
        inner_w = w;
    }

    double *col_sum = calloc(inner_w, sizeof *col_sum);
    double *col_sum_sq = calloc(inner_w, sizeof *col_sum_sq);
    bool *dyn_edge = calloc(inner_w - 1U, sizeof *dyn_edge);
    if (col_sum == NULL || col_sum_sq == NULL || dyn_edge == NULL) {
        free(col_sum);
        free(col_sum_sq);
        free(dyn_edge);
        return ROT_ERR_NO_MEMORY;
    }

    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *row = img->rgba + (size_t)y * img->stride;
        for (uint32_t i = 0; i < inner_w; ++i) {
            double v = (double)row_luma_x256(row + (size_t)(x0 + i) * 4U) / 256.0;
            col_sum[i] += v;
            col_sum_sq[i] += v * v;
        }
    }

    uint32_t active_edges = 0;
    double inv_h = 1.0 / (double)h;
    for (uint32_t i = 0; i + 1U < inner_w; ++i) {
        double mean_a = col_sum[i] * inv_h;
        double var_a = col_sum_sq[i] * inv_h - mean_a * mean_a;
        double mean_b = col_sum[i + 1U] * inv_h;
        double var_b = col_sum_sq[i + 1U] * inv_h - mean_b * mean_b;
        if (var_a >= 1.0 && var_b >= 1.0) {
            dyn_edge[i] = true;
            active_edges += 1U;
        }
    }

    bool use_mask = active_edges > 0U;
    uint32_t denom = use_mask ? active_edges : (inner_w - 1U);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *row = img->rgba + (size_t)y * img->stride;
        double grad_sum = 0.0;
        uint32_t high_edges = 0;
        uint32_t prev_l = row_luma_x256(row + (size_t)x0 * 4U);
        for (uint32_t i = 0; i + 1U < inner_w; ++i) {
            uint32_t curr_l = row_luma_x256(row + (size_t)(x0 + i + 1U) * 4U);
            if (!use_mask || dyn_edge[i]) {
                uint32_t diff = (curr_l >= prev_l) ? (curr_l - prev_l) : (prev_l - curr_l);
                double g = (double)diff / 256.0;
                grad_sum += g;
                if (g > 12.0) {
                    high_edges += 1U;
                }
            }
            prev_l = curr_l;
        }
        double mean_grad = grad_sum / (double)denom;
        double high_frac = (double)high_edges / (double)denom;
        quiet_rows[y] = (mean_grad <= 1.5) && (high_frac <= 0.004);
    }

    free(col_sum);
    free(col_sum_sq);
    free(dyn_edge);
    return ROT_OK;
}

static bool pick_quiet_cut(const bool *quiet_rows, uint32_t lo, uint32_t hi, uint32_t *out_cut) {
    uint32_t best_len = 0;
    uint32_t best_end = 0;
    uint32_t run_start = 0;
    bool in_run = false;

    for (uint32_t y = lo; y < hi; ++y) {
        if (quiet_rows[y]) {
            if (!in_run) {
                run_start = y;
                in_run = true;
            }
            uint32_t run_len = y - run_start + 1U;
            if (run_len > best_len || (run_len == best_len && y > best_end)) {
                best_len = run_len;
                best_end = y;
            }
        } else {
            in_run = false;
        }
    }
    if (best_len == 0U) {
        return false;
    }
    *out_cut = best_end - (best_len - 1U) / 2U;
    return true;
}

rot_status rot_cut_strips(const rot_image *img, uint32_t max_height, uint32_t search_window, uint32_t fallback_overlap,
                          rot_strip **out_strips, size_t *out_count) {
    if (img == NULL || img->rgba == NULL || out_strips == NULL || out_count == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (max_height < 64U) {
        return ROT_ERR_INVALID_ARG;
    }
    uint32_t total_h = img->height;
    if (total_h == 0U) {
        *out_strips = NULL;
        *out_count = 0;
        return ROT_OK;
    }
    if (total_h <= max_height) {
        rot_strip *one = calloc(1, sizeof *one);
        if (one == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        one[0] = (rot_strip){
            .index = 1U,
            .y_start = 0U,
            .y_end = total_h,
            .cut_kind = ROT_CUT_END,
        };
        *out_strips = one;
        *out_count = 1U;
        return ROT_OK;
    }

    bool *quiet_rows = calloc(total_h, sizeof *quiet_rows);
    if (quiet_rows == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    rot_status st = compute_quiet_rows(img, quiet_rows);
    if (st != ROT_OK) {
        free(quiet_rows);
        return st;
    }

    uint32_t window = (search_window < max_height / 2U) ? search_window : max_height / 2U;
    uint32_t overlap = (fallback_overlap < max_height / 4U) ? fallback_overlap : max_height / 4U;
    uint32_t min_step = (max_height / 4U > 16U) ? max_height / 4U : 16U;

    size_t cap = (size_t)(total_h / min_step) + 8U;
    rot_strip *items = calloc(cap, sizeof *items);
    if (items == NULL) {
        free(quiet_rows);
        return ROT_ERR_NO_MEMORY;
    }

    size_t count = 0;
    uint32_t y = 0;
    while (y < total_h) {
        if (count >= cap) {
            size_t new_cap = cap * 2U;
            rot_strip *grown = realloc(items, new_cap * sizeof *items);
            if (grown == NULL) {
                free(items);
                free(quiet_rows);
                return ROT_ERR_NO_MEMORY;
            }
            items = grown;
            cap = new_cap;
        }
        if (total_h - y <= max_height) {
            items[count] = (rot_strip){
                .index = (uint32_t)count + 1U,
                .y_start = y,
                .y_end = total_h,
                .cut_kind = ROT_CUT_END,
            };
            count += 1U;
            break;
        }
        uint32_t target = y + max_height;
        uint32_t lo = (target > window && target - window > y + min_step) ? (target - window) : (y + min_step);
        uint32_t cut = 0;
        if (pick_quiet_cut(quiet_rows, lo, target, &cut)) {
            items[count] = (rot_strip){
                .index = (uint32_t)count + 1U,
                .y_start = y,
                .y_end = cut,
                .cut_kind = ROT_CUT_BLANK_ROW,
            };
            y = cut;
        } else {
            items[count] = (rot_strip){
                .index = (uint32_t)count + 1U,
                .y_start = y,
                .y_end = target,
                .cut_kind = ROT_CUT_OVERLAP,
            };
            y = (target > overlap && target - overlap > y) ? (target - overlap) : (y + 1U);
        }
        count += 1U;
    }

    free(quiet_rows);
    *out_strips = items;
    *out_count = count;
    return ROT_OK;
}
