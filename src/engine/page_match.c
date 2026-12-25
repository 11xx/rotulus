#include "engine/page_internal.h"

#include <math.h>
#include <stdlib.h>

enum {
    ROT_EXACT_CAND_MAX = 24,
    ROT_VERIFY_LIMIT = 8,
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

static uint32_t count_interior_textured(const rot_plane *plane, const uint8_t *mask) {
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
                }
            }
        }
    }
    return textured;
}

bool rot_page_plane_is_blank(const rot_plane *plane, const uint8_t *mask) {
    rot_agreement self = rot_plane_compare(plane, mask, plane, mask, 0, 0);
    uint32_t min_tex = min_textured_blocks(plane->width, plane->height, 4U);
    if (self.textured < min_tex) {
        return true;
    }
    /* Ignore a 16-pixel perimeter strip so a scrollbar on an otherwise blank page proves nothing. */
    if (plane->width >= 80U && plane->height >= 80U && count_interior_textured(plane, mask) < min_tex) {
        return true;
    }
    return false;
}

rot_status rot_page_read_ref(rot_page *page, rot_canvas *canvas, int32_t x, int32_t y) {
    rot_box box = {
        .x0 = x,
        .y0 = y,
        .x1 = x + (int32_t)page->width,
        .y1 = y + (int32_t)page->height,
    };
    return rot_canvas_read_luma(canvas, box, page->ref_plane.luma, page->ref_mask, page->width);
}

ROT_PAGE_AVX2
void rot_page_qual_to_mask(uint8_t *buf, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        buf[i] = buf[i] <= 1U ? 1U : 0U;
    }
}

static bool coords_in_bounds(int64_t x, int64_t y) {
    return x >= -ROT_COORD_LIMIT && x <= ROT_COORD_LIMIT && y >= -ROT_COORD_LIMIT && y <= ROT_COORD_LIMIT;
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
    rot_page_qual_to_mask(page->ref_mask, (size_t)page->width * (size_t)page->height);
    rot_agreement agr = rot_plane_compare(&page->ref_plane, page->ref_mask, &page->curr_plane, curr_mask, 0, 0);

    /* Ignore not-yet-detected fixed chrome when verifying a moved frame against the active part. */
    if (!exact_passes_strict(page, &agr, false) && agr.equal >= 6U && page->state == ROT_STATE_TRACKING &&
        page->prev_same_part && part_id == page->active_part) {
        int64_t dx64 = (int64_t)x - (int64_t)part->last_x;
        int64_t dy64 = (int64_t)y - (int64_t)part->last_y;
        int64_t adx = dx64 < 0 ? -dx64 : dx64;
        int64_t ady = dy64 < 0 ? -dy64 : dy64;
        if ((adx >= 4 || ady >= 4) && adx < (int64_t)page->width && ady < (int64_t)page->height) {
            mask_stationary_contradictions(page, (int32_t)dx64, (int32_t)dy64);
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

static void find_1d_min_lags(const uint32_t *s1, const uint32_t *s2, uint32_t len, uint32_t out_lags[4],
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

    uint32_t step = len > 512U ? 2U : 1U;
    for (uint32_t lag = 4U; lag <= max_lag; ++lag) {
        uint32_t n = len - lag;
        uint64_t err = 0U;
        uint32_t cnt = 0U;
        for (uint32_t i = 0U; i < n; i += step) {
            uint32_t a1 = s1[i];
            uint32_t b1 = s1[i + lag];
            uint32_t a2 = s2[i];
            uint32_t b2 = s2[i + lag];
            err += (a1 > b1 ? a1 - b1 : b1 - a1) + (a2 > b2 ? a2 - b2 : b2 - a2);
            cnt++;
        }
        double score = cnt > 0U ? (double)err / (double)cnt : 1e30;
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

static rot_status discover_self_periods(const rot_plane *plane, const uint8_t *mask, uint32_t xlags[4], size_t *xn,
                                        uint32_t ylags[4], size_t *yn) {
    *xn = 0U;
    *yn = 0U;
    uint32_t w = plane->width;
    uint32_t h = plane->height;
    uint32_t *buf = calloc((size_t)(w + h) * 2U, sizeof *buf);
    if (buf == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    uint32_t *rs1 = buf;
    uint32_t *rs2 = rs1 + h;
    uint32_t *cs1 = rs2 + h;
    uint32_t *cs2 = cs1 + w;

    for (uint32_t y = 0U; y < h; ++y) {
        const uint8_t *row = plane->luma + (size_t)y * w;
        const uint8_t *mrow = mask != NULL ? mask + (size_t)y * w : NULL;
        uint32_t s1 = 0U;
        uint32_t s2 = 0U;
        uint32_t prev = row[0];
        for (uint32_t x = 0U; x < w; ++x) {
            if (mrow != NULL && mrow[x] != 0U) {
                continue;
            }
            uint32_t v = row[x];
            s1 += v;
            s2 += v > prev ? v - prev : prev - v;
            cs1[x] += v;
            if (y > 0U) {
                uint32_t up = plane->luma[(size_t)(y - 1U) * w + x];
                cs2[x] += v > up ? v - up : up - v;
            }
            prev = v;
        }
        rs1[y] = s1;
        rs2[y] = s2;
    }
    find_1d_min_lags(rs1, rs2, h, ylags, yn);
    find_1d_min_lags(cs1, cs2, w, xlags, xn);
    free(buf);
    return ROT_OK;
}

static void probe_rival_shift(const rot_page *page, const uint8_t *curr_mask, double base_eq, double band, int32_t dx,
                              int32_t dy, periodic_lag_set *out, double *io_best_rival_eq) {
    if (out->count >= sizeof out->dx / sizeof *out->dx) {
        return;
    }
    for (size_t i = 0U; i < out->count; ++i) {
        if (same_spot(out->dx[i], out->dy[i], dx, dy)) {
            return;
        }
    }
    uint32_t min_tex = min_textured_blocks(page->width, page->height, 4U);
    uint64_t min_ov = min_overlap_pixels(page->width, page->height, 16U);
    double eq = 0.0;
    rot_agreement agr = rot_plane_compare(&page->ref_plane, page->ref_mask, &page->curr_plane, curr_mask, dx, dy);
    if (agr.overlap >= min_ov && agr.textured >= min_tex) {
        eq = (double)agr.equal / (double)agr.textured;
    }
    /* Strong self-periodicity (>= 0.90) of curr_plane exposes periodic aliases even at canvas edges. */
    rot_agreement sagr = rot_plane_compare(&page->curr_plane, curr_mask, &page->curr_plane, curr_mask, dx, dy);
    if (sagr.overlap >= min_ov && sagr.textured >= min_tex) {
        double seq = (double)sagr.equal / (double)sagr.textured;
        if (seq >= 0.90 && seq > eq) {
            eq = seq;
        }
    }
    if (io_best_rival_eq != NULL && eq > *io_best_rival_eq) {
        *io_best_rival_eq = eq;
    }
    if (eq > 0.0 && eq >= base_eq - band) {
        out->dx[out->count] = dx;
        out->dy[out->count] = dy;
        out->count++;
    }
}

/* Finds periodic shifts (dx, dy) in the current ref_plane where exact pixel agreement ties base_eq. */
static rot_status find_exact_rivals(const rot_page *page, const uint8_t *curr_mask, double base_eq,
                                    periodic_lag_set *out, double *out_best_rival_eq) {
    *out = (periodic_lag_set){0};
    double best_riv = 0.0;
    uint32_t xlags[4] = {0};
    uint32_t ylags[4] = {0};
    size_t xn = 0U;
    size_t yn = 0U;
    rot_status st = discover_self_periods(&page->curr_plane, curr_mask, xlags, &xn, ylags, &yn);
    if (st != ROT_OK) {
        return st;
    }
    double band = 0.015;
    for (size_t i = 0U; i < yn; ++i) {
        int32_t d = (int32_t)ylags[i];
        probe_rival_shift(page, curr_mask, base_eq, band, 0, d, out, &best_riv);
        probe_rival_shift(page, curr_mask, base_eq, band, 0, -d, out, &best_riv);
    }
    for (size_t i = 0U; i < xn; ++i) {
        int32_t d = (int32_t)xlags[i];
        probe_rival_shift(page, curr_mask, base_eq, band, d, 0, out, &best_riv);
        probe_rival_shift(page, curr_mask, base_eq, band, -d, 0, out, &best_riv);
    }
    for (size_t ix = 0U; ix < xn && ix < 2U; ++ix) {
        for (size_t iy = 0U; iy < yn && iy < 2U; ++iy) {
            int32_t dx = (int32_t)xlags[ix];
            int32_t dy = (int32_t)ylags[iy];
            probe_rival_shift(page, curr_mask, base_eq, band, dx, dy, out, &best_riv);
            probe_rival_shift(page, curr_mask, base_eq, band, dx, -dy, out, &best_riv);
            probe_rival_shift(page, curr_mask, base_eq, band, -dx, dy, out, &best_riv);
            probe_rival_shift(page, curr_mask, base_eq, band, -dx, -dy, out, &best_riv);
        }
    }
    if (out_best_rival_eq != NULL) {
        *out_best_rival_eq = best_riv;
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
                                               double eq_ratio, const uint8_t *curr_mask, bool *out_found) {
    *out_found = false;
    uint32_t xlags[4] = {0};
    uint32_t ylags[4] = {0};
    size_t xn = 0U;
    size_t yn = 0U;
    rot_status st = discover_self_periods(&page->curr_plane, curr_mask, xlags, &xn, ylags, &yn);
    if (st != ROT_OK) {
        return st;
    }
    uint32_t min_tex = min_textured_blocks(page->width, page->height, 4U);
    uint64_t min_ov = min_overlap_pixels(page->width, page->height, 16U);
    int32_t sdx[20];
    int32_t sdy[20];
    size_t sc = 0U;
    for (size_t i = 0U; i < yn && i < 4U; ++i) {
        sdx[sc] = 0;
        sdy[sc++] = (int32_t)ylags[i];
        sdx[sc] = 0;
        sdy[sc++] = -(int32_t)ylags[i];
    }
    for (size_t i = 0U; i < xn && i < 4U; ++i) {
        sdx[sc] = (int32_t)xlags[i];
        sdy[sc++] = 0;
        sdx[sc] = -(int32_t)xlags[i];
        sdy[sc++] = 0;
    }
    if (xn > 0U && yn > 0U) {
        int32_t dx = (int32_t)xlags[0];
        int32_t dy = (int32_t)ylags[0];
        sdx[sc] = dx;
        sdy[sc++] = dy;
        sdx[sc] = dx;
        sdy[sc++] = -dy;
        sdx[sc] = -dx;
        sdy[sc++] = dy;
        sdx[sc] = -dx;
        sdy[sc++] = -dy;
    }
    size_t pixels = (size_t)page->width * (size_t)page->height;
    uint8_t *foot_mask = malloc(pixels);
    if (foot_mask == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    for (size_t i = 0U; i < pixels; ++i) {
        foot_mask[i] = (page->ref_mask[i] != 0U || (curr_mask != NULL && curr_mask[i] != 0U)) ? 1U : 0U;
    }
    for (size_t i = 0U; i < sc; ++i) {
        /* If the matched overlap strip itself repeats verbatim elsewhere in curr, edge alignment is ambiguous. */
        rot_agreement fself =
            rot_plane_compare(&page->curr_plane, curr_mask, &page->curr_plane, foot_mask, sdx[i], sdy[i]);
        if (fself.overlap >= min_ov && fself.textured >= min_tex &&
            (double)fself.equal / (double)fself.textured >= eq_ratio - 0.015) {
            *out_found = true;
            free(foot_mask);
            return ROT_OK;
        }
        int64_t rx = (int64_t)x + (int64_t)sdx[i];
        int64_t ry = (int64_t)y + (int64_t)sdy[i];
        if (!coords_in_bounds(rx, ry)) {
            continue;
        }
        st = rot_page_read_ref(page, canvas, (int32_t)rx, (int32_t)ry);
        if (st != ROT_OK) {
            free(foot_mask);
            return st;
        }
        rot_page_qual_to_mask(page->ref_mask, pixels);
        rot_agreement agr = rot_plane_compare(&page->ref_plane, page->ref_mask, &page->curr_plane, foot_mask, 0, 0);
        if (agr.overlap >= min_ov && agr.textured >= min_tex) {
            double req = (double)agr.equal / (double)agr.textured;
            if (req >= eq_ratio - 0.015 || (eq_ratio < 0.9999 && req >= 0.65)) {
                *out_found = true;
                free(foot_mask);
                return ROT_OK;
            }
        }
    }
    free(foot_mask);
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

static rot_status verify_exact_unique(rot_page *page, uint32_t part_id, int32_t x, int32_t y, double eq_ratio,
                                      const uint8_t *curr_mask, bool *out_unique, bool *out_ambiguous) {
    *out_unique = true;
    *out_ambiguous = false;
    rot_status st = rot_page_read_ref(page, page->parts[part_id].canvas, x, y);
    if (st != ROT_OK) {
        return st;
    }
    rot_page_qual_to_mask(page->ref_mask, (size_t)page->width * (size_t)page->height);

    bool near_active = is_near_active(page, part_id, x, y);
    if (!near_active) {
        rot_agreement base = rot_plane_compare(&page->ref_plane, page->ref_mask, &page->curr_plane, curr_mask, 0, 0);
        if (base.overlap < min_overlap_pixels(page->width, page->height, 8U)) {
            *out_unique = false;
            return ROT_OK;
        }
    }

    periodic_lag_set rivals = {0};
    double best_rival_eq = 0.0;
    st = find_exact_rivals(page, curr_mask, eq_ratio, &rivals, &best_rival_eq);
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
    if (!near_active && best_rival_eq >= 0.45 && eq_ratio < 0.9999) {
        *out_unique = false;
        *out_ambiguous = true;
        return ROT_OK;
    }
    /* On a jump or lost recovery, also probe shifted canvas positions that fell outside the cropped ref box. */
    if (!near_active) {
        bool canvas_rival = false;
        st = check_canvas_periodic_rivals(page, page->parts[part_id].canvas, x, y, eq_ratio, curr_mask, &canvas_rival);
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

static bool select_part_winner(const rot_page *page, uint32_t part_id, const exact_eval *evals, size_t eval_count,
                               rot_match_hit *out_hit, bool *out_ambiguous, bool *out_needs_rival_check) {
    *out_needs_rival_check = false;
    exact_eval passed[ROT_VERIFY_LIMIT + 3];
    size_t pass_count = 0;
    double best_eq = 0.0;
    double second_eq = 0.0;

    for (size_t i = 0; i < eval_count; ++i) {
        if (!evals[i].valid || evals[i].part != part_id) {
            continue;
        }
        if (evals[i].eq_ratio > best_eq) {
            second_eq = best_eq;
            best_eq = evals[i].eq_ratio;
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
    exact_eval near_ratio[ROT_VERIFY_LIMIT + 3];
    size_t near_count = 0;
    uint32_t best_blocks = 0U;
    double band = best_eq >= 0.92 ? 0.02 : 0.06;
    for (size_t i = 0; i < pass_count; ++i) {
        bool stationary = is_stationary_active(page, part_id, passed[i].x, passed[i].y);
        bool strict = exact_passes_strict(page, &passed[i].agr, stationary);
        if (!strict && best_eq - second_eq < 0.15 && pass_count > 1U) {
            continue;
        }
        if (passed[i].eq_ratio >= best_eq - band) {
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
    if (winner == NULL) {
        *out_ambiguous = true;
        return false;
    }

    /* Verify exact non-periodicity on jumps, cross-part joins, sparse votes, or imperfect matches. */
    bool trusted_cont = false;
    if (page->state == ROT_STATE_TRACKING && part_id == page->active_part) {
        const rot_part_rec *ap = &page->parts[part_id];
        bool on_vel = ap->has_vel && hypot((double)winner->x - (ap->last_fx + ap->vel_x),
                                           (double)winner->y - (ap->last_fy + ap->vel_y)) <= 12.0;
        trusted_cont = (is_near_active(page, part_id, winner->x, winner->y) || on_vel) && winner->eq_ratio >= 0.995 &&
                       winner->votes >= 20U;
    }
    if (!trusted_cont) {
        *out_needs_rival_check = true;
    }
    *out_hit = (rot_match_hit){
        .part = part_id,
        .x = winner->x,
        .y = winner->y,
        .fx = (double)winner->x,
        .fy = (double)winner->y,
        .exact = true,
        .score = winner->eq_ratio,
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
        uint32_t part_top_votes = 0U;
        for (size_t j = 0; j < eval_count; ++j) {
            if (evals[j].part == raw[i].part) {
                if (evals[j].votes > part_top_votes) {
                    part_top_votes = evals[j].votes;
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
        uint32_t part_floor = part_top_votes / 8U;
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

static rot_status try_exact_match(rot_page *page, const uint8_t *curr_mask, rot_match_result *out) {
    *out = (rot_match_result){.kind = ROT_MATCH_NONE};
    rot_status st = rot_anchors_find(&page->curr_plane, curr_mask, &page->curr_anchors);
    if (st != ROT_OK) {
        return st;
    }

    rot_offset raw[ROT_EXACT_CAND_MAX];
    size_t raw_count = rot_anchor_index_locate(page->index, &page->curr_anchors, raw, ROT_EXACT_CAND_MAX);
    exact_eval evals[ROT_VERIFY_LIMIT + 3];
    size_t eval_count = 0U;
    st = evaluate_raw_offsets(page, curr_mask, raw, raw_count, evals, &eval_count);
    if (st != ROT_OK) {
        return st;
    }

    /* Probe stationary and predicted positions on the active part for in-place changes and saturated grids. */
    if (page->state == ROT_STATE_TRACKING && page->active_part < page->part_count &&
        page->parts[page->active_part].alive) {
        const rot_part_rec *ap = &page->parts[page->active_part];
        st = maybe_append_active_probe(page, curr_mask, ap->last_x, ap->last_y, evals, &eval_count,
                                       ROT_VERIFY_LIMIT + 3U);
        if (st != ROT_OK) {
            return st;
        }
        if (ap->has_vel) {
            int32_t pred_x = (int32_t)llround(ap->last_fx + ap->vel_x);
            int32_t pred_y = (int32_t)llround(ap->last_fy + ap->vel_y);
            st = maybe_append_active_probe(page, curr_mask, pred_x, pred_y, evals, &eval_count, ROT_VERIFY_LIMIT + 3U);
            if (st != ROT_OK) {
                return st;
            }
        }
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
            if (need_rival) {
                bool unique = true;
                bool p_amb = false;
                st = verify_exact_unique(page, (uint32_t)p, hit.x, hit.y, hit.score, curr_mask, &unique, &p_amb);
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
            if (out->hit_count < sizeof out->hits / sizeof *out->hits) {
                out->hits[out->hit_count++] = hit;
            }
        } else if (amb) {
            any_ambiguous = true;
        }
    }

    if (any_ambiguous && out->hit_count == 0U) {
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

static bool near_identical_planes(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b, const uint8_t *b_mask,
                                  uint32_t tol) {
    uint32_t w = a->width;
    uint32_t h = a->height;
    uint64_t usable = 0U;
    uint64_t close = 0U;
    uint64_t edge_usable = 0U;
    uint64_t edge_close = 0U;
    for (uint32_t y = 0U; y < h; ++y) {
        size_t off = (size_t)y * w;
        const uint8_t *ra = a->luma + off;
        const uint8_t *rb = b->luma + off;
        const uint8_t *ma = a_mask != NULL ? a_mask + off : NULL;
        const uint8_t *mb = b_mask != NULL ? b_mask + off : NULL;
        for (uint32_t x = 0U; x < w; ++x) {
            if ((ma != NULL && ma[x] != 0U) || (mb != NULL && mb[x] != 0U)) {
                continue;
            }
            usable++;
            uint32_t va = ra[x];
            uint32_t vb = rb[x];
            uint32_t d = va > vb ? va - vb : vb - va;
            if (d <= tol) {
                close++;
            }
            if (x > 0U && y > 0U) {
                uint32_t gx = va > ra[x - 1U] ? va - ra[x - 1U] : ra[x - 1U] - va;
                uint32_t gy = va > a->luma[off - w + x] ? va - a->luma[off - w + x] : a->luma[off - w + x] - va;
                if (gx >= 16U || gy >= 16U) {
                    edge_usable++;
                    if (d <= tol) {
                        edge_close++;
                    }
                }
            }
        }
    }
    if (usable < min_overlap_pixels(w, h, 16U) || close * 100U < usable * 95U) {
        return false;
    }
    /* High-gradient edges must also agree within tol so sub-pixel shifts never snap to integer. */
    return edge_usable < 32U || edge_close * 100U >= edge_usable * 95U;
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
        if (best_d < 4.0 || best_d > 48.0 || sec_d < 80.0 || sec_d < 2.5 * best_d) {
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
        rot_page_qual_to_mask(page->ref_mask, (size_t)page->width * (size_t)page->height);
        rot_agreement vagr = rot_plane_compare(&page->ref_plane, page->ref_mask, &page->curr_plane, curr_mask, 0, 0);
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
    if (est->agreement < 0.90 || est->blocks < min_textured_blocks(page->width, page->height, 8U)) {
        return ROT_OK;
    }
    double fx = (double)ax + est->x;
    double fy = (double)ay + est->y;
    int64_t ix = (int64_t)llround(fx);
    int64_t iy = (int64_t)llround(fy);
    if (!coords_in_bounds(ix, iy) || fabs(fx - (double)ix) > 0.15 || fabs(fy - (double)iy) > 0.15) {
        return ROT_OK;
    }

    rot_status st = rot_page_read_ref(page, canvas, (int32_t)ix, (int32_t)iy);
    if (st != ROT_OK) {
        return st;
    }
    rot_page_qual_to_mask(page->ref_mask, (size_t)page->width * (size_t)page->height);
    rot_agreement agr = rot_plane_compare(&page->ref_plane, page->ref_mask, &page->curr_plane, curr_mask, 0, 0);
    if (!is_held && page->state == ROT_STATE_TRACKING && page->prev_same_part && part_id == page->active_part &&
        (agr.textured == 0U || (double)agr.equal / (double)agr.textured < 0.995)) {
        const rot_part_rec *ap = &page->parts[part_id];
        int64_t dx64 = ix - (int64_t)ap->last_x;
        int64_t dy64 = iy - (int64_t)ap->last_y;
        int64_t adx = dx64 < 0 ? -dx64 : dx64;
        int64_t ady = dy64 < 0 ? -dy64 : dy64;
        if ((adx >= 4 || ady >= 4) && adx < (int64_t)page->width && ady < (int64_t)page->height) {
            mask_stationary_contradictions(page, (int32_t)dx64, (int32_t)dy64);
            rot_agreement masked =
                rot_plane_compare(&page->ref_plane, page->ref_mask, &page->curr_plane, curr_mask, 0, 0);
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
    st = find_exact_rivals(page, curr_mask, eq, &rivals, NULL);
    if (st != ROT_OK) {
        return st;
    }
    int32_t chosen_x = (int32_t)ix;
    int32_t chosen_y = (int32_t)iy;
    if (rivals.count > 0U) {
        bool settled = false;
        st = settle_recovered_periodic(page, canvas, part_id, is_held, (int32_t)ix, (int32_t)iy, &rivals, curr_mask,
                                       &chosen_x, &chosen_y, &settled, out_periodic);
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
    rot_status st = ensure_motion_work(page);
    if (st != ROT_OK) {
        return st;
    }
    st = rot_page_read_ref(page, canvas, ax, ay);
    if (st != ROT_OK) {
        return st;
    }
    rot_page_qual_to_mask(page->ref_mask, (size_t)page->width * (size_t)page->height);

    rot_motion est = {0};
    st = rot_motion_estimate(page->motion, &page->ref_plane, page->ref_mask, &page->curr_plane, curr_mask, hint, &est);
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
    int64_t ix = (int64_t)llround(fx);
    int64_t iy = (int64_t)llround(fy);
    if (!coords_in_bounds(ix, iy)) {
        return ROT_OK;
    }

    bool upgraded_exact = false;
    bool near_int = fabs(fx - (double)ix) <= 0.15 && fabs(fy - (double)iy) <= 0.15;
    if (fabs(fx - (double)ix) <= 0.65 && fabs(fy - (double)iy) <= 0.65) {
        static const int32_t OFF_X[5] = {0, 1, -1, 0, 0};
        static const int32_t OFF_Y[5] = {0, 0, 0, 1, -1};
        size_t tries = est.agreement >= 0.68 ? 5U : (near_int ? 1U : 0U);
        for (size_t t = 0U; t < tries; ++t) {
            int64_t nx = ix + OFF_X[t];
            int64_t ny = iy + OFF_Y[t];
            if (!coords_in_bounds(nx, ny)) {
                continue;
            }
            st = rot_page_read_ref(page, canvas, (int32_t)nx, (int32_t)ny);
            if (st != ROT_OK) {
                return st;
            }
            rot_page_qual_to_mask(page->ref_mask, (size_t)page->width * (size_t)page->height);
            rot_agreement agr = rot_plane_compare(&page->ref_plane, page->ref_mask, &page->curr_plane, curr_mask, 0, 0);
            double al = agr.textured > 0U ? (double)agr.alike / (double)agr.textured : 0.0;
            bool exact_at_center = (t == 0U && near_int && exact_passes_strict(page, &agr, false));
            /* Integer-aligned flicker (+-2 luma) is lossless per pixel and should paint rather than blur. */
            bool flicker_match =
                agr.textured >= min_textured_blocks(page->width, page->height, 4U) && al >= 0.96 &&
                near_identical_planes(&page->ref_plane, page->ref_mask, &page->curr_plane, curr_mask, 2U);
            if (exact_at_center || flicker_match) {
                upgraded_exact = true;
                ix = nx;
                iy = ny;
                fx = (double)nx;
                fy = (double)ny;
                break;
            }
        }
    }

    *out = (rot_match_hit){
        .part = part_id,
        .x = (int32_t)ix,
        .y = (int32_t)iy,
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
        ax = (int32_t)llround(pred_x);
        ay = (int32_t)llround(pred_y);
        clamp_anchor_to_bounds(&bounds, page->width, page->height, &ax, &ay);
        /* Keep a tight full-resolution hint radius when velocity is steady to avoid coarse-pyramid bias. */
        if (part->steady_moves >= 2U && part->jitter <= 3.5) {
            double tight_r = 4.0 + 1.5 * part->jitter;
            if (tight_r > 6.0) {
                tight_r = 6.0;
            }
            rot_motion_hint tight = {.x = pred_x - (double)ax, .y = pred_y - (double)ay, .radius = tight_r};
            rot_status st = estimate_against_canvas(page, part->canvas, part_id, ax, ay, &tight, curr_mask, allow_rec,
                                                    false, out_hit, out_found, NULL);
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

static rot_status try_approx_match(rot_page *page, const uint8_t *curr_mask, rot_match_result *out) {
    *out = (rot_match_result){.kind = ROT_MATCH_NONE};

    /* Try active part first, then check other parts when lost or when extending the active part's edge. */
    bool check_others = (page->state == ROT_STATE_LOST);
    if (page->active_part < page->part_count && page->parts[page->active_part].alive) {
        rot_match_hit hit = {0};
        bool found = false;
        rot_status st =
            try_approx_part(page, page->active_part, curr_mask, page->state == ROT_STATE_TRACKING, &hit, &found);
        if (st != ROT_OK) {
            return st;
        }
        if (found) {
            out->hits[out->hit_count++] = hit;
            const rot_part_rec *ap = &page->parts[page->active_part];
            if (hit.x < ap->min_x || hit.x > ap->max_x || hit.y < ap->min_y || hit.y > ap->max_y) {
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
            if (found && out->hit_count < sizeof out->hits / sizeof *out->hits) {
                out->hits[out->hit_count++] = hit;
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
    rot_status st = try_exact_match(page, curr_mask, out);
    if (st != ROT_OK) {
        return st;
    }
    if (out->kind != ROT_MATCH_NONE) {
        return ROT_OK;
    }
    if (rot_page_plane_is_blank(&page->curr_plane, curr_mask)) {
        return ROT_OK;
    }
    return try_approx_match(page, curr_mask, out);
}

static rot_status verify_held_exact(rot_page *page, const uint8_t *curr_mask, int32_t hx, int32_t hy, double heq,
                                    rot_match_hit *out_hit, bool *out_found, bool *out_periodic) {
    rot_status st = rot_page_read_ref(page, page->held_canvas, hx, hy);
    if (st != ROT_OK) {
        return st;
    }
    rot_page_qual_to_mask(page->ref_mask, (size_t)page->width * (size_t)page->height);
    periodic_lag_set rivals = {0};
    double best_riv = 0.0;
    st = find_exact_rivals(page, curr_mask, heq, &rivals, &best_riv);
    if (st != ROT_OK) {
        return st;
    }
    if (best_riv >= 0.35 && heq < 0.88) {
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
        if (best_d < 4.0 || best_d > 48.0 || sec_d < 80.0 || sec_d < 2.5 * best_d) {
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
    int32_t px = (int32_t)llround(page->held_fx + page->held_vx);
    int32_t py = (int32_t)llround(page->held_fy + page->held_vy);
    if (!coords_in_bounds(px, py)) {
        return ROT_OK;
    }
    rot_status st = rot_page_read_ref(page, page->held_canvas, px, py);
    if (st != ROT_OK) {
        return st;
    }
    rot_page_qual_to_mask(page->ref_mask, (size_t)page->width * (size_t)page->height);
    rot_agreement agr = rot_plane_compare(&page->ref_plane, page->ref_mask, &page->curr_plane, curr_mask, 0, 0);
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

rot_status rot_page_match_held(rot_page *page, const uint8_t *curr_mask, rot_match_hit *out_hit, bool *out_found,
                               bool *out_periodic) {
    *out_found = false;
    *out_periodic = false;
    if (!page->has_held || page->held_canvas == NULL || page->held_index == NULL) {
        return ROT_OK;
    }

    rot_offset raw[8];
    size_t raw_count = rot_anchor_index_locate(page->held_index, &page->curr_anchors, raw, 8);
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
        rot_status st = rot_page_read_ref(page, page->held_canvas, raw[i].x, raw[i].y);
        if (st != ROT_OK) {
            return st;
        }
        rot_page_qual_to_mask(page->ref_mask, (size_t)page->width * (size_t)page->height);
        rot_agreement agr = rot_plane_compare(&page->ref_plane, page->ref_mask, &page->curr_plane, curr_mask, 0, 0);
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
            return verify_held_exact(page, curr_mask, passed[top_idx].x, passed[top_idx].y, passed[top_idx].eq_ratio,
                                     out_hit, out_found, out_periodic);
        }
        return ROT_OK;
    }

    if (page->held_has_vel) {
        rot_status st = try_held_predicted(page, curr_mask, out_hit, out_found, out_periodic);
        if (st != ROT_OK || *out_found) {
            return st;
        }
    }
    return estimate_against_canvas(page, page->held_canvas, 0U, page->held_x, page->held_y, NULL, curr_mask, true, true,
                                   out_hit, out_found, out_periodic);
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

    int32_t sxs[3] = {(int32_t)ox0, (int32_t)(ox0 + (ow - sw) / 2), (int32_t)(ox1 - sw)};
    int32_t sys[3] = {(int32_t)oy0, (int32_t)(oy0 + (oh - sh) / 2), (int32_t)(oy1 - sh)};
    bool lossless = !keep->averaged && !drop->averaged;
    for (int s = 0; s < 3 && *out_ok; ++s) {
        if (s > 0 && sxs[s] == sxs[s - 1] && sys[s] == sys[s - 1]) {
            continue;
        }
        rot_box kbox = {sxs[s], sys[s], sxs[s] + sw, sys[s] + sh};
        rot_box dbox = {sxs[s] - dx, sys[s] - dy, sxs[s] - dx + sw, sys[s] - dy + sh};
        st = rot_canvas_read_luma(keep->canvas, kbox, page->ref_plane.luma, page->ref_mask, (size_t)sw);
        if (st == ROT_OK) {
            st = rot_canvas_read_luma(drop->canvas, dbox, tmp.luma, tmp_mask, (size_t)sw);
        }
        if (st != ROT_OK) {
            break;
        }
        rot_page_qual_to_mask(page->ref_mask, (size_t)sw * (size_t)sh);
        rot_page_qual_to_mask(tmp_mask, (size_t)sw * (size_t)sh);
        rot_plane kview = {.width = (uint32_t)sw, .height = (uint32_t)sh, .luma = page->ref_plane.luma};
        rot_agreement agr = rot_plane_compare(&kview, page->ref_mask, &tmp, tmp_mask, 0, 0);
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
