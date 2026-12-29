#include "engine/page_internal.h"

#include <assert.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

enum {
    ROT_EXACT_CAND_MAX = 24,
    ROT_VERIFY_LIMIT = 8,
    ROT_EVAL_MAX = ROT_VERIFY_LIMIT + 3,
    ROT_RIVAL_DIST_PX = 4,
};

typedef struct exact_eval {
    bool valid;
    uint32_t part;
    int32_t x;
    int32_t y;
    uint32_t votes;
    double eq_ratio;
    double al_ratio;
    rot_agreement agr;
} exact_eval;

static uint32_t min_textured_blocks(uint32_t width, uint32_t height, uint32_t floor_big) {
    uint32_t bx = (width + 15U) / 16U;
    uint32_t by = (height + 15U) / 16U;
    uint32_t total = bx * by;
    if (total >= 32U) {
        return floor_big;
    }
    uint32_t scaled = total / 4U;
    return scaled > 0U ? scaled : 1U;
}

static uint64_t min_overlap_pixels(uint32_t width, uint32_t height, uint64_t divisor) {
    uint64_t area = (uint64_t)width * (uint64_t)height;
    uint64_t scaled = area / divisor;
    if (area < 256U) {
        return area / 2U > 0U ? area / 2U : 1U;
    }
    return scaled > 256U ? scaled : 256U;
}

/* Whether so many blocks that do not touch the edge of a view have detail. */
static bool has_interior_detail(const rot_plane *plane, const uint8_t *mask, uint32_t enough) {
    uint32_t w = plane->width;
    uint32_t h = plane->height;
    uint32_t textured = 0U;
    for (uint32_t by = 16U; by + 16U <= h - 16U; by += 16U) {
        for (uint32_t bx = 16U; bx + 16U <= w - 16U; bx += 16U) {
            uint32_t n = 0U;
            uint32_t sum = 0U;
            uint32_t sum2 = 0U;
            for (uint32_t y = by; y < by + 16U; ++y) {
                size_t off = (size_t)y * w;
                const uint8_t *row = plane->luma + off;
                const uint8_t *mrow = mask != NULL ? mask + off : NULL;
                for (uint32_t x = bx; x < bx + 16U; ++x) {
                    if (mrow != NULL && mrow[x] != 0U) {
                        continue;
                    }
                    uint32_t v = row[x];
                    n++;
                    sum += v;
                    sum2 += v * v;
                }
            }
            if (n >= 128U) {
                uint64_t nn = n;
                uint64_t var = nn * (uint64_t)sum2 - (uint64_t)sum * (uint64_t)sum;
                if (var > UINT64_C(9) * nn * nn) {
                    textured++;
                    if (textured >= enough) {
                        return true;
                    }
                }
            }
        }
    }
    return textured >= enough;
}

static bool plane_is_blank(const rot_plane *plane, const uint8_t *mask) {
    uint32_t min_tex = min_textured_blocks(plane->width, plane->height, 4U);
    /* Ignore a 16-pixel perimeter strip so a scrollbar on an otherwise blank page proves nothing. */
    if (plane->width >= 80U && plane->height >= 80U) {
        return !has_interior_detail(plane, mask, min_tex);
    }
    return rot_plane_compare(plane, mask, plane, mask, 0, 0).textured < min_tex;
}

bool rot_page_curr_is_blank(rot_page *page, const uint8_t *curr_mask) {
    if (!page->curr_blank_valid) {
        page->curr_is_blank = plane_is_blank(&page->curr_plane, curr_mask);
        page->curr_blank_valid = true;
    }
    return page->curr_is_blank;
}

void rot_page_match_result_free(rot_match_result *res) {
    if (res->hits != NULL && res->hits != res->inline_hits) {
        free(res->hits);
    }
    res->hits = NULL;
    res->hit_count = 0U;
    res->hit_cap = 0U;
}

static rot_status match_result_push(rot_match_result *res, rot_match_hit hit) {
    if (res->hits == NULL) {
        res->hits = res->inline_hits;
        res->hit_cap = ROT_MATCH_INLINE_HITS;
    }
    if (res->hit_count == res->hit_cap) {
        size_t next_cap = res->hit_cap * 2U;
        if (next_cap > SIZE_MAX / sizeof *res->hits) {
            return ROT_ERR_OVERFLOW;
        }
        rot_match_hit *grown = NULL;
        if (res->hits == res->inline_hits) {
            grown = malloc(next_cap * sizeof *grown);
            if (grown == NULL) {
                return ROT_ERR_NO_MEMORY;
            }
            memcpy(grown, res->inline_hits, res->hit_count * sizeof *grown);
        } else {
            grown = realloc(res->hits, next_cap * sizeof *grown);
            if (grown == NULL) {
                return ROT_ERR_NO_MEMORY;
            }
        }
        res->hits = grown;
        res->hit_cap = next_cap;
    }
    res->hits[res->hit_count++] = hit;
    return ROT_OK;
}

rot_status rot_page_read_ref(rot_page *page, rot_canvas *canvas, int32_t x, int32_t y) {
    if (page->ref_cache_valid && page->ref_cache_canvas == canvas && page->ref_cache_x == x && page->ref_cache_y == y) {
        return ROT_OK;
    }
    rot_box box = {
        .x0 = x,
        .y0 = y,
        .x1 = x + (int32_t)page->width,
        .y1 = y + (int32_t)page->height,
    };
    rot_status st = rot_canvas_read_luma(canvas, box, page->ref_plane.luma, page->ref_qual, page->width);
    if (st != ROT_OK) {
        rot_page_invalidate_ref_cache(page);
        return st;
    }
    page->ref_cache_canvas = canvas;
    page->ref_cache_x = x;
    page->ref_cache_y = y;
    page->ref_cache_valid = true;
    page->ref_mask_valid = false;
    return ROT_OK;
}

ROT_AVX2_CLONES
static bool qual_to_mask(const uint8_t *restrict qual, uint8_t *restrict mask, size_t count) {
    uint8_t any = 0U;
    for (size_t i = 0; i < count; ++i) {
        uint8_t m = qual[i] <= 1U ? 1U : 0U;
        mask[i] = m;
        any |= m;
    }
    return any != 0U;
}

ROT_AVX2_CLONES
static bool qual_to_mask_inplace(uint8_t *buf, size_t count) {
    uint8_t any = 0U;
    for (size_t i = 0; i < count; ++i) {
        uint8_t m = buf[i] <= 1U ? 1U : 0U;
        buf[i] = m;
        any |= m;
    }
    return any != 0U;
}

typedef struct mask_job {
    rot_page *page;
    size_t pixels;
    uint32_t parts;
    _Atomic bool any;
} mask_job;

static void mask_ref_part(void *context, uint32_t part) {
    mask_job *job = context;
    size_t from = job->pixels / job->parts * part;
    size_t end = part + 1U < job->parts ? job->pixels / job->parts * (part + 1U) : job->pixels;
    if (qual_to_mask(job->page->ref_qual + from, job->page->ref_mask + from, end - from)) {
        atomic_store(&job->any, true);
    }
}

static const uint8_t *get_ref_mask(rot_page *page) {
    if (!page->ref_mask_valid) {
        mask_job job = {.page = page, .pixels = (size_t)page->width * (size_t)page->height};
        job.parts = rot_crew_parts(job.pixels / 4U, 16U);
        rot_crew_run(job.parts, mask_ref_part, &job);
        page->ref_any_masked = atomic_load(&job.any);
        page->ref_mask_valid = true;
    }
    return page->ref_any_masked ? page->ref_mask : NULL;
}

rot_status rot_page_find_ref_anchors(rot_page *page, rot_canvas *canvas, int32_t x, int32_t y, rot_anchor_list *out) {
    rot_status st = rot_page_read_ref(page, canvas, x, y);
    if (st != ROT_OK) {
        return st;
    }
    const uint8_t *mask = get_ref_mask(page);
    return rot_anchors_find_level(&page->ref_plane, mask, rot_anchor_index_level_mask(page->index), out);
}

static bool coords_in_bounds(int64_t x, int64_t y) {
    return x >= -ROT_COORD_LIMIT && x <= ROT_COORD_LIMIT && y >= -ROT_COORD_LIMIT && y <= ROT_COORD_LIMIT;
}

static bool round_coord_in_bounds(double v, int32_t *out) {
    if (!isfinite(v) || v < -(double)ROT_COORD_LIMIT - 0.5 || v > (double)ROT_COORD_LIMIT + 0.5) {
        return false;
    }
    int64_t iv = (int64_t)llround(v);
    if (iv < -ROT_COORD_LIMIT || iv > ROT_COORD_LIMIT) {
        return false;
    }
    *out = (int32_t)iv;
    return true;
}

static bool exact_passes_strict(const rot_page *page, const rot_agreement *agr, bool stationary) {
    uint32_t min_tex = min_textured_blocks(page->width, page->height, 4U);
    uint64_t min_ov = min_overlap_pixels(page->width, page->height, 16U);
    if (agr->overlap < min_ov || agr->textured < min_tex) {
        return false;
    }
    double eq = (double)agr->equal / (double)agr->textured;
    double al = (double)agr->alike / (double)agr->textured;
    if (eq >= 0.88 && al >= 0.90) {
        return true;
    }
    /* Faded edges reduce exact pixels while keeping linear correlation high across the overlap. */
    if (eq >= 0.48 && al >= 0.90 && agr->equal >= min_tex) {
        return true;
    }
    if (stationary && eq >= 0.50 && agr->equal >= min_tex) {
        return true;
    }
    return false;
}

static bool exact_passes_partial(const rot_page *page, const rot_agreement *agr) {
    uint32_t min_tex = min_textured_blocks(page->width, page->height, 8U);
    uint64_t min_ov = min_overlap_pixels(page->width, page->height, 16U);
    if (agr->overlap < min_ov || agr->textured < min_tex || agr->equal < min_tex) {
        return false;
    }
    double eq = (double)agr->equal / (double)agr->textured;
    double al = (double)agr->alike / (double)agr->textured;
    return eq >= 0.60 || (eq >= 0.45 && al >= 0.80);
}

static void mask_stationary_contradictions(rot_page *page, int32_t dx, int32_t dy) {
    uint32_t w = page->width;
    uint32_t h = page->height;
    uint8_t page_bg = rot_page_estimate_bg(page);
    for (uint32_t y = 0U; y < h; ++y) {
        size_t off = (size_t)y * w;
        const uint8_t *pc = page->curr_plane.luma + off;
        const uint8_t *pp = page->prev_plane.luma + off;
        const uint8_t *pr = page->ref_plane.luma + off;
        uint8_t *rm = page->ref_mask + off;
        int64_t py = (int64_t)y + (int64_t)dy;
        bool py_ok = py >= 0 && py < (int64_t)h;
        const uint8_t *pc_sh = py_ok ? page->curr_plane.luma + (size_t)py * w : NULL;
        const uint8_t *pp_sh = py_ok ? page->prev_plane.luma + (size_t)py * w : NULL;
        for (uint32_t x = 0U; x < w; ++x) {
            if (rm[x] != 0U) {
                continue;
            }
            uint32_t vc = pc[x];
            uint32_t vp = pp[x];
            uint32_t vr = pr[x];
            uint32_t dv = vc > vp ? vc - vp : vp - vc;
            uint32_t dr = vc > vr ? vc - vr : vr - vc;
            uint32_t dbg = vc > page_bg ? vc - page_bg : page_bg - vc;
            if (dv <= 1U && dr >= 8U && dbg > 6U) {
                rm[x] = 1U;
                continue;
            }
            if (py_ok) {
                int64_t px = (int64_t)x + (int64_t)dx;
                if (px >= 0 && px < (int64_t)w) {
                    uint32_t sc = pc_sh[px];
                    uint32_t sp = pp_sh[px];
                    uint32_t sd = sc > sp ? sc - sp : sp - sc;
                    uint32_t sb = sp > vc ? sp - vc : vc - sp;
                    uint32_t sbg = sp > page_bg ? sp - page_bg : page_bg - sp;
                    if (sd <= 1U && sb >= 8U && sbg > 6U) {
                        rm[x] = 1U;
                    }
                }
            }
        }
    }
}

static rot_status evaluate_exact_candidate(rot_page *page, const uint8_t *curr_mask, uint32_t part_id, int32_t x,
                                           int32_t y, uint32_t votes, exact_eval *out) {
    *out = (exact_eval){0};
    if (part_id >= page->part_count || !page->parts[part_id].alive || !coords_in_bounds(x, y)) {
        return ROT_OK;
    }
    rot_part_rec *part = &page->parts[part_id];
    rot_box bounds = {0};
    if (!rot_canvas_bounds(part->canvas, &bounds)) {
        return ROT_OK;
    }
    int64_t ox0 = (int64_t)x > (int64_t)bounds.x0 ? (int64_t)x : (int64_t)bounds.x0;
    int64_t oy0 = (int64_t)y > (int64_t)bounds.y0 ? (int64_t)y : (int64_t)bounds.y0;
    int64_t ox1 = (int64_t)x + page->width < (int64_t)bounds.x1 ? (int64_t)x + page->width : (int64_t)bounds.x1;
    int64_t oy1 = (int64_t)y + page->height < (int64_t)bounds.y1 ? (int64_t)y + page->height : (int64_t)bounds.y1;
    if (ox0 >= ox1 || oy0 >= oy1) {
        return ROT_OK;
    }
    if ((uint64_t)(ox1 - ox0) * (uint64_t)(oy1 - oy0) < min_overlap_pixels(page->width, page->height, 16U)) {
        return ROT_OK;
    }

    rot_status st = rot_page_read_ref(page, part->canvas, x, y);
    if (st != ROT_OK) {
        return st;
    }
    const uint8_t *ref_mask = get_ref_mask(page);
    rot_agreement agr = rot_plane_compare(&page->ref_plane, ref_mask, &page->curr_plane, curr_mask, 0, 0);

    /* Ignore not-yet-detected fixed chrome when verifying a moved frame against the active part. */
    if (!exact_passes_strict(page, &agr, false) && agr.equal >= 6U && agr.textured > 0U &&
        agr.equal * 6U >= agr.textured && page->state == ROT_STATE_TRACKING && page->prev_same_part &&
        part_id == page->active_part) {
        int64_t dx64 = (int64_t)x - (int64_t)part->last_x;
        int64_t dy64 = (int64_t)y - (int64_t)part->last_y;
        int64_t adx = dx64 < 0 ? -dx64 : dx64;
        int64_t ady = dy64 < 0 ? -dy64 : dy64;
        if ((adx >= 4 || ady >= 4) && adx < (int64_t)page->width && ady < (int64_t)page->height) {
            mask_stationary_contradictions(page, (int32_t)dx64, (int32_t)dy64);
            page->ref_mask_valid = false;
            rot_agreement masked =
                rot_plane_compare(&page->ref_plane, page->ref_mask, &page->curr_plane, curr_mask, 0, 0);
            if (masked.textured >= min_textured_blocks(page->width, page->height, 4U) &&
                masked.overlap >= min_overlap_pixels(page->width, page->height, 16U) &&
                masked.overlap * 5U >= agr.overlap * 2U && masked.equal >= 6U &&
                (double)masked.equal / (double)masked.textured > (double)agr.equal / (double)agr.textured) {
                agr = masked;
            }
        }
    }

    double eq = agr.textured > 0U ? (double)agr.equal / (double)agr.textured : 0.0;
    double al = agr.textured > 0U ? (double)agr.alike / (double)agr.textured : 0.0;
    *out = (exact_eval){
        .valid = true,
        .part = part_id,
        .x = x,
        .y = y,
        .votes = votes,
        .eq_ratio = eq,
        .al_ratio = al,
        .agr = agr,
    };
    return ROT_OK;
}

static bool same_spot(int32_t x1, int32_t y1, int32_t x2, int32_t y2) {
    int64_t dx = (int64_t)x1 - (int64_t)x2;
    int64_t dy = (int64_t)y1 - (int64_t)y2;
    if (dx < 0) {
        dx = -dx;
    }
    if (dy < 0) {
        dy = -dy;
    }
    return dx < ROT_RIVAL_DIST_PX && dy < ROT_RIVAL_DIST_PX;
}

static bool continuity_settles(const rot_page *page, uint32_t part_id, const exact_eval *cands, size_t count,
                               size_t *out_winner) {
    if (page->state != ROT_STATE_TRACKING || part_id != page->active_part) {
        return false;
    }
    const rot_part_rec *part = &page->parts[part_id];
    double pred_x = part->has_vel ? part->last_fx + part->vel_x : part->last_fx;
    double pred_y = part->has_vel ? part->last_fy + part->vel_y : part->last_fy;
    double speed = part->has_vel ? hypot(part->vel_x, part->vel_y) : 0.0;

    size_t best_i = 0;
    double best_d = 1e30;
    double second_d = 1e30;
    for (size_t i = 0; i < count; ++i) {
        double d = hypot((double)cands[i].x - pred_x, (double)cands[i].y - pred_y);
        if (d < best_d) {
            second_d = best_d;
            best_d = d;
            best_i = i;
        } else if (d < second_d) {
            second_d = d;
        }
    }

    if (!part->has_vel || speed < 4.0) {
        if (best_d <= 1.0 && second_d >= 32.0) {
            *out_winner = best_i;
            return true;
        }
        double half_view = 0.5 * (double)(page->width < page->height ? page->width : page->height);
        double full_view = (double)(page->width > page->height ? page->width : page->height);
        if (best_d <= half_view && second_d >= full_view && second_d >= 3.0 * best_d + 64.0) {
            *out_winner = best_i;
            return true;
        }
        return false;
    }
    double tol = 8.0 + 0.25 * speed;
    if (tol > 32.0) {
        tol = 32.0;
    }
    double sep = 24.0;
    if (2.5 * best_d + 16.0 > sep) {
        sep = 2.5 * best_d + 16.0;
    }
    if (part->steady_moves >= 2U && 1.5 * part->jitter + best_d > sep) {
        sep = 1.5 * part->jitter + best_d;
    }
    if (best_d <= tol && second_d >= sep) {
        *out_winner = best_i;
        return true;
    }
    return false;
}

static rot_status ensure_motion_work(rot_page *page);

typedef struct periodic_lag_set {
    int32_t dx[24];
    int32_t dy[24];
    size_t count;
} periodic_lag_set;

static inline uint32_t step_size(uint32_t a, uint32_t b) {
    return a > b ? a - b : b - a;
}

/* Sums how far two profiles differ from two others. */
ROT_AVX2_CLONES
static uint64_t profile_error(const uint32_t *restrict a1, const uint32_t *restrict b1, const uint32_t *restrict a2,
                              const uint32_t *restrict b2, uint32_t n) {
    uint64_t err = 0U;
    for (uint32_t i = 0U; i < n; ++i) {
        err += step_size(a1[i], b1[i]) + step_size(a2[i], b2[i]);
    }
    return err;
}

enum {
    LAG_FIRST = 4,
    LAG_PARTS = 16,
    PERIOD_PARTS = 8,
};

/* The mean step between two profiles and themselves some places further on, for every lag from LAG_FIRST to last. Of a
 * long profile only every other place counts, so its even places come first and the odd ones from middle on. */
typedef struct lag_job {
    const uint32_t *s1;
    const uint32_t *s2;
    uint32_t len;
    uint32_t step;
    uint32_t middle;
    uint32_t last;
    double *scores;
} lag_job;

static void score_lags(void *context, uint32_t part) {
    const lag_job *job = context;
    uint32_t step = job->step;
    /* Neighbours go to different parts, since a short lag takes longer. */
    for (uint32_t lag = LAG_FIRST + part; lag <= job->last; lag += LAG_PARTS) {
        uint32_t n = job->len - lag;
        uint32_t cnt = (n + step - 1U) / step;
        uint32_t to = lag / step + (lag % step) * job->middle;
        uint64_t err = profile_error(job->s1, job->s1 + to, job->s2, job->s2 + to, cnt);
        job->scores[lag] = cnt > 0U ? (double)err / (double)cnt : 1e30;
    }
}

/* Puts the even places of a profile before the odd ones. */
static void split_profile(uint32_t *restrict profile, uint32_t *restrict scratch, uint32_t len) {
    uint32_t middle = (len + 1U) / 2U;
    for (uint32_t i = 0U; i < len; ++i) {
        scratch[i / 2U + (i % 2U) * middle] = profile[i];
    }
    memcpy(profile, scratch, len * sizeof *profile);
}

/* scores is scratch for len values. The profiles are in another order afterwards. */
static void find_1d_min_lags(uint32_t *s1, uint32_t *s2, uint32_t len, double *scores, uint32_t out_lags[4],
                             size_t *out_count) {
    *out_count = 0U;
    if (len < 16U) {
        return;
    }
    uint32_t max_lag = (len * 2U) / 3U;
    if (max_lag < 8U) {
        return;
    }
    uint32_t best_lag[4] = {0};
    double best_err[4] = {1e30, 1e30, 1e30, 1e30};
    size_t found = 0U;

    lag_job job = {.s1 = s1, .s2 = s2, .len = len, .step = 1U, .last = max_lag, .scores = scores};
    if (len > 512U) {
        job.step = 2U;
        job.middle = (len + 1U) / 2U;
        split_profile(s1, (uint32_t *)(void *)scores, len);
        split_profile(s2, (uint32_t *)(void *)scores, len);
    }
    rot_crew_run(LAG_PARTS, score_lags, &job);
    for (uint32_t lag = LAG_FIRST; lag <= max_lag; ++lag) {
        double score = scores[lag];
        /* Keep well-separated minima (>= 4 px apart) so a wide flat valley does not consume all slots. */
        bool merged = false;
        for (size_t k = 0U; k < found; ++k) {
            int32_t d = (int32_t)lag - (int32_t)best_lag[k];
            if (d >= -4 && d <= 4) {
                if (score < best_err[k]) {
                    best_lag[k] = lag;
                    best_err[k] = score;
                }
                merged = true;
                break;
            }
        }
        if (merged) {
            continue;
        }
        if (found < 4U) {
            best_lag[found] = lag;
            best_err[found] = score;
            found++;
        } else {
            size_t worst = 0U;
            for (size_t k = 1U; k < 4U; ++k) {
                if (best_err[k] > best_err[worst]) {
                    worst = k;
                }
            }
            if (score < best_err[worst]) {
                best_lag[worst] = lag;
                best_err[worst] = score;
            }
        }
    }
    /* Sort ascending by error. */
    for (size_t i = 1U; i < found; ++i) {
        uint32_t tl = best_lag[i];
        double te = best_err[i];
        size_t j = i;
        while (j > 0U && best_err[j - 1U] > te) {
            best_lag[j] = best_lag[j - 1U];
            best_err[j] = best_err[j - 1U];
            j--;
        }
        best_lag[j] = tl;
        best_err[j] = te;
    }
    for (size_t i = 0U; i < found; ++i) {
        out_lags[i] = best_lag[i];
    }
    *out_count = found;
}

enum {
    PERIOD_ROWS = 256, /* of bytes that a sum of sixteen bits holds */
};

/* Of every column the brightness and the steps down it, over up to PERIOD_ROWS rows. */
typedef struct period_sums {
    uint16_t *level;
    uint16_t *change;
    uint32_t row_level;
    uint32_t row_change;
} period_sums;

/* Adds usable pixels x0 to x1 of a row. before is the last usable brightness to their left. */
ROT_AVX2_CLONES
static void add_period_run(period_sums *sums, const uint8_t *restrict row, const uint8_t *restrict up, uint32_t x0,
                           uint32_t x1, uint32_t before) {
    uint16_t *restrict level = sums->level;
    uint16_t *restrict change = sums->change;
    uint32_t row_level = 0U;
    uint32_t row_change = step_size(row[x0], before);
    for (uint32_t x = x0; x < x1; ++x) {
        level[x] = (uint16_t)(level[x] + row[x]);
    }
    for (uint32_t x = x0; up != NULL && x < x1; ++x) {
        uint8_t step = row[x] > up[x] ? (uint8_t)(row[x] - up[x]) : (uint8_t)(up[x] - row[x]);
        change[x] = (uint16_t)(change[x] + step);
    }
    /* Pieces short enough for sums of sixteen bits, which take half the room. */
    for (uint32_t from = x0; from < x1; from += PERIOD_ROWS) {
        uint32_t end = x1 - from < PERIOD_ROWS ? x1 : from + PERIOD_ROWS;
        uint16_t piece_level = 0U;
        uint16_t piece_change = 0U;
        for (uint32_t x = from; x < end; ++x) {
            piece_level = (uint16_t)(piece_level + row[x]);
        }
        for (uint32_t x = from > x0 ? from : x0 + 1U; x < end; ++x) {
            uint8_t step = row[x] > row[x - 1U] ? (uint8_t)(row[x] - row[x - 1U]) : (uint8_t)(row[x - 1U] - row[x]);
            piece_change = (uint16_t)(piece_change + step);
        }
        row_level += piece_level;
        row_change += piece_change;
    }
    sums->row_level += row_level;
    sums->row_change += row_change;
}

/* Returns the end of the usable pixels that start at x. */
static uint32_t usable_run_end(const uint8_t *mask, uint32_t x, uint32_t width) {
    uint64_t word = 0U;
    for (; x + sizeof word <= width; x += (uint32_t)sizeof word) {
        memcpy(&word, mask + x, sizeof word);
        if (word != 0U) {
            break;
        }
    }
    while (x < width && mask[x] == 0U) {
        ++x;
    }
    return x;
}

/* Profiles of the brightness of a view and of its steps. Every part sums the columns of its own rows. */
typedef struct period_job {
    const rot_plane *view;
    const uint8_t *mask;
    uint32_t *row_level;
    uint32_t *row_change;
    uint32_t *columns; /* for every part the level and then the change of each column */
    uint16_t *partial; /* the same for its latest rows */
    uint32_t parts;
} period_job;

ROT_AVX2_CLONES
static void move_partial_sums(uint32_t *restrict to, uint16_t *restrict from, size_t count) {
    for (size_t i = 0U; i < count; ++i) {
        to[i] += from[i];
    }
    memset(from, 0, count * sizeof *from);
}

static void sum_period_rows(void *context, uint32_t part) {
    const period_job *job = context;
    uint32_t w = job->view->width;
    uint32_t first = rot_crew_share(job->view->height, job->parts, part);
    uint32_t end = rot_crew_share(job->view->height, job->parts, part + 1U);
    uint32_t *columns = job->columns + (size_t)part * 2U * w;
    period_sums sums = {.level = job->partial + (size_t)part * 2U * w};
    sums.change = sums.level + w;
    memset(columns, 0, (size_t)w * 2U * sizeof *columns);
    memset(sums.level, 0, (size_t)w * 2U * sizeof *sums.level);
    for (uint32_t y = first; y < end; ++y) {
        if (y > first && (y - first) % PERIOD_ROWS == 0U) {
            move_partial_sums(columns, sums.level, (size_t)w * 2U);
        }
        const uint8_t *row = job->view->luma + (size_t)y * w;
        const uint8_t *mrow = job->mask != NULL ? job->mask + (size_t)y * w : NULL;
        const uint8_t *up = y > 0U ? row - w : NULL;
        sums.row_level = 0U;
        sums.row_change = 0U;
        uint32_t before = row[0];
        for (uint32_t x = 0U; x < w;) {
            if (mrow != NULL && mrow[x] != 0U) {
                ++x;
                continue;
            }
            uint32_t run_end = mrow != NULL ? usable_run_end(mrow, x, w) : w;
            add_period_run(&sums, row, up, x, run_end, before);
            before = row[run_end - 1U];
            x = run_end;
        }
        job->row_level[y] = sums.row_level;
        job->row_change[y] = sums.row_change;
    }
    move_partial_sums(columns, sums.level, (size_t)w * 2U);
}

size_t rot_page_period_scratch_bytes(const rot_page *page) {
    size_t w = page->width;
    size_t h = page->height;
    return (w > h ? w : h) * sizeof(double) + (h + PERIOD_PARTS * w) * 2U * sizeof(uint32_t) +
           PERIOD_PARTS * w * 2U * sizeof(uint16_t);
}

static rot_status ensure_curr_periods(rot_page *page, const uint8_t *mask) {
    if (page->curr_periods_valid) {
        return ROT_OK;
    }
    uint32_t w = page->width;
    uint32_t h = page->height;
    if (page->period_scratch == NULL) {
        page->period_scratch = malloc(rot_page_period_scratch_bytes(page));
        if (page->period_scratch == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
    }
    double *scores = page->period_scratch;
    uint32_t *rows = (uint32_t *)(void *)(scores + (w > h ? w : h));
    period_job job = {
        .view = &page->curr_plane,
        .mask = mask,
        .row_level = rows,
        .row_change = rows + h,
        .columns = rows + (size_t)h * 2U,
        .partial = (uint16_t *)(void *)(rows + ((size_t)h + (size_t)PERIOD_PARTS * w) * 2U),
        .parts = rot_crew_parts((uint64_t)w * h, h < PERIOD_PARTS ? h : PERIOD_PARTS),
    };
    rot_crew_run(job.parts, sum_period_rows, &job);
    for (uint32_t part = 1U; part < job.parts; ++part) {
        const uint32_t *more = job.columns + (size_t)part * 2U * w;
        for (size_t i = 0U; i < (size_t)w * 2U; ++i) {
            job.columns[i] += more[i];
        }
    }
    find_1d_min_lags(job.row_level, job.row_change, h, scores, page->curr_ylags, &page->curr_yn);
    find_1d_min_lags(job.columns, job.columns + w, w, scores, page->curr_xlags, &page->curr_xn);
    page->curr_periods_valid = true;
    page->curr_grid_known = false;
    return ROT_OK;
}

/* The shortest lag along one axis at which the view agrees with itself in half its blocks, or 0. */
static uint32_t find_self_period(const rot_page *page, const uint8_t *mask, const uint32_t *lags, size_t count,
                                 bool across) {
    uint32_t period = 0U;
    for (size_t i = 0U; i < count; ++i) {
        if (period > 0U && lags[i] >= period) {
            continue;
        }
        int32_t dx = across ? (int32_t)lags[i] : 0;
        int32_t dy = across ? 0 : (int32_t)lags[i];
        rot_agreement agr = rot_plane_compare_above(&page->curr_plane, mask, &page->curr_plane, mask, dx, dy, 0.50);
        if (agr.textured >= 8U && (uint64_t)agr.equal * 2U >= agr.textured) {
            period = lags[i];
        }
    }
    return period;
}

/* Whether the view repeats both across and down, as a calendar does. A page that repeats one way still differs along the
 * other, but on a grid a perfect match can lie whole cells away from the truth. */
static rot_status find_view_grid(rot_page *page, const uint8_t *mask, rot_grid *out) {
    rot_status st = ensure_curr_periods(page, mask);
    if (st == ROT_OK && !page->curr_grid_known) {
        uint32_t across = find_self_period(page, mask, page->curr_xlags, page->curr_xn, true);
        uint32_t down = across > 0U ? find_self_period(page, mask, page->curr_ylags, page->curr_yn, false) : 0U;
        page->curr_grid = down > 0U ? (rot_grid){across, down} : (rot_grid){0};
        page->curr_grid_known = true;
    }
    *out = st == ROT_OK ? page->curr_grid : (rot_grid){0};
    return st;
}

/* Marks what the view cannot compare at this place: its own masked pixels and those the canvas has not seen. */
static rot_status mask_footprint(rot_page *page, const uint8_t *ref_mask, const uint8_t *curr_mask,
                                 const uint8_t **out) {
    *out = curr_mask;
    if (ref_mask == NULL) {
        return ROT_OK;
    }
    size_t pixels = (size_t)page->width * (size_t)page->height;
    if (page->foot_mask == NULL) {
        page->foot_mask = malloc(pixels);
        if (page->foot_mask == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
    }
    if (curr_mask == NULL) {
        memcpy(page->foot_mask, ref_mask, pixels);
    } else {
        for (size_t i = 0U; i < pixels; ++i) {
            page->foot_mask[i] = (ref_mask[i] != 0U || curr_mask[i] != 0U) ? 1U : 0U;
        }
    }
    *out = page->foot_mask;
    return ROT_OK;
}

/* Whether the matched part of the view differs enough from itself one cell on, across as well as down. Without that every
 * cell of the grid would have matched. */
static bool footprint_is_distinct(const rot_page *page, const uint8_t *foot_mask, rot_grid grid) {
    const uint32_t enough = min_textured_blocks(page->width, page->height, 8U);
    const rot_plane *view = &page->curr_plane;
    rot_agreement across = rot_plane_compare(view, foot_mask, view, foot_mask, (int32_t)grid.x, 0);
    rot_agreement down = rot_plane_compare(view, foot_mask, view, foot_mask, 0, (int32_t)grid.y);
    return across.textured - across.equal >= enough && down.textured - down.equal >= enough;
}

/* A few equal blocks where two views barely meet do not rival a match that rests on many. */
static bool weighs_enough(const rot_agreement *rival, uint32_t support) {
    return (uint64_t)rival->equal * 2U >= support;
}

enum {
    RIVAL_PROBES = 32, /* both ways along each axis for four lags, and every way across for two by two */
};

/* Shifts at which the current view may agree with the page as well as where it was matched. */
typedef struct rival_job {
    const rot_page *page;
    const uint8_t *ref_mask;
    const uint8_t *curr_mask;
    double least; /* the share of equal blocks that matters */
    uint32_t support;
    uint32_t count;
    int32_t dx[RIVAL_PROBES];
    int32_t dy[RIVAL_PROBES];
    double eq[RIVAL_PROBES]; /* 0 where it is below that */
} rival_job;

static void add_rival_probe(rival_job *job, int32_t dx, int32_t dy) {
    assert(job->count < RIVAL_PROBES);
    job->dx[job->count] = dx;
    job->dy[job->count] = dy;
    job->count++;
}

static void probe_rival_shift(void *context, uint32_t part) {
    rival_job *job = context;
    const rot_page *page = job->page;
    int32_t dx = job->dx[part];
    int32_t dy = job->dy[part];
    uint32_t min_tex = min_textured_blocks(page->width, page->height, 4U);
    uint64_t min_ov = min_overlap_pixels(page->width, page->height, 16U);
    double eq = 0.0;
    rot_agreement agr =
        rot_plane_compare_above(&page->ref_plane, job->ref_mask, &page->curr_plane, job->curr_mask, dx, dy, job->least);
    if (agr.overlap >= min_ov && agr.textured >= min_tex && weighs_enough(&agr, job->support)) {
        eq = (double)agr.equal / (double)agr.textured;
    }
    /* Strong self-periodicity (>= 0.90) of curr_plane exposes periodic aliases even at canvas edges. */
    rot_agreement sagr = rot_plane_compare_above(&page->curr_plane, job->curr_mask, &page->curr_plane, job->curr_mask,
                                                 dx, dy, fmax(job->least, 0.90));
    if (sagr.overlap >= min_ov && sagr.textured >= min_tex && weighs_enough(&sagr, job->support)) {
        double seq = (double)sagr.equal / (double)sagr.textured;
        if (seq >= 0.90 && seq > eq) {
            eq = seq;
        }
    }
    job->eq[part] = eq;
}

static bool is_known_lag(const periodic_lag_set *set, int32_t dx, int32_t dy) {
    for (size_t i = 0U; i < set->count; ++i) {
        if (same_spot(set->dx[i], set->dy[i], dx, dy)) {
            return true;
        }
    }
    return false;
}

static const double ROT_NO_FLOOR = 2.0; /* above every share */

/* Finds periodic shifts (dx, dy) in the current ref_plane where exact pixel agreement ties base_eq. Any shift that
 * agrees in at least floor_eq of its blocks sets out_floor_reached. support is how many equal blocks the match has whose
 * rivals these are, or 0 to count every shift. */
static rot_status find_exact_rivals(rot_page *page, const uint8_t *ref_mask, const uint8_t *curr_mask, double base_eq,
                                    double floor_eq, uint32_t support, periodic_lag_set *out, bool *out_floor_reached) {
    *out = (periodic_lag_set){0};
    *out_floor_reached = false;
    rot_status st = ensure_curr_periods(page, curr_mask);
    if (st != ROT_OK) {
        return st;
    }
    double tie_eq = base_eq - 0.015;
    rival_job job = {
        .page = page,
        .ref_mask = ref_mask,
        .curr_mask = curr_mask,
        .least = fmin(tie_eq, floor_eq),
        .support = support,
    };
    for (size_t i = 0U; i < page->curr_yn; ++i) {
        int32_t d = (int32_t)page->curr_ylags[i];
        add_rival_probe(&job, 0, d);
        add_rival_probe(&job, 0, -d);
    }
    for (size_t i = 0U; i < page->curr_xn; ++i) {
        int32_t d = (int32_t)page->curr_xlags[i];
        add_rival_probe(&job, d, 0);
        add_rival_probe(&job, -d, 0);
    }
    for (size_t ix = 0U; ix < page->curr_xn && ix < 2U; ++ix) {
        for (size_t iy = 0U; iy < page->curr_yn && iy < 2U; ++iy) {
            int32_t dx = (int32_t)page->curr_xlags[ix];
            int32_t dy = (int32_t)page->curr_ylags[iy];
            add_rival_probe(&job, dx, dy);
            add_rival_probe(&job, dx, -dy);
            add_rival_probe(&job, -dx, dy);
            add_rival_probe(&job, -dx, -dy);
        }
    }
    rot_crew_run(job.count, probe_rival_shift, &job);

    /* In the order of the probes, since each shift that ties stands for those beside it. */
    for (uint32_t i = 0U; i < job.count && out->count < sizeof out->dx / sizeof *out->dx; ++i) {
        if (is_known_lag(out, job.dx[i], job.dy[i])) {
            continue;
        }
        if (job.eq[i] >= floor_eq) {
            *out_floor_reached = true;
        }
        if (job.eq[i] > 0.0 && job.eq[i] >= tie_eq) {
            out->dx[out->count] = job.dx[i];
            out->dy[out->count] = job.dy[i];
            out->count++;
        }
    }
    return ROT_OK;
}

static bool continuity_settles_periodic(const rot_page *page, uint32_t part_id, int32_t base_x, int32_t base_y,
                                        const periodic_lag_set *rivals, int32_t *out_x, int32_t *out_y) {
    if (page->state != ROT_STATE_TRACKING || part_id != page->active_part) {
        return false;
    }
    const rot_part_rec *part = &page->parts[part_id];
    if (!part->has_vel) {
        return false;
    }
    double pred_x = part->last_fx + part->vel_x;
    double pred_y = part->last_fy + part->vel_y;
    double best_dp = hypot((double)base_x - pred_x, (double)base_y - pred_y);
    double second_dp = 1e30;
    double best_dl = hypot((double)base_x - part->last_fx, (double)base_y - part->last_fy);
    double second_dl = 1e30;
    int32_t bx = base_x;
    int32_t by = base_y;

    for (size_t i = 0U; i < rivals->count; ++i) {
        int32_t cx = base_x + rivals->dx[i];
        int32_t cy = base_y + rivals->dy[i];
        double dp = hypot((double)cx - pred_x, (double)cy - pred_y);
        double dl = hypot((double)cx - part->last_fx, (double)cy - part->last_fy);
        if (dp < best_dp) {
            second_dp = best_dp;
            best_dp = dp;
            bx = cx;
            by = cy;
        } else if (dp < second_dp) {
            second_dp = dp;
        }
        if (dl < best_dl) {
            second_dl = best_dl;
            best_dl = dl;
        } else if (dl < second_dl) {
            second_dl = dl;
        }
    }

    double best_from_last = hypot((double)bx - part->last_fx, (double)by - part->last_fy);
    double second_from_last = 1e30;
    for (size_t i = 0U; i < rivals->count + 1U; ++i) {
        int32_t cx = i == 0U ? base_x : base_x + rivals->dx[i - 1U];
        int32_t cy = i == 0U ? base_y : base_y + rivals->dy[i - 1U];
        if (cx == bx && cy == by) {
            continue;
        }
        double dl = hypot((double)cx - part->last_fx, (double)cy - part->last_fy);
        if (dl < second_from_last) {
            second_from_last = dl;
        }
    }

    if (part->steady_moves >= 2U && part->jitter <= 6.0 && best_dp <= 6.0 + 1.5 * part->jitter && best_dp <= 12.0 &&
        second_dp >= 2.5 * best_dp + 16.0 && second_dp >= 2.5 * part->jitter + 12.0) {
        *out_x = bx;
        *out_y = by;
        return true;
    }
    if (part->steady_moves >= 1U && best_dp <= 32.0 && best_from_last <= 48.0 && second_dp >= 2.5 * best_dp + 10.0 &&
        second_from_last >= 2.5 * best_from_last && second_from_last >= 72.0) {
        *out_x = bx;
        *out_y = by;
        return true;
    }
    return false;
}

static rot_status check_canvas_periodic_rivals(rot_page *page, rot_canvas *canvas, int32_t x, int32_t y,
                                               double eq_ratio, double rival_floor, uint32_t support,
                                               const uint8_t *base_ref_mask, const uint8_t *curr_mask,
                                               bool *out_found) {
    *out_found = false;
    rot_status st = ensure_curr_periods(page, curr_mask);
    if (st != ROT_OK) {
        return st;
    }
    uint32_t min_tex = min_textured_blocks(page->width, page->height, 4U);
    uint64_t min_ov = min_overlap_pixels(page->width, page->height, 16U);
    int32_t sdx[20];
    int32_t sdy[20];
    size_t sc = 0U;
    for (size_t i = 0U; i < page->curr_yn && i < 4U; ++i) {
        sdx[sc] = 0;
        sdy[sc++] = (int32_t)page->curr_ylags[i];
        sdx[sc] = 0;
        sdy[sc++] = -(int32_t)page->curr_ylags[i];
    }
    for (size_t i = 0U; i < page->curr_xn && i < 4U; ++i) {
        sdx[sc] = (int32_t)page->curr_xlags[i];
        sdy[sc++] = 0;
        sdx[sc] = -(int32_t)page->curr_xlags[i];
        sdy[sc++] = 0;
    }
    if (page->curr_xn > 0U && page->curr_yn > 0U) {
        int32_t dx = (int32_t)page->curr_xlags[0];
        int32_t dy = (int32_t)page->curr_ylags[0];
        sdx[sc] = dx;
        sdy[sc++] = dy;
        sdx[sc] = dx;
        sdy[sc++] = -dy;
        sdx[sc] = -dx;
        sdy[sc++] = dy;
        sdx[sc] = -dx;
        sdy[sc++] = -dy;
    }

    const uint8_t *foot_mask = NULL;
    st = mask_footprint(page, base_ref_mask, curr_mask, &foot_mask);
    if (st != ROT_OK) {
        return st;
    }
    double tie_eq = eq_ratio - 0.015;
    double least = fmin(fmin(tie_eq, rival_floor), (eq_ratio < 0.9999) ? 0.65 : ROT_NO_FLOOR);
    for (size_t i = 0U; i < sc; ++i) {
        /* If the matched overlap strip itself repeats verbatim elsewhere in curr, edge alignment is ambiguous. */
        rot_agreement fself =
            rot_plane_compare_above(&page->curr_plane, curr_mask, &page->curr_plane, foot_mask, sdx[i], sdy[i], tie_eq);
        if (fself.overlap >= min_ov && fself.textured >= min_tex && weighs_enough(&fself, support) &&
            (double)fself.equal / (double)fself.textured >= tie_eq) {
            *out_found = true;
            return ROT_OK;
        }
        int64_t rx = (int64_t)x + (int64_t)sdx[i];
        int64_t ry = (int64_t)y + (int64_t)sdy[i];
        if (!coords_in_bounds(rx, ry)) {
            continue;
        }
        st = rot_page_read_ref(page, canvas, (int32_t)rx, (int32_t)ry);
        if (st != ROT_OK) {
            return st;
        }
        const uint8_t *probe_mask = get_ref_mask(page);
        rot_agreement agr =
            rot_plane_compare_above(&page->ref_plane, probe_mask, &page->curr_plane, foot_mask, 0, 0, least);
        if (agr.overlap >= min_ov && agr.textured >= min_tex && weighs_enough(&agr, support)) {
            double req = (double)agr.equal / (double)agr.textured;
            if (req >= least) {
                *out_found = true;
                return ROT_OK;
            }
        }
    }
    return ROT_OK;
}

static bool is_near_active(const rot_page *page, uint32_t part_id, int32_t x, int32_t y) {
    if (page->state != ROT_STATE_TRACKING || part_id != page->active_part) {
        return false;
    }
    int64_t dx = (int64_t)x - (int64_t)page->parts[part_id].last_x;
    int64_t dy = (int64_t)y - (int64_t)page->parts[part_id].last_y;
    if (dx < 0) {
        dx = -dx;
    }
    if (dy < 0) {
        dy = -dy;
    }
    return dx < (int64_t)page->width / 2 && dy < (int64_t)page->height / 2;
}

static bool is_stationary_active(const rot_page *page, uint32_t part_id, int32_t x, int32_t y) {
    return page->state == ROT_STATE_TRACKING && part_id == page->active_part && x == page->parts[part_id].last_x &&
           y == page->parts[part_id].last_y;
}

static bool is_expected_step(const rot_page *page, uint32_t part_id, int32_t x, int32_t y) {
    if (page->state != ROT_STATE_TRACKING || part_id != page->active_part) {
        return false;
    }
    if (is_stationary_active(page, part_id, x, y)) {
        return true;
    }
    const rot_part_rec *ap = &page->parts[part_id];
    if (!ap->has_vel) {
        return false;
    }
    double tol = ap->steady_moves >= 2U ? fmin(12.0, 4.0 + 2.0 * ap->jitter) : 12.0;
    return hypot((double)x - (ap->last_fx + ap->vel_x), (double)y - (ap->last_fy + ap->vel_y)) <= tol;
}

static bool off_velocity(const rot_page *page, uint32_t part_id, int32_t x, int32_t y) {
    return page->parts[part_id].has_vel && !is_expected_step(page, part_id, x, y);
}

/* Anchor votes as they would count without the index thinning that long pages apply. */
static uint64_t full_votes(const rot_page *page, const exact_eval *ev) {
    uint32_t level = rot_anchor_index_level(page->index);
    return (uint64_t)ev->votes << (level > 8U ? 8U : level);
}

static bool has_rival_votes(const exact_eval *winner, const exact_eval *rival) {
    return (uint64_t)rival->votes * 2U >= winner->votes;
}

static bool explains_more(const exact_eval *winner, const exact_eval *rival) {
    return has_rival_votes(winner, rival) && rival->agr.equal >= winner->agr.equal && rival->eq_ratio >= 0.50;
}

static bool explains_nearly_as_well(const exact_eval *winner, const exact_eval *rival) {
    return has_rival_votes(winner, rival) && (uint64_t)rival->agr.equal * 2U >= winner->agr.equal &&
           rival->eq_ratio >= 0.90 * winner->eq_ratio;
}

/* Every textured block agrees over a third of the view, and no nearly perfect candidate explains much more of it. */
static bool is_conclusive(const rot_page *page, const exact_eval *ev, const exact_eval *evals, size_t eval_count) {
    if (ev->eq_ratio < 0.9999 || ev->agr.overlap * 3U < (uint64_t)page->width * (uint64_t)page->height) {
        return false;
    }
    for (size_t i = 0U; i < eval_count; ++i) {
        const exact_eval *other = &evals[i];
        if (other->valid && other->part == ev->part &&
            (other->eq_ratio >= 0.95 || (other->eq_ratio >= 0.88 && other->votes > (uint64_t)ev->votes * 2U)) &&
            (uint64_t)other->agr.equal * 2U >= (uint64_t)ev->agr.equal * 3U) {
            return false;
        }
    }
    return true;
}

/* Lines of text also draw candidates onto common rows and columns. On a real grid at least half the view agrees with
 * itself one cell on both ways, or nearly all of it one way. */
static bool view_shows_grid(const rot_page *page, const uint8_t *mask, rot_grid grid) {
    const rot_plane *view = &page->curr_plane;
    rot_agreement across = rot_plane_compare(view, mask, view, mask, (int32_t)grid.x, 0);
    rot_agreement down = rot_plane_compare(view, mask, view, mask, 0, (int32_t)grid.y);
    if (across.textured == 0U || down.textured == 0U) {
        return true;
    }
    double a = (double)across.equal / (double)across.textured;
    double d = (double)down.equal / (double)down.textured;
    return fmin(a, d) >= 0.5 || fmax(a, d) >= 0.8;
}

/* Candidates with real votes that share a row and others that share a column show content that repeats both ways. */
static rot_grid find_candidate_grid(const exact_eval *evals, size_t eval_count) {
    uint32_t top = 0U;
    for (size_t i = 0U; i < eval_count; ++i) {
        top = evals[i].votes > top ? evals[i].votes : top;
    }
    rot_grid grid = {0};
    for (size_t i = 0U; i < eval_count; ++i) {
        for (size_t j = 0U; j < i; ++j) {
            const exact_eval *a = &evals[i];
            const exact_eval *b = &evals[j];
            if (a->part != b->part || a->eq_ratio < 0.25 || b->eq_ratio < 0.25 || (uint64_t)a->votes * 8U < top ||
                (uint64_t)b->votes * 8U < top) {
                continue;
            }
            uint32_t dx = (uint32_t)abs(a->x - b->x);
            uint32_t dy = (uint32_t)abs(a->y - b->y);
            if (dy < ROT_RIVAL_DIST_PX && dx >= ROT_RIVAL_DIST_PX && (grid.x == 0U || dx < grid.x)) {
                grid.x = dx;
            } else if (dx < ROT_RIVAL_DIST_PX && dy >= ROT_RIVAL_DIST_PX && (grid.y == 0U || dy < grid.y)) {
                grid.y = dy;
            }
        }
    }
    return grid.x > 0U && grid.y > 0U ? grid : (rot_grid){0};
}

/* Repeating content can match where the page is not, so a step needs more than its pixels: motion or anchor votes. */
static bool is_doubtful_step(const rot_page *page, const exact_eval *winner, const exact_eval *evals,
                             size_t eval_count) {
    bool expected = is_expected_step(page, winner->part, winner->x, winner->y);
    uint64_t votes = full_votes(page, winner);
    bool weak = winner->eq_ratio < 0.88;
    bool sparse = weak && votes * 2U < (uint64_t)winner->agr.textured * 3U;
    if (!expected) {
        if (winner->agr.textured < min_textured_blocks(page->width, page->height, 8U)) {
            return true;
        }
        /* Repeated anchors never vote, so a match with almost no votes lies wholly on repeating content. */
        if (votes < 16U && votes * 8U < winner->agr.textured) {
            return true;
        }
        if (weak && votes * 4U < winner->agr.textured) {
            return true;
        }
    }
    bool tracked = page->state == ROT_STATE_TRACKING && winner->part == page->active_part;
    bool conclusive = is_conclusive(page, winner, evals, eval_count);
    uint64_t rival_votes = 0U;
    for (size_t i = 0U; i < eval_count; ++i) {
        const exact_eval *ev = &evals[i];
        if (!ev->valid || ev->part != winner->part || same_spot(ev->x, ev->y, winner->x, winner->y)) {
            continue;
        }
        rival_votes += ev->votes;
        /* A prediction cannot outweigh a competing alignment with much stronger anchor support. */
        if (!conclusive && ev->votes > (uint64_t)winner->votes * 2U &&
            ((ev->eq_ratio >= 0.88 && explains_nearly_as_well(winner, ev)) ||
             ev->agr.equal >= (uint64_t)winner->agr.equal * 2U)) {
            return true;
        }
        /* A stationary first estimate has no motion history to distinguish copies. */
        if (is_stationary_active(page, winner->part, winner->x, winner->y) && !page->parts[winner->part].has_vel &&
            winner->eq_ratio < 0.995 && explains_nearly_as_well(winner, ev)) {
            return true;
        }
        /* Without a tracked position even a perfect match yields to a candidate that explains more of the view. */
        if (!expected && ((!conclusive && explains_nearly_as_well(winner, ev)) ||
                          (!(tracked && conclusive) && explains_more(winner, ev)))) {
            return true;
        }
        if (sparse && (ev->eq_ratio >= 0.50 * winner->eq_ratio ||
                       (has_rival_votes(winner, ev) && (uint64_t)ev->agr.equal * 2U >= winner->agr.equal))) {
            return true;
        }
        /* The page stopped where one more step would land on a copy: nearly the whole view is still in place. */
        if (is_stationary_active(page, ev->part, ev->x, ev->y) && ev->eq_ratio >= 0.95 &&
            ev->eq_ratio >= winner->eq_ratio - 0.02 && ev->agr.equal > winner->agr.equal) {
            return true;
        }
    }
    /* Weak pixel evidence cannot confirm a prediction when most anchors point elsewhere. */
    return weak && votes * 2U < winner->agr.textured && rival_votes > winner->votes;
}

static rot_status verify_exact_unique(rot_page *page, uint32_t part_id, int32_t x, int32_t y, double eq_ratio,
                                      uint32_t support, rot_grid grid, const uint8_t *curr_mask, bool *out_unique,
                                      bool *out_ambiguous) {
    *out_unique = true;
    *out_ambiguous = false;
    rot_status st = rot_page_read_ref(page, page->parts[part_id].canvas, x, y);
    if (st != ROT_OK) {
        return st;
    }
    const uint8_t *ref_mask = get_ref_mask(page);

    bool near_active = is_near_active(page, part_id, x, y);
    if (!near_active) {
        rot_agreement base = rot_plane_compare(&page->ref_plane, ref_mask, &page->curr_plane, curr_mask, 0, 0);
        if (base.overlap < min_overlap_pixels(page->width, page->height, 8U)) {
            *out_unique = false;
            return ROT_OK;
        }
    }

    if (!is_expected_step(page, part_id, x, y)) {
        const uint8_t *foot_mask = NULL;
        st = grid.x > 0U ? ROT_OK : find_view_grid(page, curr_mask, &grid);
        if (st == ROT_OK && grid.x > 0U) {
            st = mask_footprint(page, ref_mask, curr_mask, &foot_mask);
        }
        if (st != ROT_OK) {
            return st;
        }
        if (grid.x > 0U && !footprint_is_distinct(page, foot_mask, grid)) {
            *out_unique = false;
            *out_ambiguous = true;
            return ROT_OK;
        }
    }

    periodic_lag_set rivals = {0};
    bool strong_rival = false;
    double floor_eq = (!near_active && eq_ratio < 0.9999) ? 0.45 : ROT_NO_FLOOR;
    st = find_exact_rivals(page, ref_mask, curr_mask, eq_ratio, floor_eq, support, &rivals, &strong_rival);
    if (st != ROT_OK) {
        return st;
    }
    if (rivals.count > 0U) {
        int32_t sx = x;
        int32_t sy = y;
        if (eq_ratio >= 0.995 && continuity_settles_periodic(page, part_id, x, y, &rivals, &sx, &sy) && sx == x &&
            sy == y) {
            return ROT_OK;
        }
        *out_unique = false;
        *out_ambiguous = true;
        return ROT_OK;
    }
    if (strong_rival) {
        *out_unique = false;
        *out_ambiguous = true;
        return ROT_OK;
    }
    /* Probe shifted canvas positions whenever a jump, lost recovery, or off-velocity periodic candidate occurs. */
    const rot_part_rec *ap = part_id < page->part_count ? &page->parts[part_id] : NULL;
    bool on_vel = ap != NULL && page->state == ROT_STATE_TRACKING && part_id == page->active_part && ap->has_vel &&
                  hypot((double)x - (ap->last_fx + ap->vel_x), (double)y - (ap->last_fy + ap->vel_y)) <= 12.0;
    if (!near_active || (ap != NULL && ap->has_vel && !on_vel)) {
        bool canvas_rival = false;
        st = check_canvas_periodic_rivals(page, page->parts[part_id].canvas, x, y, eq_ratio, 1.0, support, ref_mask,
                                          curr_mask, &canvas_rival);
        if (st != ROT_OK) {
            return st;
        }
        if (canvas_rival) {
            *out_unique = false;
            *out_ambiguous = true;
        }
    }
    return ROT_OK;
}

static const exact_eval *pick_dominant_eval(const exact_eval *near_ratio, size_t near_count, uint32_t best_blocks) {
    size_t dom_idx = 0U;
    size_t dom_count = 0U;
    uint32_t block_floor = (uint32_t)((double)best_blocks * 0.70);
    for (size_t i = 0; i < near_count; ++i) {
        if (near_ratio[i].agr.equal >= block_floor || near_ratio[i].agr.equal + 8U >= best_blocks) {
            dom_idx = i;
            dom_count++;
        }
    }
    return dom_count == 1U ? &near_ratio[dom_idx] : NULL;
}

static bool has_trusted_active_votes(const rot_page *page, const exact_eval *ev) {
    if (ev->votes >= 20U) {
        return true;
    }
    if (ev->eq_ratio < 0.998 || ev->agr.equal < 32U) {
        return false;
    }
    uint32_t level = rot_anchor_index_level(page->index);
    uint32_t shift = level > 3U ? 3U : level;
    uint32_t min_votes = 20U >> shift;
    if (min_votes < 4U) {
        min_votes = 4U;
    }
    return ev->votes >= min_votes;
}

static bool is_trusted_active_eval(const rot_page *page, uint32_t part_id, const exact_eval *ev) {
    if (page->state != ROT_STATE_TRACKING || part_id != page->active_part || ev->eq_ratio < 0.995) {
        return false;
    }
    const rot_part_rec *ap = &page->parts[part_id];
    bool on_vel = ap->has_vel &&
                  hypot((double)ev->x - (ap->last_fx + ap->vel_x), (double)ev->y - (ap->last_fy + ap->vel_y)) <= 12.0;
    return (is_near_active(page, part_id, ev->x, ev->y) || on_vel) && has_trusted_active_votes(page, ev);
}

static bool stronger_support(const exact_eval *a, const exact_eval *b) {
    if (a->agr.equal != b->agr.equal) {
        return a->agr.equal > b->agr.equal;
    }
    if (a->agr.overlap != b->agr.overlap) {
        return a->agr.overlap > b->agr.overlap;
    }
    return a->votes > b->votes;
}

/* A brightness shift preserves correlation even when it destroys exact block agreement. */
static bool stronger_continuation(const rot_page *page, const exact_eval *evals, size_t count, uint32_t part,
                                  rot_agreement own) {
    if (page->state != ROT_STATE_TRACKING || part == page->active_part) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        const exact_eval *ev = &evals[i];
        if (ev->valid && is_expected_step(page, ev->part, ev->x, ev->y) && ev->al_ratio >= 0.95 &&
            ev->agr.alike > own.alike && ev->agr.overlap * 2U > (uint64_t)page->width * page->height &&
            (own.alike < 0.90 * own.textured || (ev->eq_ratio < 0.48 && ev->agr.overlap > own.overlap * 2U))) {
            return true;
        }
    }
    return false;
}

static bool has_rival_signal(const exact_eval *winner, const exact_eval *evals, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        const exact_eval *ev = &evals[i];
        if (ev->valid && ev->part == winner->part && !same_spot(ev->x, ev->y, winner->x, winner->y) &&
            has_rival_votes(winner, ev) && ev->eq_ratio >= 0.25) {
            return true;
        }
    }
    return false;
}

static bool select_part_winner(const rot_page *page, uint32_t part_id, const exact_eval *evals, size_t eval_count,
                               rot_match_hit *out_hit, bool *out_ambiguous, bool *out_needs_rival_check) {
    *out_needs_rival_check = false;
    assert(eval_count <= ROT_EVAL_MAX);
    exact_eval passed[ROT_EVAL_MAX];
    size_t pass_count = 0;
    double best_eq = 0.0;
    double second_eq = 0.0;
    const exact_eval *best = NULL;

    for (size_t i = 0; i < eval_count && pass_count < sizeof passed / sizeof *passed; ++i) {
        if (!evals[i].valid || evals[i].part != part_id) {
            continue;
        }
        if (evals[i].eq_ratio > best_eq ||
            (best != NULL && evals[i].eq_ratio == best_eq && stronger_support(&evals[i], best))) {
            second_eq = best_eq;
            best_eq = evals[i].eq_ratio;
            best = &evals[i];
        } else if (evals[i].eq_ratio > second_eq) {
            second_eq = evals[i].eq_ratio;
        }
        bool stationary = is_stationary_active(page, part_id, evals[i].x, evals[i].y);
        bool allow_partial = is_near_active(page, part_id, evals[i].x, evals[i].y);
        if (exact_passes_strict(page, &evals[i].agr, stationary) ||
            (allow_partial && exact_passes_partial(page, &evals[i].agr))) {
            passed[pass_count++] = evals[i];
        }
    }
    if (pass_count == 0U) {
        return false;
    }

    /* Tight rival band keeps a clean table match from tying with a shifted-row candidate. */
    exact_eval near_ratio[ROT_EVAL_MAX];
    size_t near_count = 0;
    uint32_t best_blocks = 0U;
    bool best_conclusive = best != NULL && is_conclusive(page, best, evals, eval_count);
    double band = best_eq >= 0.92 ? 0.02 : 0.06;
    for (size_t i = 0; i < pass_count; ++i) {
        bool stationary = is_stationary_active(page, part_id, passed[i].x, passed[i].y);
        bool strict = exact_passes_strict(page, &passed[i].agr, stationary);
        if (!strict && best_eq - second_eq < 0.15 && pass_count > 1U) {
            continue;
        }
        /* A thin perfect overlap is weaker evidence than a larger one that a few changed blocks keep from perfect. */
        bool larger = !best_conclusive && best != NULL && strict && passed[i].eq_ratio >= 0.88 &&
                      passed[i].agr.equal > best->agr.equal && (uint64_t)passed[i].votes * 4U >= best->votes;
        if (passed[i].eq_ratio >= best_eq - band || larger) {
            near_ratio[near_count++] = passed[i];
            if (passed[i].agr.equal > best_blocks) {
                best_blocks = passed[i].agr.equal;
            }
        }
    }
    if (near_count == 0U) {
        *out_ambiguous = true;
        return false;
    }

    size_t chosen = 0;
    const exact_eval *winner = NULL;
    if (near_count > 1U) {
        winner = continuity_settles(page, part_id, near_ratio, near_count, &chosen)
                     ? &near_ratio[chosen]
                     : pick_dominant_eval(near_ratio, near_count, best_blocks);
    } else if ((near_ratio[0].eq_ratio >= 0.88 &&
                exact_passes_strict(page, &near_ratio[0].agr,
                                    is_stationary_active(page, part_id, near_ratio[0].x, near_ratio[0].y))) ||
               best_eq - second_eq >= 0.15) {
        winner = &near_ratio[0];
    }
    if (winner == NULL || is_doubtful_step(page, winner, evals, eval_count)) {
        *out_ambiguous = true;
        return false;
    }

    if (stronger_continuation(page, evals, eval_count, part_id, winner->agr)) {
        return false;
    }

    *out_needs_rival_check = !is_trusted_active_eval(page, part_id, winner) || second_eq >= 0.40 ||
                             has_rival_signal(winner, evals, eval_count);
    *out_hit = (rot_match_hit){
        .part = part_id,
        .x = winner->x,
        .y = winner->y,
        .fx = (double)winner->x,
        .fy = (double)winner->y,
        .exact = true,
        .score = winner->eq_ratio,
        .equal = winner->agr.equal,
        .overlap = winner->agr.overlap,
    };
    return true;
}

static rot_status maybe_append_active_probe(rot_page *page, const uint8_t *curr_mask, int32_t px, int32_t py,
                                            exact_eval *evals, size_t *io_count, size_t cap) {
    if (*io_count >= cap) {
        return ROT_OK;
    }
    uint32_t pid = page->active_part;
    for (size_t j = 0U; j < *io_count; ++j) {
        if (evals[j].part == pid && same_spot(evals[j].x, evals[j].y, px, py)) {
            return ROT_OK;
        }
    }
    rot_status st = evaluate_exact_candidate(page, curr_mask, pid, px, py, 0U, &evals[*io_count]);
    if (st != ROT_OK) {
        return st;
    }
    if (evals[*io_count].valid) {
        (*io_count)++;
    }
    return ROT_OK;
}

static rot_status evaluate_raw_offsets(rot_page *page, const uint8_t *curr_mask, const rot_offset *raw,
                                       size_t raw_count, exact_eval *evals, size_t *out_count) {
    size_t eval_count = 0U;
    for (size_t i = 0; i < raw_count && eval_count < ROT_VERIFY_LIMIT; ++i) {
        bool dup = false;
        bool part_trusted = false;
        uint32_t part_top_votes = 0U;
        for (size_t j = 0; j < eval_count; ++j) {
            if (evals[j].part == raw[i].part) {
                if (evals[j].votes > part_top_votes) {
                    part_top_votes = evals[j].votes;
                }
                if (is_trusted_active_eval(page, evals[j].part, &evals[j])) {
                    part_trusted = true;
                }
                if (same_spot(evals[j].x, evals[j].y, raw[i].x, raw[i].y)) {
                    dup = true;
                    break;
                }
            }
        }
        if (dup || raw[i].votes < 2U) {
            continue;
        }
        uint32_t part_floor = part_trusted ? (part_top_votes / 2U) : (part_top_votes / 8U);
        if (part_floor < 3U) {
            part_floor = 2U;
        }
        if (part_top_votes > 0U && raw[i].votes < part_floor) {
            continue;
        }
        rot_status st = evaluate_exact_candidate(page, curr_mask, raw[i].part, raw[i].x, raw[i].y, raw[i].votes,
                                                 &evals[eval_count]);
        if (st != ROT_OK) {
            return st;
        }
        if (evals[eval_count].valid) {
            eval_count++;
        }
    }
    *out_count = eval_count;
    return ROT_OK;
}

/* A thin, imperfect match in one part beside far more support in another is a copy, and would join the two parts. */
static void drop_thin_copies(const rot_page *page, rot_match_result *res) {
    uint32_t most = 0U;
    for (size_t i = 0U; i < res->hit_count; ++i) {
        most = res->hits[i].equal > most ? res->hits[i].equal : most;
    }
    size_t kept = 0U;
    for (size_t i = 0U; i < res->hit_count; ++i) {
        const rot_match_hit *hit = &res->hits[i];
        bool thin = hit->overlap * 4U < (uint64_t)page->width * page->height;
        if (!thin || hit->score >= 0.995 || (uint64_t)hit->equal * 2U >= most) {
            res->hits[kept++] = *hit;
        }
    }
    res->hit_count = kept;
}

static rot_status try_exact_match(rot_page *page, const uint8_t *curr_mask, exact_eval evals[ROT_EVAL_MAX],
                                  size_t *out_eval_count, rot_match_result *out) {
    *out = (rot_match_result){.kind = ROT_MATCH_NONE};
    uint32_t level_mask = rot_anchor_index_level_mask(page->index);
    rot_status st = rot_anchors_find_level(&page->curr_plane, curr_mask, level_mask, &page->curr_anchors);
    if (st != ROT_OK) {
        return st;
    }
    page->curr_anchors_level_mask = level_mask;

    rot_offset raw[ROT_EXACT_CAND_MAX];
    size_t raw_count = 0U;
    st = rot_anchor_index_locate_min(page->index, &page->curr_anchors, 2U, raw, ROT_EXACT_CAND_MAX, &raw_count);
    if (st != ROT_OK) {
        return st;
    }
    size_t eval_count = 0U;
    st = evaluate_raw_offsets(page, curr_mask, raw, raw_count, evals, &eval_count);
    if (st != ROT_OK) {
        return st;
    }

    /* Probe stationary and predicted positions unless anchors already found a strong continuous match. */
    if (page->state == ROT_STATE_TRACKING && page->active_part < page->part_count &&
        page->parts[page->active_part].alive) {
        bool have_strong_active = false;
        for (size_t i = 0U; i < eval_count; ++i) {
            if (evals[i].valid && is_trusted_active_eval(page, evals[i].part, &evals[i])) {
                have_strong_active = true;
                break;
            }
        }
        if (!have_strong_active) {
            const rot_part_rec *ap = &page->parts[page->active_part];
            st = maybe_append_active_probe(page, curr_mask, ap->last_x, ap->last_y, evals, &eval_count, ROT_EVAL_MAX);
            if (st != ROT_OK) {
                return st;
            }
            if (ap->has_vel) {
                int32_t pred_x = 0;
                int32_t pred_y = 0;
                if (round_coord_in_bounds(ap->last_fx + ap->vel_x, &pred_x) &&
                    round_coord_in_bounds(ap->last_fy + ap->vel_y, &pred_y)) {
                    st = maybe_append_active_probe(page, curr_mask, pred_x, pred_y, evals, &eval_count, ROT_EVAL_MAX);
                    if (st != ROT_OK) {
                        return st;
                    }
                }
            }
        }
    }

    *out_eval_count = eval_count;
    rot_grid grid = find_candidate_grid(evals, eval_count);
    if (grid.x > 0U && !view_shows_grid(page, curr_mask, grid)) {
        grid = (rot_grid){0};
    }
    bool any_ambiguous = false;
    for (size_t p = 0; p < page->part_count; ++p) {
        if (!page->parts[p].alive) {
            continue;
        }
        rot_match_hit hit = {0};
        bool amb = false;
        bool need_rival = false;
        if (select_part_winner(page, (uint32_t)p, evals, eval_count, &hit, &amb, &need_rival)) {
            if (need_rival || grid.x > 0U) {
                bool unique = true;
                bool p_amb = false;
                st = verify_exact_unique(page, (uint32_t)p, hit.x, hit.y, hit.score, hit.equal, grid, curr_mask,
                                         &unique, &p_amb);
                if (st != ROT_OK) {
                    return st;
                }
                if (!unique) {
                    if (p_amb) {
                        any_ambiguous = true;
                    }
                    continue;
                }
            }
            st = match_result_push(out, hit);
            if (st != ROT_OK) {
                return st;
            }
        } else if (amb) {
            any_ambiguous = true;
        }
    }

    drop_thin_copies(page, out);
    if (any_ambiguous && out->hit_count == 0U) {
        rot_page_match_result_free(out);
        *out = (rot_match_result){.kind = ROT_MATCH_AMBIGUOUS};
        return ROT_OK;
    }
    if (out->hit_count == 1U) {
        out->kind = ROT_MATCH_ONE;
    } else if (out->hit_count > 1U) {
        out->kind = ROT_MATCH_JOIN;
    }
    return ROT_OK;
}

static bool motion_accepted(const rot_page *page, const rot_motion *est) {
    uint32_t min_blocks = min_textured_blocks(page->width, page->height, 8U);
    if (est->blocks < min_blocks) {
        return false;
    }
    if (!isfinite(est->x) || !isfinite(est->y) || !isfinite(est->agreement) || !isfinite(est->rival)) {
        return false;
    }
    double ax = fabs(est->x);
    double ay = fabs(est->y);
    if (ax >= (double)page->width || ay >= (double)page->height) {
        return false;
    }
    double ov_w = (double)page->width - ax;
    double ov_h = (double)page->height - ay;
    double min_dim_w = page->width < 64U ? (double)page->width * 0.4 : 32.0;
    double min_dim_h = page->height < 64U ? (double)page->height * 0.4 : 32.0;
    if (ov_w < min_dim_w || ov_h < min_dim_h ||
        ov_w * ov_h < (double)min_overlap_pixels(page->width, page->height, 10U)) {
        return false;
    }

    double margin = est->agreement - est->rival;
    /* Unrelated text reached 0.70 while true crf-34 text reached 0.97; maps reach >=0.71 with rival <=0.18. */
    if (est->agreement >= 0.82 && margin >= 0.15 &&
        (est->rival <= 0.65 || (est->agreement >= 0.94 && margin >= 0.20))) {
        return true;
    }
    if (est->agreement >= 0.68 && est->rival <= 0.35 && margin >= 0.30) {
        return true;
    }
    return false;
}

static rot_status ensure_motion_work(rot_page *page) {
    if (page->motion != NULL) {
        return ROT_OK;
    }
    return rot_motion_open(page->width, page->height, &page->motion);
}

static rot_status ensure_motion_target_prepared(rot_page *page, const uint8_t *curr_mask) {
    rot_status st = ensure_motion_work(page);
    if (st != ROT_OK) {
        return st;
    }
    if (!page->motion_target_prepared) {
        rot_motion_prepare_target(page->motion, &page->curr_plane, curr_mask);
        page->motion_target_prepared = true;
    }
    return ROT_OK;
}

enum {
    DIFF_REACH = 7, /* the largest shift of brightness that is tried and the tolerance around it */
    DIFF_BINS = 2 * DIFF_REACH + 1,
    DIFF_FAR = DIFF_BINS, /* the bin of a usable pixel that differs by more */
    DIFF_MASKED,
    DIFF_CHUNK = 224, /* pixels, few enough for a count to fit one byte */
    DIFF_CHECK_ROWS = 64,
    DIFF_PARTS = 16,
    DIFF_STRONG = 16, /* the step of brightness that makes a strong edge */
    DIFF_CLOSE_PCT = 95, /* the share of pixels that has to be close */
    DIFF_EDGE_ROWS = 96,
    DIFF_EDGES = 32, /* strong edges that are enough to go by */
    DIFF_SHIFT = 4, /* the largest shift of brightness that whole planes are weighed at */
};

/* One row of two placed planes; the masks may be NULL. */
typedef struct diff_row {
    const uint8_t *a;
    const uint8_t *b;
    const uint8_t *a_mask;
    const uint8_t *b_mask;
} diff_row;

typedef struct diff_counts {
    uint64_t usable;
    int64_t sum;
    uint64_t near[DIFF_BINS]; /* usable pixels by difference, from -DIFF_REACH up */
} diff_counts;

/* Pixels weighed against one shift of brightness: how many, how many within the tolerance, and how far off in sum. */
typedef struct diff_score {
    uint64_t usable;
    uint64_t close;
    uint64_t sum_abs;
} diff_score;

ROT_AVX2_CLONES
static void count_diff_row(const diff_row *row, uint32_t len, diff_counts *counts) {
    static const uint8_t none[DIFF_CHUNK] = {0};
    /* The mask has a loop of its own, or the compiler branches on it and vectorizes nothing. */
    uint8_t keep[DIFF_CHUNK];
    uint8_t bins[DIFF_CHUNK];
    for (uint32_t x = 0U; x < len; x += DIFF_CHUNK) {
        const uint32_t n = len - x < DIFF_CHUNK ? len - x : DIFF_CHUNK;
        const uint8_t *restrict a = row->a + x;
        const uint8_t *restrict b = row->b + x;
        const uint8_t *restrict ma = row->a_mask != NULL ? row->a_mask + x : none;
        const uint8_t *restrict mb = row->b_mask != NULL ? row->b_mask + x : none;
        uint32_t sum_a = 0U;
        uint32_t sum_b = 0U;
        for (uint32_t i = 0U; i < n; ++i) {
            keep[i] = (uint8_t)(ma[i] | mb[i]) == 0U ? UINT8_MAX : 0U;
        }
        for (uint32_t i = 0U; i < n; ++i) {
            uint8_t va = a[i] & keep[i];
            uint8_t vb = b[i] & keep[i];
            uint8_t gap = va > vb ? (uint8_t)(va - vb) : (uint8_t)(vb - va);
            uint8_t near = (uint8_t)(vb - va + DIFF_REACH);
            uint8_t bin = gap <= DIFF_REACH ? near : (uint8_t)DIFF_FAR;
            bins[i] = (uint8_t)((bin & keep[i]) | (DIFF_MASKED & (uint8_t)~keep[i]));
            sum_a += va;
            sum_b += vb;
        }
        counts->sum += (int64_t)sum_b - (int64_t)sum_a;
        uint8_t masked = 0U;
        for (uint32_t i = 0U; i < n; ++i) {
            masked = (uint8_t)(masked + (bins[i] == DIFF_MASKED));
        }
        counts->usable += n - masked;
        for (uint32_t k = 0U; k < DIFF_BINS; ++k) {
            uint8_t count = 0U;
            for (uint32_t i = 0U; i < n; ++i) {
                count = (uint8_t)(count + (bins[i] == k));
            }
            counts->near[k] += count;
        }
    }
}

/* Every usable pixel counts for total. Those on an edge of the first plane count for strong or soft as well, and where
 * edges is set each pixel has a neighbour to its left and above. */
ROT_AVX2_CLONES
static void weigh_diff_row(const diff_row *row, uint32_t from, uint32_t len, uint32_t stride, int shift, uint32_t tol,
                           bool edges, diff_score *total, diff_score *strong, diff_score *soft) {
    static const uint8_t none[DIFF_CHUNK] = {0};
    for (uint32_t x = from; x < len; x += DIFF_CHUNK) {
        const uint32_t n = len - x < DIFF_CHUNK ? len - x : DIFF_CHUNK;
        const uint8_t *restrict a = row->a + x;
        const uint8_t *restrict b = row->b + x;
        const uint8_t *restrict left = edges ? a - 1 : a;
        const uint8_t *restrict up = edges ? a - stride : a;
        const uint8_t *restrict ma = row->a_mask != NULL ? row->a_mask + x : none;
        const uint8_t *restrict mb = row->b_mask != NULL ? row->b_mask + x : none;
        uint32_t sum = 0U;
        uint32_t strong_sum = 0U;
        uint32_t soft_sum = 0U;
        uint16_t strong_n = 0U;
        uint16_t strong_close = 0U;
        uint16_t soft_n = 0U;
        uint16_t soft_close = 0U;
        for (uint32_t i = 0U; i < n; ++i) {
            uint16_t keep = (ma[i] | mb[i]) == 0U ? UINT16_MAX : 0U;
            int16_t diff = (int16_t)(b[i] - a[i] - shift);
            uint16_t far = (uint16_t)((diff < 0 ? -diff : diff) & keep);
            int16_t gx = (int16_t)(a[i] - left[i]);
            int16_t gy = (int16_t)(a[i] - up[i]);
            uint16_t ax = (uint16_t)(gx < 0 ? -gx : gx);
            uint16_t ay = (uint16_t)(gy < 0 ? -gy : gy);
            uint16_t step = ax > ay ? ax : ay;
            uint16_t is_strong = step >= DIFF_STRONG ? keep : 0U;
            uint16_t is_soft = step >= 6U ? (uint16_t)(keep & ~is_strong) : 0U;
            uint16_t is_close = far <= tol ? 1U : 0U;
            sum += far;
            strong_sum += far & is_strong;
            soft_sum += far & is_soft;
            strong_n = (uint16_t)(strong_n + (is_strong & 1U));
            soft_n = (uint16_t)(soft_n + (is_soft & 1U));
            strong_close = (uint16_t)(strong_close + (is_close & is_strong));
            soft_close = (uint16_t)(soft_close + (is_close & is_soft));
        }
        total->sum_abs += sum;
        *strong = (diff_score){strong->usable + strong_n, strong->close + strong_close, strong->sum_abs + strong_sum};
        *soft = (diff_score){soft->usable + soft_n, soft->close + soft_close, soft->sum_abs + soft_sum};
    }
}

/* Counts the pixels on a strong edge of the first plane, and those of them that differ by more than reach. There is a
 * row above, and a pixel to the left of the first one. */
ROT_AVX2_CLONES
static void count_edge_row(const diff_row *row, uint32_t len, uint32_t stride, uint8_t reach, uint64_t *out_edges,
                           uint64_t *out_off) {
    static const uint8_t none[DIFF_CHUNK] = {0};
    for (uint32_t x = 0U; x < len; x += DIFF_CHUNK) {
        const uint32_t n = len - x < DIFF_CHUNK ? len - x : DIFF_CHUNK;
        const uint8_t *restrict a = row->a + x;
        const uint8_t *restrict b = row->b + x;
        const uint8_t *restrict left = a - 1;
        const uint8_t *restrict up = a - stride;
        const uint8_t *restrict ma = row->a_mask != NULL ? row->a_mask + x : none;
        const uint8_t *restrict mb = row->b_mask != NULL ? row->b_mask + x : none;
        uint8_t edges = 0U;
        uint8_t off = 0U;
        for (uint32_t i = 0U; i < n; ++i) {
            uint8_t across = a[i] > left[i] ? (uint8_t)(a[i] - left[i]) : (uint8_t)(left[i] - a[i]);
            uint8_t down = a[i] > up[i] ? (uint8_t)(a[i] - up[i]) : (uint8_t)(up[i] - a[i]);
            uint8_t gap = a[i] > b[i] ? (uint8_t)(a[i] - b[i]) : (uint8_t)(b[i] - a[i]);
            uint8_t step = across > down ? across : down;
            uint8_t edge = step >= DIFF_STRONG ? 1U : 0U;
            edge &= (uint8_t)(ma[i] | mb[i]) == 0U ? 1U : 0U;
            edges = (uint8_t)(edges + edge);
            off = (uint8_t)(off + (edge & (gap > reach ? 1U : 0U)));
        }
        *out_edges += edges;
        *out_off += off;
    }
}

static uint64_t count_close(const diff_counts *counts, int shift, uint32_t tol) {
    uint64_t close = 0U;
    for (int d = shift - (int)tol; d <= shift + (int)tol; ++d) {
        close += counts->near[d + DIFF_REACH];
    }
    return close;
}

/* The shift of brightness that brings most pixels within the tolerance, the nearest to mean of equals. */
static int best_diff_shift(const diff_counts *counts, double mean, uint32_t tol, int max_shift, uint64_t *out_close) {
    int best_s = 0;
    uint64_t best_close = 0U;
    double best_dist = 1e30;
    for (int s = -max_shift; s <= max_shift; ++s) {
        uint64_t close = count_close(counts, s, tol);
        double dist = fabs((double)s - mean);
        if (close > best_close || (close == best_close && dist < best_dist)) {
            best_close = close;
            best_s = s;
            best_dist = dist;
        }
    }
    *out_close = best_close;
    return best_s;
}

static bool diff_score_passes(const diff_score *score, double *out_l1) {
    if (score->usable == 0U || score->close * 100U < score->usable * DIFF_CLOSE_PCT) {
        return false;
    }
    *out_l1 = (double)score->sum_abs / (double)score->usable;
    return true;
}

/* Where b laid over a at (ox, oy) covers it: the first pixel in b and the size. */
typedef struct diff_overlap {
    uint32_t x0;
    uint32_t y0;
    uint32_t width;
    uint32_t height;
} diff_overlap;

static bool find_diff_overlap(const rot_plane *plane, int32_t ox, int32_t oy, diff_overlap *out) {
    int64_t x0 = ox < 0 ? -(int64_t)ox : 0;
    int64_t y0 = oy < 0 ? -(int64_t)oy : 0;
    int64_t width = (int64_t)plane->width - (ox < 0 ? -(int64_t)ox : ox);
    int64_t height = (int64_t)plane->height - (oy < 0 ? -(int64_t)oy : oy);
    if (width <= 0 || height <= 0) {
        return false;
    }
    *out = (diff_overlap){(uint32_t)x0, (uint32_t)y0, (uint32_t)width, (uint32_t)height};
    return true;
}

static diff_row diff_row_at(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b, const uint8_t *b_mask,
                            const diff_overlap *over, int32_t ox, int32_t oy, uint32_t r) {
    size_t boff = (size_t)(over->y0 + r) * b->width + over->x0;
    size_t aoff = (size_t)((int64_t)over->y0 + r + oy) * a->width + (size_t)((int64_t)over->x0 + ox);
    return (diff_row){
        .a = a->luma + aoff,
        .b = b->luma + boff,
        .a_mask = a_mask != NULL ? a_mask + aoff : NULL,
        .b_mask = b_mask != NULL ? b_mask + boff : NULL,
    };
}

/* Two planes with one placed on the other, whose rows are weighed side by side. */
typedef struct diff_job {
    const rot_plane *a;
    const uint8_t *a_mask;
    const rot_plane *b;
    const uint8_t *b_mask;
    diff_overlap over;
    int32_t ox;
    int32_t oy;
    uint32_t tol;
    uint32_t y_step;
    int shift; /* of brightness */
    uint32_t first; /* the row that part 0 begins with, counted in steps */
    uint32_t rows;
    diff_counts counts[DIFF_PARTS];
    diff_score total[DIFF_PARTS];
    diff_score strong[DIFF_PARTS];
    diff_score soft[DIFF_PARTS];
} diff_job;

static diff_row diff_job_row(const diff_job *job, uint32_t r) {
    return diff_row_at(job->a, job->a_mask, job->b, job->b_mask, &job->over, job->ox, job->oy, r);
}

static void count_diff_part(void *context, uint32_t part) {
    diff_job *job = context;
    diff_counts counts = {0};
    uint32_t end = rot_crew_share(job->rows, DIFF_PARTS, part + 1U);
    for (uint32_t r = rot_crew_share(job->rows, DIFF_PARTS, part); r < end; ++r) {
        diff_row row = diff_job_row(job, (job->first + r) * job->y_step);
        count_diff_row(&row, job->over.width, &counts);
    }
    job->counts[part] = counts;
}

/* Finds the shift of brightness that brings at least min_pct of the pixels of every y_step-th row within tol. */
static bool find_flicker_shift(diff_job *job, uint32_t min_pct, uint64_t *out_usable) {
    const int max_shift = job->y_step > 1U ? 5 : DIFF_SHIFT;
    const uint32_t rows = (job->over.height + job->y_step - 1U) / job->y_step;
    diff_counts counts = {0};
    uint64_t close = 0U;
    for (job->first = 0U; job->first < rows; job->first += job->rows) {
        job->rows = rows - job->first < DIFF_CHECK_ROWS ? rows - job->first : DIFF_CHECK_ROWS;
        rot_crew_run(DIFF_PARTS, count_diff_part, job);
        for (uint32_t i = 0U; i < DIFF_PARTS; ++i) {
            counts.usable += job->counts[i].usable;
            counts.sum += job->counts[i].sum;
            for (uint32_t k = 0U; k < DIFF_BINS; ++k) {
                counts.near[k] += job->counts[i].near[k];
            }
        }
        /* Too many pixels may already be off, even if every one to come were close. */
        (void)best_diff_shift(&counts, 0.0, job->tol, max_shift, &close);
        uint64_t most = counts.usable + (uint64_t)(rows - job->first - job->rows) * job->over.width;
        if ((counts.usable - close) * 100U > most * (100U - min_pct)) {
            return false;
        }
    }
    uint64_t min_ov = min_overlap_pixels(job->a->width, job->a->height, 16U);
    if (job->y_step > 1U) {
        min_ov = (min_ov + job->y_step - 1U) / job->y_step;
    }
    if (counts.usable < min_ov || counts.usable == 0U) {
        return false;
    }
    double mean = (double)counts.sum / (double)counts.usable;
    if (mean < -(double)max_shift - 0.5 || mean > (double)max_shift + 0.5) {
        return false;
    }
    job->shift = best_diff_shift(&counts, mean, job->tol, max_shift, &close);
    *out_usable = counts.usable;
    return close * 100U >= counts.usable * min_pct;
}

static void weigh_diff_part(void *context, uint32_t part) {
    diff_job *job = context;
    const diff_overlap *over = &job->over;
    diff_score total = {0};
    diff_score strong = {0};
    diff_score soft = {0};
    uint32_t end = rot_crew_share(over->height, DIFF_PARTS, part + 1U);
    for (uint32_t r = rot_crew_share(over->height, DIFF_PARTS, part); r < end; ++r) {
        diff_row row = diff_job_row(job, r);
        const bool has_up = (int64_t)over->y0 + r + job->oy > 0;
        const bool has_left = (int64_t)over->x0 + job->ox > 0;
        const uint32_t plain = !has_up ? over->width : has_left ? 0U : 1U;
        const uint32_t stride = job->a->width;
        weigh_diff_row(&row, 0U, plain, stride, job->shift, job->tol, false, &total, &strong, &soft);
        weigh_diff_row(&row, plain, over->width, stride, job->shift, job->tol, true, &total, &strong, &soft);
    }
    job->total[part] = total;
    job->strong[part] = strong;
    job->soft[part] = soft;
}

static void add_diff_score(diff_score *sum, const diff_score *more) {
    sum->usable += more->usable;
    sum->close += more->close;
    sum->sum_abs += more->sum_abs;
}

static void count_edge_part(void *context, uint32_t part) {
    diff_job *job = context;
    uint64_t edges = 0U;
    uint64_t off = 0U;
    uint32_t end = rot_crew_share(job->rows, DIFF_PARTS, part + 1U);
    for (uint32_t r = rot_crew_share(job->rows, DIFF_PARTS, part); r < end; ++r) {
        /* The first row and column may have no neighbour, so they are left to weigh_diff_row. */
        diff_row row = diff_job_row(job, job->first + r + 1U);
        row.a += 1;
        row.b += 1;
        row.a_mask = row.a_mask != NULL ? row.a_mask + 1 : NULL;
        row.b_mask = row.b_mask != NULL ? row.b_mask + 1 : NULL;
        count_edge_row(&row, job->over.width - 1U, job->a->width, (uint8_t)(DIFF_SHIFT + job->tol), &edges, &off);
    }
    job->strong[part] = (diff_score){.usable = edges, .close = edges - off};
}

/* Counts strong edges and those of them that are close at any shift of brightness, until so many are off that no more
 * than most edges can make up for them. Returns whether that happened. */
static bool edges_are_off(diff_job *job, uint64_t most, diff_score *out) {
    *out = (diff_score){0};
    const uint32_t rows = job->over.height - 1U;
    for (job->first = 0U; job->first < rows; job->first += job->rows) {
        job->rows = rows - job->first < DIFF_EDGE_ROWS ? rows - job->first : DIFF_EDGE_ROWS;
        rot_crew_run(DIFF_PARTS, count_edge_part, job);
        for (uint32_t i = 0U; i < DIFF_PARTS; ++i) {
            add_diff_score(out, &job->strong[i]);
        }
        if (out->usable >= DIFF_EDGES && (out->usable - out->close) * 100U > most * (100U - DIFF_CLOSE_PCT)) {
            return true;
        }
    }
    return false;
}

/* The most strong edges that a plane can have wherever another one is laid on it. */
static uint64_t count_strong_edges(const rot_plane *plane, const uint8_t *mask) {
    diff_job job;
    job.a = plane;
    job.a_mask = mask;
    job.b = plane;
    job.b_mask = NULL;
    job.ox = 0;
    job.oy = 0;
    job.tol = 0U;
    job.y_step = 1U;
    diff_score all = {0};
    if (find_diff_overlap(plane, 0, 0, &job.over)) {
        (void)edges_are_off(&job, UINT64_MAX / 100U, &all);
    }
    /* As if every pixel of the first row and column were on one. */
    return all.usable + plane->width + plane->height;
}

static bool eval_flicker_shift(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b, const uint8_t *b_mask,
                               int32_t ox, int32_t oy, uint32_t tol, uint32_t y_step, uint64_t most_edges,
                               double *out_edge_l1, double *out_total_l1) {
    diff_job job;
    job.a = a;
    job.a_mask = a_mask;
    job.b = b;
    job.b_mask = b_mask;
    job.ox = ox;
    job.oy = oy;
    job.tol = tol;
    job.y_step = y_step;
    diff_score total = {0};
    diff_score edges = {0};
    if (!find_diff_overlap(a, ox, oy, &job.over) || (y_step == 1U && edges_are_off(&job, most_edges, &edges)) ||
        !find_flicker_shift(&job, y_step > 1U ? 80U : DIFF_CLOSE_PCT, &total.usable)) {
        return false;
    }
    if (y_step > 1U) {
        return true;
    }
    diff_score strong = {0};
    diff_score soft = {0};
    rot_crew_run(DIFF_PARTS, weigh_diff_part, &job);
    for (uint32_t i = 0U; i < DIFF_PARTS; ++i) {
        add_diff_score(&total, &job.total[i]);
        add_diff_score(&strong, &job.strong[i]);
        add_diff_score(&soft, &job.soft[i]);
    }
    *out_total_l1 = (double)total.sum_abs / (double)total.usable;
    /* Never bypass the edge guard; fall back to >= 6 gradient pixels when strong edges are sparse. */
    if (strong.usable < DIFF_EDGES) {
        strong = (diff_score){strong.usable + soft.usable, strong.close + soft.close, strong.sum_abs + soft.sum_abs};
    }
    return diff_score_passes(&strong, out_edge_l1);
}

static bool try_upgrade_integer_or_flicker(rot_page *page, rot_canvas *canvas, int32_t ix, int32_t iy, bool near_int,
                                           const uint8_t *curr_mask, int32_t *out_x, int32_t *out_y,
                                           rot_status *out_st) {
    *out_st = rot_page_read_ref(page, canvas, ix, iy);
    if (*out_st != ROT_OK) {
        return false;
    }
    const uint8_t *ref_mask = get_ref_mask(page);
    if (near_int) {
        rot_agreement agr0 = rot_plane_compare(&page->ref_plane, ref_mask, &page->curr_plane, curr_mask, 0, 0);
        if (exact_passes_strict(page, &agr0, false)) {
            *out_x = ix;
            *out_y = iy;
            return true;
        }
    }

    uint32_t pre_step = page->height >= 64U ? 8U : 1U;
    static const int32_t PRE_X[5] = {0, 1, -1, 0, 0};
    static const int32_t PRE_Y[5] = {0, 0, 0, 1, -1};
    bool maybe_flicker = false;
    for (size_t i = 0U; i < 5U; ++i) {
        if (eval_flicker_shift(&page->ref_plane, ref_mask, &page->curr_plane, curr_mask, PRE_X[i], PRE_Y[i], 2U,
                               pre_step, 0U, NULL, NULL)) {
            maybe_flicker = true;
            break;
        }
    }
    if (!maybe_flicker) {
        return false;
    }

    bool found = false;
    int32_t best_ox = 0;
    int32_t best_oy = 0;
    double best_edge_l1 = 1e30;
    double best_total_l1 = 1e30;
    const uint64_t most_edges = count_strong_edges(&page->ref_plane, ref_mask);
    for (int32_t oy = -1; oy <= 1; ++oy) {
        for (int32_t ox = -1; ox <= 1; ++ox) {
            if (!coords_in_bounds((int64_t)ix + ox, (int64_t)iy + oy)) {
                continue;
            }
            double edge_l1 = 0.0;
            double total_l1 = 0.0;
            if (!eval_flicker_shift(&page->ref_plane, ref_mask, &page->curr_plane, curr_mask, ox, oy, 2U, 1U,
                                    most_edges, &edge_l1, &total_l1)) {
                continue;
            }
            if (!found || edge_l1 < best_edge_l1 - 1e-6 ||
                (fabs(edge_l1 - best_edge_l1) <= 1e-6 && total_l1 < best_total_l1)) {
                found = true;
                best_ox = ox;
                best_oy = oy;
                best_edge_l1 = edge_l1;
                best_total_l1 = total_l1;
            }
        }
    }
    if (!found) {
        return false;
    }

    rot_agreement agr = rot_plane_compare(&page->ref_plane, ref_mask, &page->curr_plane, curr_mask, best_ox, best_oy);
    double al = agr.textured > 0U ? (double)agr.alike / (double)agr.textured : 0.0;
    if (agr.textured >= min_textured_blocks(page->width, page->height, 4U) && al >= 0.96) {
        *out_x = ix + best_ox;
        *out_y = iy + best_oy;
        return true;
    }
    return false;
}

static bool held_periodic_step_ok(double best_d, double sec_d, const periodic_lag_set *rivals) {
    double min_period = 1e30;
    for (size_t i = 0U; i < rivals->count; ++i) {
        double p = hypot((double)rivals->dx[i], (double)rivals->dy[i]);
        if (p > 0.0 && p < min_period) {
            min_period = p;
        }
    }
    double max_step = min_period < 1e20 ? fmin(48.0, 0.35 * min_period) : 48.0;
    return best_d >= 4.0 && best_d <= max_step && sec_d >= 80.0 && sec_d >= 2.5 * best_d;
}

static rot_status settle_recovered_periodic(rot_page *page, rot_canvas *canvas, uint32_t part_id, bool is_held,
                                            int32_t ix, int32_t iy, const periodic_lag_set *rivals,
                                            const uint8_t *curr_mask, int32_t *io_x, int32_t *io_y, bool *out_ok,
                                            bool *out_periodic) {
    *out_ok = false;
    int32_t chosen_x = ix;
    int32_t chosen_y = iy;
    if (is_held) {
        double best_d = hypot((double)chosen_x - page->held_fx, (double)chosen_y - page->held_fy);
        double sec_d = 1e30;
        for (size_t i = 0U; i < rivals->count; ++i) {
            int32_t cx = ix + rivals->dx[i];
            int32_t cy = iy + rivals->dy[i];
            double d = hypot((double)cx - page->held_fx, (double)cy - page->held_fy);
            if (d < best_d) {
                sec_d = best_d;
                best_d = d;
                chosen_x = cx;
                chosen_y = cy;
            } else if (d < sec_d) {
                sec_d = d;
            }
        }
        if (!held_periodic_step_ok(best_d, sec_d, rivals)) {
            return ROT_OK;
        }
        if (out_periodic != NULL) {
            *out_periodic = true;
        }
    } else if (!continuity_settles_periodic(page, part_id, ix, iy, rivals, &chosen_x, &chosen_y)) {
        return ROT_OK;
    }

    /* Re-verify the chosen offset directly against the canvas when re-centred to a periodic alias. */
    if (chosen_x != ix || chosen_y != iy) {
        if (!coords_in_bounds(chosen_x, chosen_y)) {
            return ROT_OK;
        }
        rot_status st = rot_page_read_ref(page, canvas, chosen_x, chosen_y);
        if (st != ROT_OK) {
            return st;
        }
        const uint8_t *ref_mask = get_ref_mask(page);
        rot_agreement vagr = rot_plane_compare(&page->ref_plane, ref_mask, &page->curr_plane, curr_mask, 0, 0);
        if (vagr.overlap < min_overlap_pixels(page->width, page->height, 16U) ||
            vagr.textured < min_textured_blocks(page->width, page->height, 4U) ||
            (double)vagr.equal / (double)vagr.textured < 0.995) {
            return ROT_OK;
        }
    }
    *io_x = chosen_x;
    *io_y = chosen_y;
    *out_ok = true;
    return ROT_OK;
}

/* Recovers a lossless integer match missed by anchors when repeating patterns saturated the index. */
static rot_status recover_exact_from_motion(rot_page *page, rot_canvas *canvas, uint32_t part_id, bool is_held,
                                            const rot_motion *est, int32_t ax, int32_t ay, const uint8_t *curr_mask,
                                            rot_match_hit *out, bool *out_found, bool *out_periodic) {
    *out_found = false;
    if (out_periodic != NULL) {
        *out_periodic = false;
    }
    if (!isfinite(est->x) || !isfinite(est->y) || !isfinite(est->agreement)) {
        return ROT_OK;
    }
    if (est->agreement < 0.90 || est->blocks < min_textured_blocks(page->width, page->height, 8U)) {
        return ROT_OK;
    }
    double fx = (double)ax + est->x;
    double fy = (double)ay + est->y;
    int32_t ix = 0;
    int32_t iy = 0;
    if (!round_coord_in_bounds(fx, &ix) || !round_coord_in_bounds(fy, &iy) || fabs(fx - (double)ix) > 0.15 ||
        fabs(fy - (double)iy) > 0.15) {
        return ROT_OK;
    }

    rot_status st = rot_page_read_ref(page, canvas, ix, iy);
    if (st != ROT_OK) {
        return st;
    }
    const uint8_t *ref_mask = get_ref_mask(page);
    rot_agreement agr = rot_plane_compare(&page->ref_plane, ref_mask, &page->curr_plane, curr_mask, 0, 0);
    if (!is_held && page->state == ROT_STATE_TRACKING && page->prev_same_part && part_id == page->active_part &&
        (agr.textured == 0U || (double)agr.equal / (double)agr.textured < 0.995)) {
        const rot_part_rec *ap = &page->parts[part_id];
        int64_t dx64 = (int64_t)ix - (int64_t)ap->last_x;
        int64_t dy64 = (int64_t)iy - (int64_t)ap->last_y;
        int64_t adx = dx64 < 0 ? -dx64 : dx64;
        int64_t ady = dy64 < 0 ? -dy64 : dy64;
        if ((adx >= 4 || ady >= 4) && adx < (int64_t)page->width && ady < (int64_t)page->height) {
            mask_stationary_contradictions(page, (int32_t)dx64, (int32_t)dy64);
            page->ref_mask_valid = false;
            ref_mask = page->ref_mask;
            rot_agreement masked = rot_plane_compare(&page->ref_plane, ref_mask, &page->curr_plane, curr_mask, 0, 0);
            if (masked.overlap >= min_overlap_pixels(page->width, page->height, 16U) &&
                masked.textured >= min_textured_blocks(page->width, page->height, 4U)) {
                agr = masked;
            }
        }
    }
    if (agr.overlap < min_overlap_pixels(page->width, page->height, 16U) ||
        agr.textured < min_textured_blocks(page->width, page->height, 4U)) {
        return ROT_OK;
    }
    double eq = (double)agr.equal / (double)agr.textured;
    if (eq < 0.995) {
        return ROT_OK;
    }

    periodic_lag_set rivals = {0};
    bool strong_rival = false;
    st = find_exact_rivals(page, ref_mask, curr_mask, eq, ROT_NO_FLOOR, agr.equal, &rivals, &strong_rival);
    if (st != ROT_OK) {
        return st;
    }
    int32_t chosen_x = ix;
    int32_t chosen_y = iy;
    if (rivals.count > 0U) {
        bool settled = false;
        st = settle_recovered_periodic(page, canvas, part_id, is_held, ix, iy, &rivals, curr_mask, &chosen_x, &chosen_y,
                                       &settled, out_periodic);
        if (st != ROT_OK || !settled) {
            return st;
        }
    }

    *out = (rot_match_hit){
        .part = part_id,
        .x = chosen_x,
        .y = chosen_y,
        .fx = (double)chosen_x,
        .fy = (double)chosen_y,
        .exact = true,
        .score = eq,
    };
    *out_found = true;
    return ROT_OK;
}

static rot_status verify_approx_not_periodic(rot_page *page, rot_canvas *canvas, uint32_t part_id, int32_t ix,
                                             int32_t iy, bool upgraded_exact, double eq_hint, const uint8_t *curr_mask,
                                             bool *out_ok, bool *out_periodic) {
    *out_ok = true;
    if (upgraded_exact) {
        bool unique = true;
        bool amb = false;
        rot_status st = verify_exact_unique(page, part_id, ix, iy, 0.995, 0U, (rot_grid){0}, curr_mask, &unique, &amb);
        if (st != ROT_OK) {
            return st;
        }
        if (!unique) {
            *out_ok = false;
            if (out_periodic != NULL && amb) {
                *out_periodic = true;
            }
        }
        return ROT_OK;
    }
    rot_status st = rot_page_read_ref(page, canvas, ix, iy);
    if (st != ROT_OK) {
        return st;
    }
    const uint8_t *chk_mask = get_ref_mask(page);
    /* Blended content rarely matches exactly, so any rival with a comparable share of exact blocks is a real one. */
    rot_agreement own = rot_plane_compare(&page->ref_plane, chk_mask, &page->curr_plane, curr_mask, 0, 0);
    double own_eq = own.textured > 0U ? (double)own.equal / (double)own.textured : 0.0;
    double rival_floor = fmax(0.25, 0.60 * own_eq);
    bool canvas_rival = false;
    st = check_canvas_periodic_rivals(page, canvas, ix, iy, eq_hint, rival_floor, 0U, chk_mask, curr_mask,
                                      &canvas_rival);
    if (st != ROT_OK) {
        return st;
    }
    if (canvas_rival) {
        *out_ok = false;
        if (out_periodic != NULL) {
            *out_periodic = true;
        }
    }
    return ROT_OK;
}

/* Blending softens edges. Compare both displacements on the same raw pixels, allowing one luma step per frame. */
static bool edges_favour_prediction(const rot_page *page, const uint8_t *mask, int32_t dx, int32_t dy, int32_t px,
                                    int32_t py) {
    int32_t w = (int32_t)page->width;
    int32_t h = (int32_t)page->height;
    uint64_t predicted = 0U;
    uint64_t estimated = 0U;
    uint64_t edges = 0U;
    for (int32_t y = 1; y < h; ++y) {
        if (y + dy < 0 || y + dy >= h || y + py < 0 || y + py >= h) {
            continue;
        }
        for (int32_t x = 1; x < w; ++x) {
            if (x + dx < 0 || x + dx >= w || x + px < 0 || x + px >= w) {
                continue;
            }
            size_t i = (size_t)y * page->width + (size_t)x;
            const uint8_t *curr = &page->curr_plane.luma[i];
            int v = *curr;
            if (abs(v - curr[-1]) < 16 && abs(v - curr[-w]) < 16) {
                continue;
            }
            size_t a = (size_t)(y + dy) * page->width + (size_t)(x + dx);
            size_t b = (size_t)(y + py) * page->width + (size_t)(x + px);
            if (mask != NULL && (mask[i] || mask[a] || mask[b])) {
                continue;
            }
            edges++;
            estimated += abs(v - page->prev_plane.luma[a]) <= 2;
            predicted += abs(v - page->prev_plane.luma[b]) <= 2;
        }
    }
    return predicted >= 32U && predicted * 2U >= edges && predicted > estimated * 2U;
}

static void refine_steady_step(const rot_page *page, const uint8_t *mask, rot_match_hit *hit) {
    if (hit->exact || !page->prev_same_part || !is_expected_step(page, hit->part, hit->x, hit->y)) {
        return;
    }
    const rot_part_rec *part = &page->parts[hit->part];
    double fx = part->last_fx + part->vel_x;
    double fy = part->last_fy + part->vel_y;
    int32_t px = 0;
    int32_t py = 0;
    if (part->steady_moves < 3U || part->jitter > 0.05 || !round_coord_in_bounds(fx, &px) ||
        !round_coord_in_bounds(fy, &py) || fabs(fx - px) > 0.05 || fabs(fy - py) > 0.05 ||
        (int64_t)abs(px - hit->x) + abs(py - hit->y) != 1) {
        return;
    }
    if (edges_favour_prediction(page, mask, hit->x - part->last_x, hit->y - part->last_y, px - part->last_x,
                                py - part->last_y)) {
        hit->x = px;
        hit->y = py;
        hit->fx = (double)px;
        hit->fy = (double)py;
    }
}

static rot_status estimate_against_canvas(rot_page *page, rot_canvas *canvas, uint32_t part_id, int32_t ax, int32_t ay,
                                          const rot_motion_hint *hint, const uint8_t *curr_mask, bool allow_exact_rec,
                                          bool is_held, rot_match_hit *out, bool *out_found, bool *out_periodic) {
    *out_found = false;
    if (out_periodic != NULL) {
        *out_periodic = false;
    }
    if (!coords_in_bounds(ax, ay)) {
        return ROT_OK;
    }
    rot_status st = ensure_motion_target_prepared(page, curr_mask);
    if (st != ROT_OK) {
        return st;
    }
    st = rot_page_read_ref(page, canvas, ax, ay);
    if (st != ROT_OK) {
        return st;
    }
    const uint8_t *ref_mask = get_ref_mask(page);

    rot_motion est = {0};
    st = rot_motion_estimate(page->motion, &page->ref_plane, ref_mask, &page->curr_plane, curr_mask, hint, &est);
    if (st == ROT_ERR_EMPTY) {
        return ROT_OK;
    }
    if (st != ROT_OK) {
        return st;
    }
    if (!motion_accepted(page, &est)) {
        if (allow_exact_rec) {
            return recover_exact_from_motion(page, canvas, part_id, is_held, &est, ax, ay, curr_mask, out, out_found,
                                             out_periodic);
        }
        return ROT_OK;
    }

    double fx = (double)ax + est.x;
    double fy = (double)ay + est.y;
    int32_t ix = 0;
    int32_t iy = 0;
    if (!round_coord_in_bounds(fx, &ix) || !round_coord_in_bounds(fy, &iy)) {
        return ROT_OK;
    }

    bool upgraded_exact = false;
    bool near_int = fabs(fx - (double)ix) <= 0.25 && fabs(fy - (double)iy) <= 0.25;
    if (near_int || est.agreement >= 0.85) {
        int32_t ux = ix;
        int32_t uy = iy;
        rot_status ust = ROT_OK;
        if (try_upgrade_integer_or_flicker(page, canvas, ix, iy, near_int, curr_mask, &ux, &uy, &ust)) {
            upgraded_exact = true;
            ix = ux;
            iy = uy;
            fx = (double)ux;
            fy = (double)uy;
        } else if (ust != ROT_OK) {
            return ust;
        }
    }

    if (!is_held && (!is_near_active(page, part_id, ix, iy) || off_velocity(page, part_id, ix, iy))) {
        bool non_periodic = true;
        st = verify_approx_not_periodic(page, canvas, part_id, ix, iy, upgraded_exact, est.agreement, curr_mask,
                                        &non_periodic, out_periodic);
        if (st != ROT_OK || !non_periodic) {
            return st;
        }
    }

    *out = (rot_match_hit){
        .part = part_id,
        .x = ix,
        .y = iy,
        .fx = fx,
        .fy = fy,
        .exact = upgraded_exact,
        .score = est.agreement,
    };
    *out_found = true;
    return ROT_OK;
}

static void clamp_anchor_to_bounds(const rot_box *bounds, uint32_t w, uint32_t h, int32_t *io_x, int32_t *io_y) {
    int32_t max_x = bounds->x1 - (int32_t)w;
    int32_t max_y = bounds->y1 - (int32_t)h;
    if (max_x < bounds->x0) {
        max_x = bounds->x0;
    }
    if (max_y < bounds->y0) {
        max_y = bounds->y0;
    }
    if (*io_x < bounds->x0) {
        *io_x = bounds->x0;
    }
    if (*io_x > max_x) {
        *io_x = max_x;
    }
    if (*io_y < bounds->y0) {
        *io_y = bounds->y0;
    }
    if (*io_y > max_y) {
        *io_y = max_y;
    }
}

static rot_status try_approx_part(rot_page *page, uint32_t part_id, const uint8_t *curr_mask, bool use_pred,
                                  rot_match_hit *out_hit, bool *out_found) {
    *out_found = false;
    rot_part_rec *part = &page->parts[part_id];
    rot_box bounds = {0};
    if (!rot_canvas_bounds(part->canvas, &bounds)) {
        return ROT_OK;
    }
    bool allow_rec = (page->state == ROT_STATE_TRACKING && part_id == page->active_part);

    int32_t ax = part->last_x;
    int32_t ay = part->last_y;
    rot_motion_hint hint = {0};
    const rot_motion_hint *hint_ptr = NULL;

    if (use_pred && part->has_vel) {
        double pred_x = part->last_fx + part->vel_x;
        double pred_y = part->last_fy + part->vel_y;
        int32_t px = 0;
        int32_t py = 0;
        if (round_coord_in_bounds(pred_x, &px) && round_coord_in_bounds(pred_y, &py)) {
            ax = px;
            ay = py;
            clamp_anchor_to_bounds(&bounds, page->width, page->height, &ax, &ay);
            /* Keep a tight full-resolution hint radius when velocity is steady to avoid coarse-pyramid bias. */
            if (part->steady_moves >= 2U && part->jitter <= 3.5) {
                double tight_r = 4.0 + 1.5 * part->jitter;
                if (tight_r > 6.0) {
                    tight_r = 6.0;
                }
                rot_motion_hint tight = {.x = pred_x - (double)ax, .y = pred_y - (double)ay, .radius = tight_r};
                rot_status st = estimate_against_canvas(page, part->canvas, part_id, ax, ay, &tight, curr_mask,
                                                        allow_rec, false, out_hit, out_found, NULL);
                if (st != ROT_OK || *out_found) {
                    return st;
                }
            }
            double rad = 32.0 + 0.5 * hypot(part->vel_x, part->vel_y);
            if (rad > 160.0) {
                rad = 160.0;
            }
            hint = (rot_motion_hint){
                .x = pred_x - (double)ax,
                .y = pred_y - (double)ay,
                .radius = rad,
            };
            hint_ptr = &hint;
        }
    }

    rot_status st = estimate_against_canvas(page, part->canvas, part_id, ax, ay, hint_ptr, curr_mask, allow_rec, false,
                                            out_hit, out_found, NULL);
    if (st != ROT_OK || *out_found) {
        return st;
    }

    if (ax != part->last_x || ay != part->last_y) {
        return estimate_against_canvas(page, part->canvas, part_id, part->last_x, part->last_y, NULL, curr_mask,
                                       allow_rec, false, out_hit, out_found, NULL);
    }
    return ROT_OK;
}

/* An approximate jump is doubtful on a thin overlap, where most blocks do not look alike, or when a candidate elsewhere
 * shares as many identical blocks. */
static rot_status drop_doubtful_approx(rot_page *page, const uint8_t *curr_mask, const exact_eval *evals,
                                       size_t eval_count, const rot_match_hit *hit, bool *io_found) {
    if (!*io_found || hit->exact || is_expected_step(page, hit->part, hit->x, hit->y)) {
        return ROT_OK;
    }
    rot_status st = rot_page_read_ref(page, page->parts[hit->part].canvas, hit->x, hit->y);
    if (st != ROT_OK) {
        return st;
    }
    rot_agreement own = rot_plane_compare(&page->ref_plane, get_ref_mask(page), &page->curr_plane, curr_mask, 0, 0);
    if (own.overlap * 4U < (uint64_t)page->width * page->height || (uint64_t)own.alike * 2U < own.textured ||
        stronger_continuation(page, evals, eval_count, hit->part, own)) {
        *io_found = false;
        return ROT_OK;
    }
    double own_eq = own.textured > 0U ? (double)own.equal / (double)own.textured : 0.0;
    for (size_t i = 0U; i < eval_count; ++i) {
        const exact_eval *ev = &evals[i];
        if (!ev->valid || (ev->part == hit->part && same_spot(ev->x, ev->y, hit->x, hit->y))) {
            continue;
        }
        if (ev->eq_ratio >= 0.12 && ev->eq_ratio >= 0.70 * own_eq && ev->agr.equal * 5U >= own.equal * 4U) {
            *io_found = false;
            return ROT_OK;
        }
    }
    return ROT_OK;
}

static rot_status try_approx_match(rot_page *page, const uint8_t *curr_mask, const exact_eval *evals, size_t eval_count,
                                   rot_match_result *out) {
    *out = (rot_match_result){.kind = ROT_MATCH_NONE};

    bool has_other_alive = false;
    for (size_t p = 0U; p < page->part_count; ++p) {
        if (page->parts[p].alive && p != page->active_part) {
            has_other_alive = true;
            break;
        }
    }

    /* Try active part first, then check other parts when lost or when extending the active part's edge. */
    bool check_others = (page->state == ROT_STATE_LOST) && has_other_alive;
    if (page->active_part < page->part_count && page->parts[page->active_part].alive) {
        rot_match_hit hit = {0};
        bool found = false;
        rot_status st =
            try_approx_part(page, page->active_part, curr_mask, page->state == ROT_STATE_TRACKING, &hit, &found);
        if (st == ROT_OK) {
            st = drop_doubtful_approx(page, curr_mask, evals, eval_count, &hit, &found);
        }
        if (st != ROT_OK) {
            return st;
        }
        if (found) {
            refine_steady_step(page, curr_mask, &hit);
            st = match_result_push(out, hit);
            if (st != ROT_OK) {
                return st;
            }
            const rot_part_rec *ap = &page->parts[page->active_part];
            if (has_other_alive && (hit.x < ap->min_x || hit.x > ap->max_x || hit.y < ap->min_y || hit.y > ap->max_y)) {
                check_others = true;
            }
        }
    }

    if (check_others) {
        size_t checked = 0;
        for (size_t p = page->part_count; p-- > 0 && checked < 4U;) {
            if (!page->parts[p].alive || p == page->active_part) {
                continue;
            }
            checked++;
            rot_match_hit hit = {0};
            bool found = false;
            rot_status st = try_approx_part(page, (uint32_t)p, curr_mask, false, &hit, &found);
            if (st != ROT_OK) {
                return st;
            }
            if (!found) {
                rot_box b = {0};
                if (rot_canvas_bounds(page->parts[p].canvas, &b)) {
                    int32_t top_x = b.x0;
                    int32_t top_y = b.y0;
                    if (top_x != page->parts[p].last_x || top_y != page->parts[p].last_y) {
                        st = estimate_against_canvas(page, page->parts[p].canvas, (uint32_t)p, top_x, top_y, NULL,
                                                     curr_mask, false, false, &hit, &found, NULL);
                        if (st != ROT_OK) {
                            return st;
                        }
                    }
                }
            }
            st = drop_doubtful_approx(page, curr_mask, evals, eval_count, &hit, &found);
            if (st != ROT_OK) {
                return st;
            }
            if (found) {
                st = match_result_push(out, hit);
                if (st != ROT_OK) {
                    return st;
                }
            }
        }
    }

    if (out->hit_count == 1U) {
        out->kind = ROT_MATCH_ONE;
    } else if (out->hit_count > 1U) {
        out->kind = ROT_MATCH_JOIN;
    }
    return ROT_OK;
}

rot_status rot_page_match_parts(rot_page *page, const uint8_t *curr_mask, rot_match_result *out) {
    exact_eval evals[ROT_EVAL_MAX];
    size_t eval_count = 0U;
    rot_status st = try_exact_match(page, curr_mask, evals, &eval_count, out);
    if (st != ROT_OK) {
        rot_page_match_result_free(out);
        return st;
    }
    if (out->kind != ROT_MATCH_NONE) {
        return ROT_OK;
    }
    if (rot_page_curr_is_blank(page, curr_mask)) {
        return ROT_OK;
    }
    st = try_approx_match(page, curr_mask, evals, eval_count, out);
    if (st != ROT_OK) {
        rot_page_match_result_free(out);
    }
    return st;
}

static rot_status verify_held_exact(rot_page *page, const uint8_t *curr_mask, int32_t hx, int32_t hy, double heq,
                                    rot_match_hit *out_hit, bool *out_found, bool *out_periodic) {
    rot_status st = rot_page_read_ref(page, page->held_canvas, hx, hy);
    if (st != ROT_OK) {
        return st;
    }
    const uint8_t *ref_mask = get_ref_mask(page);
    periodic_lag_set rivals = {0};
    bool strong_rival = false;
    st = find_exact_rivals(page, ref_mask, curr_mask, heq, (heq < 0.88) ? 0.35 : ROT_NO_FLOOR, 0U, &rivals,
                           &strong_rival);
    if (st != ROT_OK) {
        return st;
    }
    if (strong_rival) {
        return ROT_OK;
    }
    if (rivals.count > 0U) {
        double best_d = hypot((double)hx - page->held_fx, (double)hy - page->held_fy);
        double sec_d = 1e30;
        for (size_t i = 0U; i < rivals.count; ++i) {
            double d = hypot((double)(hx + rivals.dx[i]) - page->held_fx, (double)(hy + rivals.dy[i]) - page->held_fy);
            if (d < best_d) {
                sec_d = best_d;
                best_d = d;
            } else if (d < sec_d) {
                sec_d = d;
            }
        }
        if (!held_periodic_step_ok(best_d, sec_d, &rivals)) {
            return ROT_OK;
        }
        *out_periodic = true;
    }
    *out_hit = (rot_match_hit){
        .x = hx,
        .y = hy,
        .fx = (double)hx,
        .fy = (double)hy,
        .exact = true,
        .score = heq,
    };
    *out_found = true;
    return ROT_OK;
}

static rot_status try_held_predicted(rot_page *page, const uint8_t *curr_mask, rot_match_hit *out_hit, bool *out_found,
                                     bool *out_periodic) {
    int32_t px = 0;
    int32_t py = 0;
    if (!round_coord_in_bounds(page->held_fx + page->held_vx, &px) ||
        !round_coord_in_bounds(page->held_fy + page->held_vy, &py)) {
        return ROT_OK;
    }
    rot_status st = rot_page_read_ref(page, page->held_canvas, px, py);
    if (st != ROT_OK) {
        return st;
    }
    const uint8_t *ref_mask = get_ref_mask(page);
    rot_agreement agr = rot_plane_compare(&page->ref_plane, ref_mask, &page->curr_plane, curr_mask, 0, 0);
    if (agr.overlap >= min_overlap_pixels(page->width, page->height, 16U) &&
        agr.textured >= min_textured_blocks(page->width, page->height, 4U) &&
        (double)agr.equal / (double)agr.textured >= 0.995) {
        *out_hit = (rot_match_hit){
            .x = px,
            .y = py,
            .fx = (double)px,
            .fy = (double)py,
            .exact = true,
            .score = (double)agr.equal / (double)agr.textured,
        };
        *out_found = true;
        *out_periodic = true;
    }
    return ROT_OK;
}

static rot_status match_held(rot_page *page, const uint8_t *curr_mask, rot_match_hit *out_hit, bool *out_found,
                             bool *out_periodic) {
    *out_found = false;
    *out_periodic = false;
    if (!page->has_held || page->held_canvas == NULL || page->held_index == NULL) {
        return ROT_OK;
    }

    if (page->curr_anchors_level_mask != 0U) {
        rot_status ast = rot_anchors_find_level(&page->curr_plane, curr_mask, 0U, &page->curr_anchors);
        if (ast != ROT_OK) {
            return ast;
        }
        page->curr_anchors_level_mask = 0U;
    }

    rot_offset raw[8];
    size_t raw_count = 0U;
    rot_status st = rot_anchor_index_locate_min(page->held_index, &page->curr_anchors, 2U, raw, 8U, &raw_count);
    if (st != ROT_OK) {
        return st;
    }
    exact_eval passed[8];
    size_t pass_count = 0U;
    double best_eq = 0.0;

    for (size_t i = 0; i < raw_count && i < 8U; ++i) {
        if (!coords_in_bounds(raw[i].x, raw[i].y)) {
            continue;
        }
        bool dup = false;
        for (size_t j = 0; j < pass_count; ++j) {
            if (same_spot(passed[j].x, passed[j].y, raw[i].x, raw[i].y)) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        st = rot_page_read_ref(page, page->held_canvas, raw[i].x, raw[i].y);
        if (st != ROT_OK) {
            return st;
        }
        const uint8_t *ref_mask = get_ref_mask(page);
        rot_agreement agr = rot_plane_compare(&page->ref_plane, ref_mask, &page->curr_plane, curr_mask, 0, 0);
        if (exact_passes_strict(page, &agr, false) || exact_passes_partial(page, &agr)) {
            double eq = (double)agr.equal / (double)agr.textured;
            if (eq > best_eq) {
                best_eq = eq;
            }
            passed[pass_count++] =
                (exact_eval){.valid = true, .x = raw[i].x, .y = raw[i].y, .eq_ratio = eq, .agr = agr};
        }
    }
    if (pass_count > 0U) {
        double band = best_eq >= 0.92 ? 0.02 : 0.06;
        size_t top_idx = 0U;
        size_t top_count = 0U;
        for (size_t i = 0; i < pass_count; ++i) {
            if (passed[i].eq_ratio >= best_eq - band) {
                top_idx = i;
                top_count++;
            }
        }
        if (top_count == 1U) {
            for (size_t i = 0U; i < pass_count; ++i) {
                if (i != top_idx && page->held_has_vel && passed[i].eq_ratio >= 0.88 &&
                    hypot((double)passed[i].x - (page->held_fx + page->held_vx),
                          (double)passed[i].y - (page->held_fy + page->held_vy)) <= 4.0) {
                    return ROT_OK;
                }
            }
            return verify_held_exact(page, curr_mask, passed[top_idx].x, passed[top_idx].y, passed[top_idx].eq_ratio,
                                     out_hit, out_found, out_periodic);
        }
        return ROT_OK;
    }

    if (page->held_has_vel) {
        st = try_held_predicted(page, curr_mask, out_hit, out_found, out_periodic);
        if (st != ROT_OK || *out_found) {
            return st;
        }
    }
    return estimate_against_canvas(page, page->held_canvas, 0U, page->held_x, page->held_y, NULL, curr_mask, true, true,
                                   out_hit, out_found, out_periodic);
}

rot_status rot_page_match_held(rot_page *page, const uint8_t *curr_mask, rot_match_hit *out_hit, bool *out_found,
                               bool *out_periodic) {
    rot_status st = match_held(page, curr_mask, out_hit, out_found, out_periodic);
    if (st != ROT_OK || !*out_found) {
        return st;
    }
    /* On a grid only a step much shorter than its period tells the nearest cell from the next. */
    rot_grid grid = {0};
    st = find_view_grid(page, curr_mask, &grid);
    double reach = 0.35 * (double)(grid.x < grid.y ? grid.x : grid.y);
    if (st != ROT_OK || grid.x == 0U || hypot(out_hit->fx - page->held_fx, out_hit->fy - page->held_fy) <= reach) {
        return st;
    }
    st = rot_page_read_ref(page, page->held_canvas, out_hit->x, out_hit->y);
    const uint8_t *foot_mask = NULL;
    if (st == ROT_OK) {
        st = mask_footprint(page, get_ref_mask(page), curr_mask, &foot_mask);
    }
    *out_found = st == ROT_OK && footprint_is_distinct(page, foot_mask, grid);
    return st;
}

rot_status rot_page_verify_join_overlap(rot_page *page, rot_part_rec *keep, rot_part_rec *drop, int32_t dx, int32_t dy,
                                        bool *out_ok) {
    *out_ok = true;
    rot_box kb = {0};
    rot_box db = {0};
    if (!rot_canvas_bounds(keep->canvas, &kb) || !rot_canvas_bounds(drop->canvas, &db)) {
        return ROT_OK;
    }
    int64_t ox0 = (int64_t)kb.x0 > (int64_t)db.x0 + dx ? (int64_t)kb.x0 : (int64_t)db.x0 + dx;
    int64_t oy0 = (int64_t)kb.y0 > (int64_t)db.y0 + dy ? (int64_t)kb.y0 : (int64_t)db.y0 + dy;
    int64_t ox1 = (int64_t)kb.x1 < (int64_t)db.x1 + dx ? (int64_t)kb.x1 : (int64_t)db.x1 + dx;
    int64_t oy1 = (int64_t)kb.y1 < (int64_t)db.y1 + dy ? (int64_t)kb.y1 : (int64_t)db.y1 + dy;
    if (ox0 >= ox1 || oy0 >= oy1) {
        return ROT_OK;
    }

    int32_t sw = (int32_t)(ox1 - ox0 < page->width ? ox1 - ox0 : page->width);
    int32_t sh = (int32_t)(oy1 - oy0 < page->height ? oy1 - oy0 : page->height);
    if ((uint64_t)sw * (uint64_t)sh < min_overlap_pixels(page->width, page->height, 16U)) {
        return ROT_OK;
    }

    /* Verify up to three slices across the overlap box (start, centre, end) so partial false overlaps fail. */
    int64_t ow = ox1 - ox0;
    int64_t oh = oy1 - oy0;
    rot_plane tmp = {0};
    rot_status st = rot_plane_alloc((uint32_t)sw, (uint32_t)sh, &tmp);
    if (st != ROT_OK) {
        return st;
    }
    uint8_t *tmp_mask = malloc((size_t)sw * (size_t)sh);
    if (tmp_mask == NULL) {
        rot_plane_free(&tmp);
        return ROT_ERR_NO_MEMORY;
    }

    rot_page_invalidate_ref_cache(page);
    int32_t sxs[3] = {(int32_t)ox0, (int32_t)(ox0 + (ow - sw) / 2), (int32_t)(ox1 - sw)};
    int32_t sys[3] = {(int32_t)oy0, (int32_t)(oy0 + (oh - sh) / 2), (int32_t)(oy1 - sh)};
    bool lossless = !keep->averaged && !drop->averaged;
    size_t slice_px = (size_t)sw * (size_t)sh;
    for (int s = 0; s < 3 && *out_ok; ++s) {
        if (s > 0 && sxs[s] == sxs[s - 1] && sys[s] == sys[s - 1]) {
            continue;
        }
        rot_box kbox = {sxs[s], sys[s], sxs[s] + sw, sys[s] + sh};
        rot_box dbox = {sxs[s] - dx, sys[s] - dy, sxs[s] - dx + sw, sys[s] - dy + sh};
        st = rot_canvas_read_luma(keep->canvas, kbox, page->ref_plane.luma, page->ref_qual, (size_t)sw);
        if (st == ROT_OK) {
            st = rot_canvas_read_luma(drop->canvas, dbox, tmp.luma, tmp_mask, (size_t)sw);
        }
        if (st != ROT_OK) {
            break;
        }
        bool k_any = qual_to_mask(page->ref_qual, page->ref_mask, slice_px);
        bool d_any = qual_to_mask_inplace(tmp_mask, slice_px);
        rot_plane kview = {.width = (uint32_t)sw, .height = (uint32_t)sh, .luma = page->ref_plane.luma};
        rot_agreement agr =
            rot_plane_compare(&kview, k_any ? page->ref_mask : NULL, &tmp, d_any ? tmp_mask : NULL, 0, 0);
        if (agr.textured >= 8U) {
            double al = (double)agr.alike / (double)agr.textured;
            double eq = (double)agr.equal / (double)agr.textured;
            if (al < 0.85 || (lossless && eq < 0.70)) {
                *out_ok = false;
            }
        }
    }

    free(tmp_mask);
    rot_plane_free(&tmp);
    return st;
}
