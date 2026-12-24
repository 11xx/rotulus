#include "rotulus/rotulus.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    BAND_COUNT = 4,
    COARSE_TOP_K = 8,
    MAX_KEYFRAMES_DEFAULT = 2048,
};

typedef struct grad_map {
    uint32_t w;
    uint32_t h;
    float *grad;
    float *bands;
    float mean_grad;
} grad_map;

typedef struct keyframe_entry {
    rot_image img;
    uint32_t doc_y;
    uint32_t damaged_y0;
    uint32_t damaged_y1;
    bool starts_after_gap;
} keyframe_entry;

struct rot_tracker {
    rot_tracker_config cfg;
    uint32_t frame_w;
    uint32_t frame_h;
    rot_image last_frame;
    uint32_t last_dmg_y0;
    uint32_t last_dmg_y1;
    bool has_last;
    rot_image recovery_frame;
    uint32_t recovery_dmg_y0;
    uint32_t recovery_dmg_y1;
    bool has_recovery;
    /* The furthest frame while it is less than min_shift past the last keyframe. */
    rot_image tail_frame;
    uint32_t tail_dmg_y0;
    uint32_t tail_dmg_y1;
    bool has_tail;
    int32_t doc_y;
    uint32_t max_doc_y;
    int32_t last_velocity;
    uint32_t lost_streak;
    uint32_t moving_frames;
    uint32_t *row_stable;
    uint32_t *row_observed;
    uint32_t sticky_top;
    uint32_t sticky_bottom;
    keyframe_entry *keys;
    size_t key_count;
    size_t key_cap;
    rot_gap *gaps;
    size_t gap_count;
    size_t gap_cap;
    rot_tracker_stats stats;
    double shift_sum;
    double conf_sum;
};

static bool in_band(uint32_t y, uint32_t b0, uint32_t b1) {
    return b0 < b1 && y >= b0 && y < b1;
}

static void normalize_band(uint32_t y0, uint32_t y1, uint32_t height, uint32_t *out_y0, uint32_t *out_y1) {
    if (y0 >= y1 || y0 >= height) {
        *out_y0 = 0U;
        *out_y1 = 0U;
        return;
    }
    *out_y0 = y0;
    *out_y1 = (y1 > height) ? height : y1;
}

static void clamp_align_band(uint32_t y0, uint32_t y1, uint32_t act_y0, uint32_t act_y1, uint32_t min_valid,
                             uint32_t *out_y0, uint32_t *out_y1) {
    if (y0 >= y1) {
        *out_y0 = 0U;
        *out_y1 = 0U;
        return;
    }
    uint32_t ov0 = (y0 > act_y0) ? y0 : act_y0;
    uint32_t ov1 = (y1 < act_y1) ? y1 : act_y1;
    uint32_t masked = (ov1 > ov0) ? (ov1 - ov0) : 0U;
    uint32_t active = (act_y1 > act_y0) ? (act_y1 - act_y0) : 0U;
    if (active < masked + min_valid) {
        *out_y0 = 0U;
        *out_y1 = 0U;
        return;
    }
    *out_y0 = y0;
    *out_y1 = y1;
}

static void row_band_to_half(uint32_t y0, uint32_t y1, uint32_t hh, uint32_t *out_hy0, uint32_t *out_hy1) {
    if (y0 >= y1) {
        *out_hy0 = 0U;
        *out_hy1 = 0U;
        return;
    }
    /* Pad by 1 half-res row on each side because central vertical gradient gy reads y-1 and y+1. */
    uint32_t hy0 = y0 / 2U;
    if (hy0 > 0U) {
        hy0 -= 1U;
    }
    uint32_t hy1 = (y1 + 1U) / 2U + 1U;
    if (hy1 > hh) {
        hy1 = hh;
    }
    *out_hy0 = hy0;
    *out_hy1 = hy1;
}

static void grad_map_free(grad_map *m) {
    if (m == NULL) {
        return;
    }
    free(m->grad);
    free(m->bands);
    *m = (grad_map){0};
}

static float pixel_luma(const uint8_t *p) {
    return 0.299f * (float)p[0] + 0.587f * (float)p[1] + 0.114f * (float)p[2];
}

static rot_status build_half_grad(const rot_image *img, grad_map *out) {
    uint32_t hw = img->width / 2U;
    uint32_t hh = img->height / 2U;
    if (hw < 8U || hh < 8U) {
        return ROT_ERR_INVALID_ARG;
    }
    /* Trim 4% right margin so a moving scrollbar does not bias alignment. */
    uint32_t trim_r = hw / 25U;
    if (trim_r < 2U) {
        trim_r = 2U;
    }
    uint32_t ew = (hw > trim_r + 8U) ? (hw - trim_r) : hw;

    float *luma = calloc((size_t)ew * hh, sizeof *luma);
    float *grad = calloc((size_t)ew * hh, sizeof *grad);
    float *bands = calloc((size_t)hh * BAND_COUNT, sizeof *bands);
    if (luma == NULL || grad == NULL || bands == NULL) {
        free(luma);
        free(grad);
        free(bands);
        return ROT_ERR_NO_MEMORY;
    }

    for (uint32_t y = 0; y < hh; ++y) {
        const uint8_t *r0 = img->rgba + (size_t)(2U * y) * img->stride;
        const uint8_t *r1 = img->rgba + (size_t)(2U * y + 1U) * img->stride;
        for (uint32_t x = 0; x < ew; ++x) {
            size_t off = (size_t)(2U * x) * 4U;
            float s =
                pixel_luma(r0 + off) + pixel_luma(r0 + off + 4U) + pixel_luma(r1 + off) + pixel_luma(r1 + off + 4U);
            luma[(size_t)y * ew + x] = 0.25f * s;
        }
    }

    double sum_g = 0.0;
    for (uint32_t y = 1U; y + 1U < hh; ++y) {
        for (uint32_t x = 1U; x + 1U < ew; ++x) {
            size_t idx = (size_t)y * ew + x;
            float gx = fabsf(luma[idx + 1U] - luma[idx - 1U]);
            float gy = fabsf(luma[idx + ew] - luma[idx - ew]);
            float g = gx + gy;
            grad[idx] = g;
            sum_g += (double)g;
            uint32_t b = (x * BAND_COUNT) / ew;
            if (b >= BAND_COUNT) {
                b = BAND_COUNT - 1U;
            }
            bands[(size_t)y * BAND_COUNT + b] += g;
        }
    }
    free(luma);

    double count = (double)(ew - 2U) * (double)(hh - 2U);
    *out = (grad_map){
        .w = ew,
        .h = hh,
        .grad = grad,
        .bands = bands,
        .mean_grad = (count > 0.0) ? (float)(sum_g / count) : 0.0f,
    };
    return ROT_OK;
}

static float ncc_bands(const grad_map *a, const grad_map *b, uint32_t y0, uint32_t y1, int32_t dy, uint32_t a_dmg0,
                       uint32_t a_dmg1, uint32_t b_dmg0, uint32_t b_dmg1) {
    int32_t ay0 = (int32_t)y0 + ((dy > 0) ? dy : 0);
    int32_t by0 = (int32_t)y0 + ((dy < 0) ? -dy : 0);
    int32_t ov = (int32_t)(y1 - y0) - (dy >= 0 ? dy : -dy);
    if (ov < 6) {
        return -1.0f;
    }

    double sa = 0.0;
    double sb = 0.0;
    double saa = 0.0;
    double sbb = 0.0;
    double sab = 0.0;
    int32_t valid_rows = 0;

    for (int32_t r = 0; r < ov; ++r) {
        uint32_t ay = (uint32_t)(ay0 + r);
        uint32_t by = (uint32_t)(by0 + r);
        if (in_band(ay, a_dmg0, a_dmg1) || in_band(by, b_dmg0, b_dmg1)) {
            continue;
        }
        const float *pa = a->bands + (size_t)ay * BAND_COUNT;
        const float *pb = b->bands + (size_t)by * BAND_COUNT;
        for (uint32_t k = 0; k < BAND_COUNT; ++k) {
            double va = pa[k];
            double vb = pb[k];
            sa += va;
            sb += vb;
            saa += va * va;
            sbb += vb * vb;
            sab += va * vb;
        }
        valid_rows += 1;
    }
    if (valid_rows < 6) {
        return -1.0f;
    }
    double n = (double)(valid_rows * BAND_COUNT);
    double ma = sa / n;
    double mb = sb / n;
    double da = saa - n * ma * ma;
    double db = sbb - n * mb * mb;
    if (da <= 1e-6 || db <= 1e-6) {
        return 0.0f;
    }
    double cov = sab - n * ma * mb;
    return (float)(cov / sqrt(da * db));
}

static float ncc_2d_half(const grad_map *a, const grad_map *b, uint32_t y0, uint32_t y1, int32_t dy, uint32_t a_dmg0,
                         uint32_t a_dmg1, uint32_t b_dmg0, uint32_t b_dmg1) {
    int32_t ay0 = (int32_t)y0 + ((dy > 0) ? dy : 0);
    int32_t by0 = (int32_t)y0 + ((dy < 0) ? -dy : 0);
    int32_t ov = (int32_t)(y1 - y0) - (dy >= 0 ? dy : -dy);
    if (ov < 6) {
        return -1.0f;
    }
    uint32_t w = a->w;
    double sa = 0.0;
    double sb = 0.0;
    double saa = 0.0;
    double sbb = 0.0;
    double sab = 0.0;
    double n = 0.0;
    int32_t valid_rows = 0;

    for (int32_t r = 0; r < ov; ++r) {
        uint32_t ay = (uint32_t)(ay0 + r);
        uint32_t by = (uint32_t)(by0 + r);
        if (in_band(ay, a_dmg0, a_dmg1) || in_band(by, b_dmg0, b_dmg1)) {
            continue;
        }
        const float *pa = a->grad + (size_t)ay * w;
        const float *pb = b->grad + (size_t)by * w;
        for (uint32_t x = 1U; x + 1U < w; ++x) {
            double va = pa[x];
            double vb = pb[x];
            sa += va;
            sb += vb;
            saa += va * va;
            sbb += vb * vb;
            sab += va * vb;
            n += 1.0;
        }
        valid_rows += 1;
    }
    if (valid_rows < 6 || n <= 0.0) {
        return -1.0f;
    }
    double ma = sa / n;
    double mb = sb / n;
    double da = saa - n * ma * ma;
    double db = sbb - n * mb * mb;
    if (da <= 1e-6 || db <= 1e-6) {
        return 0.0f;
    }
    double cov = sab - n * ma * mb;
    return (float)(cov / sqrt(da * db));
}

static float full_res_luma_ncc(const rot_image *a, const rot_image *b, uint32_t top_crop, uint32_t bottom_crop,
                               int32_t dy, uint32_t a_dmg0, uint32_t a_dmg1, uint32_t b_dmg0, uint32_t b_dmg1) {
    uint32_t y0 = top_crop + 1U;
    uint32_t y1 = a->height - bottom_crop - 1U;
    if (y1 <= y0 + 8U) {
        return -1.0f;
    }
    int32_t ay0 = (int32_t)y0 + ((dy > 0) ? dy : 0);
    int32_t by0 = (int32_t)y0 + ((dy < 0) ? -dy : 0);
    int32_t ov = (int32_t)(y1 - y0) - (dy >= 0 ? dy : -dy);
    if (ov < 8) {
        return -1.0f;
    }
    uint32_t trim_r = (a->width > 40U) ? (a->width / 25U) : 2U;
    uint32_t x_end = (a->width > trim_r + 4U) ? (a->width - trim_r) : (a->width - 1U);

    double sa = 0.0;
    double sb = 0.0;
    double saa = 0.0;
    double sbb = 0.0;
    double sab = 0.0;
    double n = 0.0;
    int32_t valid_rows = 0;

    for (int32_t r = 0; r < ov; r += 2) {
        uint32_t ay = (uint32_t)(ay0 + r);
        uint32_t by = (uint32_t)(by0 + r);
        if (in_band(ay, a_dmg0, a_dmg1) || in_band(by, b_dmg0, b_dmg1)) {
            continue;
        }
        const uint8_t *ra = a->rgba + (size_t)ay * a->stride;
        const uint8_t *rb = b->rgba + (size_t)by * b->stride;
        for (uint32_t x = 2U; x + 2U < x_end; x += 2U) {
            size_t off = (size_t)x * 4U;
            double va = (double)pixel_luma(ra + off);
            double vb = (double)pixel_luma(rb + off);
            sa += va;
            sb += vb;
            saa += va * va;
            sbb += vb * vb;
            sab += va * vb;
            n += 1.0;
        }
        valid_rows += 1;
    }
    if (valid_rows < 4 || n <= 0.0) {
        return -1.0f;
    }
    double ma = sa / n;
    double mb = sb / n;
    double da = saa - n * ma * ma;
    double db = sbb - n * mb * mb;
    if (da <= 1e-6 || db <= 1e-6) {
        return 0.0f;
    }
    return (float)((sab - n * ma * mb) / sqrt(da * db));
}

static float frame_interior_mad(const rot_image *a, const rot_image *b, uint32_t top_crop, uint32_t bottom_crop,
                                uint32_t a_dmg0, uint32_t a_dmg1, uint32_t b_dmg0, uint32_t b_dmg1) {
    uint32_t y0 = top_crop;
    uint32_t y1 = (a->height > bottom_crop) ? (a->height - bottom_crop) : a->height;
    uint32_t trim_r = (a->width > 40U) ? (a->width / 25U) : 0U;
    uint32_t x_end = (a->width > trim_r) ? (a->width - trim_r) : a->width;
    if (y1 <= y0 || x_end == 0U) {
        return 255.0f;
    }
    double sum = 0.0;
    double count = 0.0;
    for (uint32_t y = y0; y < y1; y += 2U) {
        if (in_band(y, a_dmg0, a_dmg1) || in_band(y, b_dmg0, b_dmg1)) {
            continue;
        }
        const uint8_t *ra = a->rgba + (size_t)y * a->stride;
        const uint8_t *rb = b->rgba + (size_t)y * b->stride;
        for (uint32_t x = 0; x < x_end; x += 2U) {
            size_t off = (size_t)x * 4U;
            sum += fabs((double)ra[off] - (double)rb[off]);
            sum += fabs((double)ra[off + 1U] - (double)rb[off + 1U]);
            sum += fabs((double)ra[off + 2U] - (double)rb[off + 2U]);
            count += 3.0;
        }
    }
    if (count <= 0.0 && (a_dmg0 < a_dmg1 || b_dmg0 < b_dmg1)) {
        return frame_interior_mad(a, b, top_crop, bottom_crop, 0U, 0U, 0U, 0U);
    }
    return (count > 0.0) ? (float)(sum / count) : 0.0f;
}

static float active_mean_grad(const grad_map *m, uint32_t y0, uint32_t y1, uint32_t dmg_y0, uint32_t dmg_y1) {
    if (y1 <= y0 + 2U) {
        return m->mean_grad;
    }
    double sum = 0.0;
    double count = 0.0;
    for (uint32_t y = y0 + 1U; y + 1U < y1; ++y) {
        if (in_band(y, dmg_y0, dmg_y1)) {
            continue;
        }
        const float *row = m->grad + (size_t)y * m->w;
        for (uint32_t x = 1U; x + 1U < m->w; ++x) {
            sum += row[x];
            count += 1.0;
        }
    }
    return (count > 0.0) ? (float)(sum / count) : 0.0f;
}

rot_status rot_align_estimate_masked(const rot_image *prev, const rot_image *curr, uint32_t top_crop,
                                     uint32_t bottom_crop, uint32_t prev_dmg_y0, uint32_t prev_dmg_y1,
                                     uint32_t curr_dmg_y0, uint32_t curr_dmg_y1, rot_align_result *out) {
    if (prev == NULL || curr == NULL || prev->rgba == NULL || curr->rgba == NULL || out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (prev->width != curr->width || prev->height != curr->height) {
        return ROT_ERR_INVALID_ARG;
    }
    if (top_crop + bottom_crop + 32U >= prev->height) {
        return ROT_ERR_INVALID_ARG;
    }

    uint32_t act_full_y0 = top_crop;
    uint32_t act_full_y1 = prev->height - bottom_crop;
    uint32_t a_dmg0 = 0U;
    uint32_t a_dmg1 = 0U;
    uint32_t b_dmg0 = 0U;
    uint32_t b_dmg1 = 0U;
    normalize_band(prev_dmg_y0, prev_dmg_y1, prev->height, &a_dmg0, &a_dmg1);
    normalize_band(curr_dmg_y0, curr_dmg_y1, curr->height, &b_dmg0, &b_dmg1);
    clamp_align_band(a_dmg0, a_dmg1, act_full_y0, act_full_y1, 32U, &a_dmg0, &a_dmg1);
    clamp_align_band(b_dmg0, b_dmg1, act_full_y0, act_full_y1, 32U, &b_dmg0, &b_dmg1);

    grad_map ga = {0};
    grad_map gb = {0};
    rot_status st = build_half_grad(prev, &ga);
    if (st == ROT_OK) {
        st = build_half_grad(curr, &gb);
    }
    if (st != ROT_OK) {
        grad_map_free(&ga);
        grad_map_free(&gb);
        return st;
    }

    uint32_t y0 = top_crop / 2U;
    uint32_t y1 = (prev->height - bottom_crop) / 2U;
    if (y0 < 1U) {
        y0 = 1U;
    }
    if (y1 + 1U > ga.h) {
        y1 = ga.h - 1U;
    }

    uint32_t a_hdmg0 = 0U;
    uint32_t a_hdmg1 = 0U;
    uint32_t b_hdmg0 = 0U;
    uint32_t b_hdmg1 = 0U;
    row_band_to_half(a_dmg0, a_dmg1, ga.h, &a_hdmg0, &a_hdmg1);
    row_band_to_half(b_dmg0, b_dmg1, gb.h, &b_hdmg0, &b_hdmg1);
    clamp_align_band(a_hdmg0, a_hdmg1, y0, y1, 16U, &a_hdmg0, &a_hdmg1);
    clamp_align_band(b_hdmg0, b_hdmg1, y0, y1, 16U, &b_hdmg0, &b_hdmg1);

    float mg_a = active_mean_grad(&ga, y0, y1, a_hdmg0, a_hdmg1);
    float mg_b = active_mean_grad(&gb, y0, y1, b_hdmg0, b_hdmg1);
    if (mg_a < 1.2f || mg_b < 1.2f) {
        grad_map_free(&ga);
        grad_map_free(&gb);
        *out = (rot_align_result){
            .shift_y = 0,
            .confidence = 0.0f,
            .peak_ratio = 0.0f,
            .ambiguous = false,
            .blank_frame = true,
        };
        return ROT_OK;
    }

    int32_t ah = (int32_t)(y1 - y0);
    int32_t max_up = ah / 4;
    int32_t max_down = (ah * 72) / 100;
    if (max_down < 4) {
        max_down = 4;
    }

    int32_t cand_dy[COARSE_TOP_K];
    float cand_score[COARSE_TOP_K];
    size_t cand_n = 0;

    for (int32_t dy = -max_up; dy <= max_down; ++dy) {
        float sc = ncc_bands(&ga, &gb, y0, y1, dy, a_hdmg0, a_hdmg1, b_hdmg0, b_hdmg1);
        /* Keep top K well-separated coarse peaks. */
        bool merged = false;
        for (size_t i = 0; i < cand_n; ++i) {
            if (abs(cand_dy[i] - dy) <= 3) {
                if (sc > cand_score[i]) {
                    cand_dy[i] = dy;
                    cand_score[i] = sc;
                }
                merged = true;
                break;
            }
        }
        if (merged) {
            continue;
        }
        if (cand_n < COARSE_TOP_K) {
            cand_dy[cand_n] = dy;
            cand_score[cand_n] = sc;
            cand_n += 1U;
        } else {
            size_t min_i = 0;
            for (size_t i = 1U; i < cand_n; ++i) {
                if (cand_score[i] < cand_score[min_i]) {
                    min_i = i;
                }
            }
            if (sc > cand_score[min_i]) {
                cand_dy[min_i] = dy;
                cand_score[min_i] = sc;
            }
        }
    }

    int32_t best_half_dy = 0;
    float best_2d = -1.0f;
    float second_2d = -1.0f;
    float fine_scores[COARSE_TOP_K];
    int32_t fine_dys[COARSE_TOP_K];

    for (size_t i = 0; i < cand_n; ++i) {
        int32_t center = cand_dy[i];
        int32_t local_dy = center;
        float local_best = -1.0f;
        for (int32_t d = -1; d <= 1; ++d) {
            int32_t probe = center + d;
            if (probe < -max_up || probe > max_down) {
                continue;
            }
            float v = ncc_2d_half(&ga, &gb, y0, y1, probe, a_hdmg0, a_hdmg1, b_hdmg0, b_hdmg1);
            if (v > local_best) {
                local_best = v;
                local_dy = probe;
            }
        }
        fine_scores[i] = local_best;
        fine_dys[i] = local_dy;
        if (local_best > best_2d) {
            best_2d = local_best;
            best_half_dy = local_dy;
        }
    }

    for (size_t i = 0; i < cand_n; ++i) {
        if (abs(fine_dys[i] - best_half_dy) >= 6 && fine_scores[i] > second_2d) {
            second_2d = fine_scores[i];
        }
    }

    grad_map_free(&ga);
    grad_map_free(&gb);

    /* Check all coarse peaks with full-res luma NCC so static headers cannot steal the top peak. */
    int32_t best_full_dy = best_half_dy * 2;
    float best_full_sc = -1.0f;
    for (int32_t d = -2; d <= 2; ++d) {
        int32_t probe = best_half_dy * 2 + d;
        float v = full_res_luma_ncc(prev, curr, top_crop, bottom_crop, probe, a_dmg0, a_dmg1, b_dmg0, b_dmg1);
        if (v > best_full_sc) {
            best_full_sc = v;
            best_full_dy = probe;
        }
    }
    /* When no chrome crop is active yet, also verify on the central 60% band so
       fixed top/bottom bars cannot suppress a true match's luma correlation. */
    if (top_crop == 0U && bottom_crop == 0U && best_full_sc < 0.55f) {
        uint32_t pad = prev->height / 5U;
        if (pad * 2U + 32U < prev->height) {
            float inner = full_res_luma_ncc(prev, curr, pad, pad, best_full_dy, a_dmg0, a_dmg1, b_dmg0, b_dmg1);
            if (inner > best_full_sc) {
                best_full_sc = inner;
            }
        }
    }

    float combined_conf = (best_full_sc < best_2d) ? best_full_sc : best_2d;
    float ratio = (second_2d > 0.05f) ? (best_2d / second_2d) : 10.0f;
    *out = (rot_align_result){
        .shift_y = best_full_dy,
        .confidence = combined_conf,
        .peak_ratio = ratio,
        .ambiguous = (combined_conf >= 0.45f && ratio < 1.10f),
        .blank_frame = false,
    };
    return ROT_OK;
}

rot_status rot_align_estimate(const rot_image *prev, const rot_image *curr, uint32_t top_crop, uint32_t bottom_crop,
                              rot_align_result *out) {
    return rot_align_estimate_masked(prev, curr, top_crop, bottom_crop, 0U, 0U, 0U, 0U, out);
}

rot_tracker_config rot_tracker_config_default(void) {
    return (rot_tracker_config){
        .min_shift = 10U,
        .min_confidence = 0.42f,
        .min_peak_ratio = 1.08f,
        .max_frames = MAX_KEYFRAMES_DEFAULT,
        .relocalize_interval = 4U,
    };
}

rot_status rot_tracker_open(const rot_tracker_config *cfg, rot_tracker **out) {
    if (out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_tracker *t = calloc(1, sizeof *t);
    if (t == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    t->cfg = (cfg != NULL) ? *cfg : rot_tracker_config_default();
    if (t->cfg.max_frames == 0U) {
        t->cfg.max_frames = MAX_KEYFRAMES_DEFAULT;
    }
    *out = t;
    return ROT_OK;
}

void rot_tracker_close(rot_tracker *t) {
    if (t == NULL) {
        return;
    }
    rot_image_free(&t->last_frame);
    rot_image_free(&t->recovery_frame);
    rot_image_free(&t->tail_frame);
    free(t->row_stable);
    free(t->row_observed);
    for (size_t i = 0; i < t->key_count; ++i) {
        rot_image_free(&t->keys[i].img);
    }
    free(t->keys);
    free(t->gaps);
    free(t);
}

bool rot_tracker_is_locked(const rot_tracker *t) {
    if (t == NULL) {
        return false;
    }
    return t->lost_streak == 0U;
}

static rot_status append_keyframe(rot_tracker *t, const rot_image *frame, uint32_t doc_y, uint32_t damaged_y0,
                                  uint32_t damaged_y1, bool after_gap) {
    if (t->key_count >= t->cfg.max_frames) {
        return ROT_ERR_OVERFLOW;
    }
    if (t->key_count >= t->key_cap) {
        size_t new_cap = (t->key_cap == 0U) ? 16U : t->key_cap * 2U;
        keyframe_entry *grown = realloc(t->keys, new_cap * sizeof *grown);
        if (grown == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        t->keys = grown;
        t->key_cap = new_cap;
    }
    rot_image copy = {0};
    rot_status st = rot_image_copy(frame, &copy);
    if (st != ROT_OK) {
        return st;
    }
    t->keys[t->key_count] = (keyframe_entry){
        .img = copy,
        .doc_y = doc_y,
        .damaged_y0 = damaged_y0,
        .damaged_y1 = damaged_y1,
        .starts_after_gap = after_gap,
    };
    t->key_count += 1U;
    return ROT_OK;
}

static rot_status append_gap(rot_tracker *t, uint32_t after_y, uint32_t rejected, const char *reason) {
    if (t->gap_count >= t->gap_cap) {
        size_t new_cap = (t->gap_cap == 0U) ? 4U : t->gap_cap * 2U;
        rot_gap *grown = realloc(t->gaps, new_cap * sizeof *grown);
        if (grown == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        t->gaps = grown;
        t->gap_cap = new_cap;
    }
    rot_gap g = {
        .after_y = after_y,
        .rejected_frames = rejected,
    };
    snprintf(g.reason, sizeof g.reason, "%s", reason);
    t->gaps[t->gap_count] = g;
    t->gap_count += 1U;
    return ROT_OK;
}

static void heal_damaged_rows(rot_image *dst, uint32_t *dst_y0, uint32_t *dst_y1, const rot_image *src, uint32_t src_y0,
                              uint32_t src_y1) {
    if (*dst_y0 >= *dst_y1) {
        return;
    }
    size_t row_bytes = (size_t)dst->width * 4U;
    for (uint32_t y = *dst_y0; y < *dst_y1; ++y) {
        if (!in_band(y, src_y0, src_y1)) {
            memcpy(dst->rgba + (size_t)y * dst->stride, src->rgba + (size_t)y * src->stride, row_bytes);
        }
    }
    if (src_y0 >= src_y1) {
        *dst_y0 = 0U;
        *dst_y1 = 0U;
        return;
    }
    uint32_t ny0 = (*dst_y0 > src_y0) ? *dst_y0 : src_y0;
    uint32_t ny1 = (*dst_y1 < src_y1) ? *dst_y1 : src_y1;
    if (ny0 >= ny1) {
        *dst_y0 = 0U;
        *dst_y1 = 0U;
    } else {
        *dst_y0 = ny0;
        *dst_y1 = ny1;
    }
}

static void update_static_chrome(rot_tracker *t, const rot_image *frame, uint32_t dmg_y0, uint32_t dmg_y1) {
    if (t->key_count == 0U || t->row_stable == NULL || t->row_observed == NULL) {
        return;
    }
    const keyframe_entry *base_key = &t->keys[0];
    const rot_image *base = &base_key->img;
    uint32_t trim_r = (frame->width > 40U) ? (frame->width / 25U) : 0U;
    uint32_t x_end = frame->width - trim_r;

    t->moving_frames += 1U;
    for (uint32_t y = 0; y < frame->height; ++y) {
        if (in_band(y, base_key->damaged_y0, base_key->damaged_y1) || in_band(y, dmg_y0, dmg_y1)) {
            continue;
        }
        t->row_observed[y] += 1U;
        const uint8_t *r0 = base->rgba + (size_t)y * base->stride;
        const uint8_t *r1 = frame->rgba + (size_t)y * frame->stride;
        double sum = 0.0;
        double cnt = 0.0;
        for (uint32_t x = 0; x < x_end; x += 4U) {
            size_t off = (size_t)x * 4U;
            sum += fabs((double)r0[off] - (double)r1[off]);
            sum += fabs((double)r0[off + 1U] - (double)r1[off + 1U]);
            sum += fabs((double)r0[off + 2U] - (double)r1[off + 2U]);
            cnt += 3.0;
        }
        if (cnt > 0.0 && (sum / cnt) <= 3.0) {
            t->row_stable[y] += 1U;
        }
    }
    if (t->moving_frames < 2U) {
        return;
    }
    uint32_t top_lim = (frame->height * 30U) / 100U;
    uint32_t bot_lim = (frame->height * 25U) / 100U;
    uint32_t top = 0;
    while (top < top_lim && t->row_observed[top] >= 2U && t->row_stable[top] == t->row_observed[top]) {
        top += 1U;
    }
    uint32_t bot = 0;
    while (bot < bot_lim && t->row_observed[frame->height - 1U - bot] >= 2U &&
           t->row_stable[frame->height - 1U - bot] == t->row_observed[frame->height - 1U - bot]) {
        bot += 1U;
    }
    /* Only lock chrome bands when at least 6px tall to ignore single-row noise. */
    t->sticky_top = (top >= 6U) ? top : 0U;
    t->sticky_bottom = (bot >= 6U) ? bot : 0U;
}

static rot_status set_frame_copy(rot_image *dst, bool *has_flag, const rot_image *src) {
    rot_image copy = {0};
    rot_status st = rot_image_copy(src, &copy);
    if (st != ROT_OK) {
        return st;
    }
    rot_image_free(dst);
    *dst = copy;
    *has_flag = true;
    return ROT_OK;
}

static void drop_tail(rot_tracker *t) {
    rot_image_free(&t->tail_frame);
    t->has_tail = false;
}

/* Keeps the last few rows when a capture or a run of frames ends within min_shift of a keyframe. */
static rot_status flush_tail(rot_tracker *t) {
    if (!t->has_tail) {
        return ROT_OK;
    }
    rot_status st = append_keyframe(t, &t->tail_frame, t->max_doc_y, t->tail_dmg_y0, t->tail_dmg_y1, false);
    if (st == ROT_OK) {
        t->stats.accepted_frames += 1U;
        drop_tail(t);
    }
    return st;
}

rot_status rot_tracker_push_masked(rot_tracker *t, const rot_image *frame, uint32_t damaged_y0, uint32_t damaged_y1) {
    if (t == NULL || frame == NULL || frame->rgba == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    uint32_t dmg_y0 = 0U;
    uint32_t dmg_y1 = 0U;
    normalize_band(damaged_y0, damaged_y1, frame->height, &dmg_y0, &dmg_y1);

    t->stats.attempted_frames += 1U;
    if (!t->has_last) {
        t->frame_w = frame->width;
        t->frame_h = frame->height;
        t->row_stable = calloc(frame->height, sizeof *t->row_stable);
        t->row_observed = calloc(frame->height, sizeof *t->row_observed);
        if (t->row_stable == NULL || t->row_observed == NULL) {
            free(t->row_stable);
            free(t->row_observed);
            t->row_stable = NULL;
            t->row_observed = NULL;
            return ROT_ERR_NO_MEMORY;
        }
        rot_status st = set_frame_copy(&t->last_frame, &t->has_last, frame);
        if (st == ROT_OK) {
            t->last_dmg_y0 = dmg_y0;
            t->last_dmg_y1 = dmg_y1;
            st = append_keyframe(t, frame, 0U, dmg_y0, dmg_y1, false);
        }
        if (st == ROT_OK) {
            t->stats.accepted_frames = 1U;
        }
        return st;
    }
    if (frame->width != t->frame_w || frame->height != t->frame_h) {
        return ROT_ERR_INVALID_ARG;
    }

    float mad = frame_interior_mad(&t->last_frame, frame, t->sticky_top, t->sticky_bottom, t->last_dmg_y0,
                                   t->last_dmg_y1, dmg_y0, dmg_y1);
    if (mad <= 0.25f && t->lost_streak == 0U) {
        heal_damaged_rows(&t->last_frame, &t->last_dmg_y0, &t->last_dmg_y1, frame, dmg_y0, dmg_y1);
        if (t->key_count > 0U && t->keys[t->key_count - 1U].doc_y == (uint32_t)t->doc_y) {
            keyframe_entry *lk = &t->keys[t->key_count - 1U];
            heal_damaged_rows(&lk->img, &lk->damaged_y0, &lk->damaged_y1, frame, dmg_y0, dmg_y1);
        }
        t->stats.duplicate_frames += 1U;
        return ROT_OK;
    }

    rot_align_result res = {0};
    rot_status st = rot_align_estimate_masked(&t->last_frame, frame, t->sticky_top, t->sticky_bottom, t->last_dmg_y0,
                                              t->last_dmg_y1, dmg_y0, dmg_y1, &res);
    if (st != ROT_OK) {
        return st;
    }

    if (!res.blank_frame && res.confidence >= t->cfg.min_confidence) {
        /* Guard against ambiguous jumps on repeating identical rows. */
        if (res.ambiguous && t->last_velocity > 0 && abs(res.shift_y - t->last_velocity) > (int32_t)(t->frame_h / 4U)) {
            res.shift_y = t->last_velocity;
        }
        if (abs(res.shift_y) >= 8) {
            update_static_chrome(t, frame, dmg_y0, dmg_y1);
        }
        int32_t new_y = t->doc_y + res.shift_y;
        if (new_y < 0) {
            new_y = 0;
        }
        /* Periodic relocalization against last keyframe eliminates cumulative 1px drift. */
        if (t->key_count > 0U && new_y > (int32_t)t->keys[t->key_count - 1U].doc_y) {
            const keyframe_entry *lk = &t->keys[t->key_count - 1U];
            uint32_t span = (uint32_t)new_y - lk->doc_y;
            uint32_t active_h = t->frame_h - t->sticky_top - t->sticky_bottom;
            if (span <= (active_h * 60U) / 100U) {
                rot_align_result reloc = {0};
                if (rot_align_estimate_masked(&lk->img, frame, t->sticky_top, t->sticky_bottom, lk->damaged_y0,
                                              lk->damaged_y1, dmg_y0, dmg_y1, &reloc) == ROT_OK &&
                    !reloc.blank_frame && reloc.confidence >= t->cfg.min_confidence && !reloc.ambiguous &&
                    abs((int32_t)span - reloc.shift_y) <= 8) {
                    new_y = (int32_t)lk->doc_y + reloc.shift_y;
                }
            }
        }
        t->doc_y = new_y;
        t->lost_streak = 0U;
        t->has_recovery = false;
        t->recovery_dmg_y0 = 0U;
        t->recovery_dmg_y1 = 0U;
        rot_image_free(&t->recovery_frame);
        st = set_frame_copy(&t->last_frame, &t->has_last, frame);
        if (st != ROT_OK) {
            return st;
        }
        t->last_dmg_y0 = dmg_y0;
        t->last_dmg_y1 = dmg_y1;
        if ((uint32_t)new_y > t->max_doc_y) {
            int32_t advance = new_y - (int32_t)t->max_doc_y;
            t->last_velocity = advance;
            t->max_doc_y = (uint32_t)new_y;
            uint32_t last_key_y = t->keys[t->key_count - 1U].doc_y;
            if (t->max_doc_y - last_key_y >= t->cfg.min_shift) {
                st = append_keyframe(t, frame, t->max_doc_y, dmg_y0, dmg_y1, false);
                if (st != ROT_OK) {
                    return st;
                }
                t->stats.accepted_frames += 1U;
                if (advance > t->stats.max_accepted_shift) {
                    t->stats.max_accepted_shift = advance;
                }
                t->shift_sum += (double)advance;
                t->conf_sum += (double)res.confidence;
                drop_tail(t);
            } else {
                st = set_frame_copy(&t->tail_frame, &t->has_tail, frame);
                if (st != ROT_OK) {
                    return st;
                }
                t->tail_dmg_y0 = dmg_y0;
                t->tail_dmg_y1 = dmg_y1;
            }
        } else {
            if (t->key_count > 0U && t->keys[t->key_count - 1U].doc_y == (uint32_t)new_y) {
                keyframe_entry *lk = &t->keys[t->key_count - 1U];
                heal_damaged_rows(&lk->img, &lk->damaged_y0, &lk->damaged_y1, frame, dmg_y0, dmg_y1);
            }
            t->stats.duplicate_frames += 1U;
        }
        return ROT_OK;
    }

    /* Alignment against last_frame failed; try recovering a post-gap sequence. */
    if (!res.blank_frame && t->has_recovery) {
        rot_align_result rec = {0};
        if (rot_align_estimate_masked(&t->recovery_frame, frame, t->sticky_top, t->sticky_bottom, t->recovery_dmg_y0,
                                      t->recovery_dmg_y1, dmg_y0, dmg_y1, &rec) == ROT_OK &&
            !rec.blank_frame && rec.confidence >= t->cfg.min_confidence && rec.shift_y >= (int32_t)t->cfg.min_shift) {
            uint32_t gap_y = t->max_doc_y + t->frame_h;
            st = flush_tail(t);
            if (st == ROT_OK) {
                st = append_gap(t, gap_y, t->lost_streak, "tracking-lost");
            }
            if (st == ROT_OK) {
                st = append_keyframe(t, &t->recovery_frame, gap_y, t->recovery_dmg_y0, t->recovery_dmg_y1, true);
            }
            if (st == ROT_OK) {
                uint32_t next_y = gap_y + (uint32_t)rec.shift_y;
                st = append_keyframe(t, frame, next_y, dmg_y0, dmg_y1, false);
                if (st == ROT_OK) {
                    t->max_doc_y = next_y;
                    t->doc_y = (int32_t)next_y;
                    t->last_velocity = rec.shift_y;
                    t->lost_streak = 0U;
                    t->stats.accepted_frames += 2U;
                    t->shift_sum += (double)rec.shift_y;
                    t->conf_sum += (double)rec.confidence;
                    t->has_recovery = false;
                    t->recovery_dmg_y0 = 0U;
                    t->recovery_dmg_y1 = 0U;
                    rot_image_free(&t->recovery_frame);
                    st = set_frame_copy(&t->last_frame, &t->has_last, frame);
                    if (st == ROT_OK) {
                        t->last_dmg_y0 = dmg_y0;
                        t->last_dmg_y1 = dmg_y1;
                    }
                }
            }
            return st;
        }
    }

    t->stats.rejected_frames += 1U;
    t->lost_streak += 1U;
    if (!res.blank_frame) {
        st = set_frame_copy(&t->recovery_frame, &t->has_recovery, frame);
        if (st == ROT_OK) {
            t->recovery_dmg_y0 = dmg_y0;
            t->recovery_dmg_y1 = dmg_y1;
        }
        return st;
    }
    return ROT_OK;
}

rot_status rot_tracker_push(rot_tracker *t, const rot_image *frame, bool cursor_damaged) {
    uint32_t dmg_y1 = (cursor_damaged && frame != NULL) ? frame->height : 0U;
    return rot_tracker_push_masked(t, frame, 0U, dmg_y1);
}

rot_status rot_tracker_assemble(rot_tracker *t, rot_image *out_image, rot_gap **out_gaps, size_t *out_gap_count,
                                rot_tracker_stats *out_stats) {
    if (t == NULL || out_image == NULL || out_gaps == NULL || out_gap_count == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (t->key_count == 0U) {
        return ROT_ERR_EMPTY;
    }
    rot_status st = flush_tail(t);
    if (st != ROT_OK && st != ROT_ERR_OVERFLOW) {
        return st;
    }

    uint32_t total_h = t->keys[t->key_count - 1U].doc_y + t->frame_h;
    rot_image canvas = {0};
    st = rot_image_alloc(t->frame_w, total_h, &canvas);
    if (st != ROT_OK) {
        return st;
    }

    /* Per-output-row provenance: 0 = unwritten, 1 = cursor-damaged, 2 = clean. */
    uint8_t *row_state = calloc(total_h, sizeof *row_state);
    if (row_state == NULL) {
        rot_image_free(&canvas);
        return ROT_ERR_NO_MEMORY;
    }

    size_t row_bytes = (size_t)t->frame_w * 4U;
    for (size_t i = 0; i < t->key_count; ++i) {
        const keyframe_entry *k = &t->keys[i];
        uint32_t src_start = 0U;
        uint32_t src_end = t->frame_h;
        /* Keep sticky top header only on frame 0 and sticky bottom footer only on final frame. */
        if (i > 0U && !k->starts_after_gap) {
            src_start = t->sticky_top;
        }
        if (i + 1U < t->key_count && !t->keys[i + 1U].starts_after_gap) {
            src_end = t->frame_h - t->sticky_bottom;
        }
        for (uint32_t r = src_start; r < src_end; ++r) {
            uint32_t dst_y = k->doc_y + r;
            if (dst_y >= total_h) {
                break;
            }
            bool row_dmg = in_band(r, k->damaged_y0, k->damaged_y1);
            if (row_dmg && row_state[dst_y] != 0U) {
                continue;
            }
            memcpy(canvas.rgba + (size_t)dst_y * canvas.stride, k->img.rgba + (size_t)r * k->img.stride, row_bytes);
            row_state[dst_y] = row_dmg ? 1U : 2U;
        }
    }
    free(row_state);

    size_t final_gaps = t->gap_count + ((t->lost_streak >= 2U) ? 1U : 0U);
    rot_gap *gap_copy = NULL;
    if (final_gaps > 0U) {
        gap_copy = calloc(final_gaps, sizeof *gap_copy);
        if (gap_copy == NULL) {
            rot_image_free(&canvas);
            return ROT_ERR_NO_MEMORY;
        }
        if (t->gap_count > 0U) {
            memcpy(gap_copy, t->gaps, t->gap_count * sizeof *gap_copy);
        }
        if (t->lost_streak >= 2U) {
            gap_copy[t->gap_count] = (rot_gap){
                .after_y = total_h,
                .rejected_frames = t->lost_streak,
            };
            snprintf(gap_copy[t->gap_count].reason, sizeof gap_copy[t->gap_count].reason, "tracking-lost");
        }
    }

    if (out_stats != NULL) {
        rot_tracker_stats s = t->stats;
        s.document_height = total_h;
        s.document_travel = total_h - t->frame_h;
        s.sticky_top = t->sticky_top;
        s.sticky_bottom = t->sticky_bottom;
        uint32_t moves = (s.accepted_frames > 1U) ? (s.accepted_frames - 1U) : 0U;
        s.mean_accepted_shift = (moves > 0U) ? (t->shift_sum / (double)moves) : 0.0;
        s.mean_confidence = (moves > 0U) ? (t->conf_sum / (double)moves) : 0.0;
        *out_stats = s;
    }
    *out_image = canvas;
    *out_gaps = gap_copy;
    *out_gap_count = final_gaps;
    return ROT_OK;
}
