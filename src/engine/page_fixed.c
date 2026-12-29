#include "engine/page_internal.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static uint32_t edge_dist(uint32_t i, uint32_t len) {
    uint32_t rev = len - 1U - i;
    return i < rev ? i : rev;
}

static void fill_ramp(uint8_t *dst, uint32_t len) {
    if (len <= 2U) {
        for (uint32_t i = 0; i < len; ++i) {
            dst[i] = 255U;
        }
        return;
    }
    uint32_t half = (len - 1U) / 2U;
    /* Reserve 3..255 for real pixels so quality 2 remains free for frontier fixed refreshes. */
    if (half <= 252U) {
        for (uint32_t i = 0; i < len; ++i) {
            uint32_t d = edge_dist(i, len);
            dst[i] = (uint8_t)(3U + (d * 252U) / half);
        }
        return;
    }
    for (uint32_t i = 0; i < len; ++i) {
        uint32_t d = edge_dist(i, len);
        if (d < 128U) {
            dst[i] = (uint8_t)(3U + d);
        } else {
            uint32_t rem = half - 128U;
            dst[i] = (uint8_t)(131U + ((d - 128U) * 124U) / rem);
        }
    }
}

void rot_page_build_ramps(rot_page *page) {
    fill_ramp(page->qual_row, page->height);
    fill_ramp(page->qual_col, page->width);
    memset(page->qual_two_row, 2, page->height);
    memset(page->qual_two_col, 2, page->width);
}

rot_view_quality rot_page_view_quality(const rot_page *page) {
    return (rot_view_quality){
        .row = page->qual_row,
        .column = page->qual_col,
        .fixed = page->fixed_count > 0U ? page->fixed_cells : NULL,
    };
}

rot_status rot_page_ensure_view_mask(rot_page *page, const uint8_t **out_mask) {
    if (page->fixed_count == 0U) {
        *out_mask = NULL;
        return ROT_OK;
    }
    if (page->view_mask == NULL) {
        page->view_mask = malloc((size_t)page->width * (size_t)page->height);
        if (page->view_mask == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        page->view_mask_dirty = true;
    }
    if (page->view_mask_dirty) {
        for (uint32_t cy = 0; cy < page->cells_h; ++cy) {
            uint32_t y0 = cy * ROT_FIXED_CELL;
            uint32_t y1 = y0 + ROT_FIXED_CELL;
            if (y1 > page->height) {
                y1 = page->height;
            }
            const uint8_t *frow = page->fixed_cells + (size_t)cy * page->cells_w;
            for (uint32_t cx = 0; cx < page->cells_w; ++cx) {
                uint32_t x0 = cx * ROT_FIXED_CELL;
                uint32_t x1 = x0 + ROT_FIXED_CELL;
                if (x1 > page->width) {
                    x1 = page->width;
                }
                uint8_t v = frow[cx] != 0U ? 1U : 0U;
                for (uint32_t y = y0; y < y1; ++y) {
                    memset(page->view_mask + (size_t)y * page->width + x0, v, x1 - x0);
                }
            }
        }
        page->view_mask_dirty = false;
    }
    *out_mask = page->view_mask;
    return ROT_OK;
}

void rot_page_record_recent(rot_part_rec *part, int32_t x, int32_t y) {
    part->recent[part->recent_head] = (rot_page_pos){.x = x, .y = y};
    part->recent_head = (part->recent_head + 1U) % ROT_RECENT_POS_MAX;
    if (part->recent_count < ROT_RECENT_POS_MAX) {
        part->recent_count++;
    }
}

enum {
    CELL_PIXELS = ROT_FIXED_CELL * ROT_FIXED_CELL,
    CELL_CORE = 24, /* pixels that stood still, from which a cell counts as fixed when the match is not exact */
};

typedef struct corr_accum {
    uint32_t n;
    uint32_t sum_a;
    uint32_t sum_b;
    uint32_t sum_aa;
    uint32_t sum_bb;
    uint32_t sum_ab;
    uint8_t amin;
    uint8_t amax;
    uint8_t bmin;
    uint8_t bmax;
} corr_accum;

typedef struct cell_metrics {
    uint32_t pixels;
    uint32_t same_px;
    uint32_t glass_same_px;
    uint32_t valid_fwd;
    uint32_t fwd_contra_px;
    uint32_t static_fwd_px;
    uint32_t static_bwd_px;
    uint32_t static_strong_px;
    uint32_t sum_fwd_diff;
    uint32_t sum_bwd_diff;
    uint32_t sum_view_diff;
    corr_accum fwd;
    corr_accum bwd;
    int32_t bdx;
    int32_t bdy;
    bool use_bwd;
    uint8_t static_min;
    uint8_t static_max;
} cell_metrics;

typedef struct moved_cell_stats {
    bool has_prev;
    uint32_t valid;
    uint32_t exact_same_ref;
    uint32_t exact_same_prev;
    uint32_t diff_ref;
    uint32_t agree_prev;
    uint32_t strong_diff;
    uint32_t strong_agree_prev;
    uint32_t same_view;
    uint8_t min_diff_q;
    uint8_t min_strong_q;
    uint8_t cmin;
    uint8_t cmax;
    uint8_t rmin;
    uint8_t rmax;
    uint32_t mono_fade;
    uint32_t same_non_bg;
    uint32_t large_diff_px;
} moved_cell_stats;

static void corr_add(corr_accum *c, uint32_t a, uint32_t b) {
    c->n++;
    c->sum_a += a;
    c->sum_b += b;
    c->sum_aa += a * a;
    c->sum_bb += b * b;
    c->sum_ab += a * b;
    if (a < c->amin) {
        c->amin = (uint8_t)a;
    }
    if (a > c->amax) {
        c->amax = (uint8_t)a;
    }
    if (b < c->bmin) {
        c->bmin = (uint8_t)b;
    }
    if (b > c->bmax) {
        c->bmax = (uint8_t)b;
    }
}

static bool corr_is_fade(const corr_accum *c, bool allow_sharper) {
    if (c->n < 16U) {
        return false;
    }
    uint64_t n = c->n;
    uint64_t va = n * (uint64_t)c->sum_aa - (uint64_t)c->sum_a * (uint64_t)c->sum_a;
    uint64_t vb = n * (uint64_t)c->sum_bb - (uint64_t)c->sum_b * (uint64_t)c->sum_b;
    if (va == 0U || vb == 0U || va == vb) {
        return false;
    }
    bool a_faded = va < vb && (int)c->amin >= (int)c->bmin - 2 && (int)c->amax <= (int)c->bmax + 2;
    bool b_faded = allow_sharper && va > vb && (int)c->bmin >= (int)c->amin - 2 && (int)c->bmax <= (int)c->amax + 2;
    if (!a_faded && !b_faded) {
        return false;
    }
    int64_t cov = (int64_t)(n * (uint64_t)c->sum_ab) - (int64_t)((uint64_t)c->sum_a * (uint64_t)c->sum_b);
    if (cov <= 0) {
        return false;
    }
    double dc = (double)cov;
    /* Strong positive correlation (r^2 >= 0.65) with nested, compressed range indicates an edge fade. */
    return 20.0 * dc * dc >= 13.0 * (double)va * (double)vb;
}

static bool corr_is_blank_bg(const corr_accum *c, uint8_t page_bg) {
    if (c->n < 16U) {
        return false;
    }
    if ((uint32_t)(c->amax - c->amin) > 6U) {
        return false;
    }
    int mean_a = (int)(c->sum_a / c->n);
    int diff = mean_a - (int)page_bg;
    return diff >= -4 && diff <= 4;
}

static bool cell_is_unseen_in_ref(const rot_page *page, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    for (uint32_t y = y0; y < y1; ++y) {
        const uint8_t *pq = page->ref_qual + (size_t)y * page->width;
        for (uint32_t x = x0; x < x1; ++x) {
            if (pq[x] >= 2U) {
                return false;
            }
        }
    }
    return true;
}

static bool find_bwd_shift(const rot_page *page, const rot_part_rec *part, int32_t x, int32_t y, uint32_t x0,
                           uint32_t y0, uint32_t x1, uint32_t y1, int32_t dx, int32_t dy, int32_t *out_dx,
                           int32_t *out_dy) {
    uint32_t sx = (x0 + x1) / 2U;
    uint32_t sy = (y0 + y1) / 2U;
    uint32_t s_ex = edge_dist(sx, page->width);
    uint32_t s_ey = edge_dist(sy, page->height);
    uint32_t guard_x = page->width / 3U;
    uint32_t guard_y = page->height / 3U;

    int64_t bx0 = (int64_t)x0 - (int64_t)dx;
    int64_t by0 = (int64_t)y0 - (int64_t)dy;
    int64_t bx1 = (int64_t)x1 - (int64_t)dx;
    int64_t by1 = (int64_t)y1 - (int64_t)dy;
    if (bx0 < 0 || by0 < 0 || bx1 > (int64_t)page->width || by1 > (int64_t)page->height) {
        return false;
    }
    uint32_t bx = (uint32_t)((bx0 + bx1) / 2);
    uint32_t by = (uint32_t)((by0 + by1) / 2);
    uint32_t b_ex = edge_dist(bx, page->width);
    uint32_t b_ey = edge_dist(by, page->height);
    if ((b_ex < guard_x && b_ex < s_ex) || (b_ey < guard_y && b_ey < s_ey)) {
        return false;
    }
    uint32_t mid_cx = bx / ROT_FIXED_CELL;
    uint32_t mid_cy = by / ROT_FIXED_CELL;
    if (page->fixed_cells[(size_t)mid_cy * page->cells_w + mid_cx] == 0U) {
        *out_dx = dx;
        *out_dy = dy;
        return true;
    }

    /* Only step further back on an unseen edge-bar frontier where one step still lands inside the fixed bar. */
    uint32_t cy = y0 / ROT_FIXED_CELL;
    bool edge_band = cy < page->cells_h / 4U || cy >= page->cells_h - page->cells_h / 4U;
    if (dx != 0 || !edge_band || !cell_is_unseen_in_ref(page, x0, y0, x1, y1)) {
        return false;
    }
    uint32_t limit = part->recent_count < 8U ? part->recent_count : 8U;
    for (uint32_t k = 1U; k < limit; ++k) {
        uint32_t ridx = (part->recent_head + ROT_RECENT_POS_MAX - 1U - k) % ROT_RECENT_POS_MAX;
        rot_page_pos pos = part->recent[ridx];
        int64_t sdx = (int64_t)x - (int64_t)pos.x;
        int64_t sdy = (int64_t)y - (int64_t)pos.y;
        if (sdx != 0 || (dy > 0 && sdy <= dy) || (dy < 0 && sdy >= dy)) {
            continue;
        }
        int64_t vy0 = (int64_t)y0 - sdy;
        int64_t vy1 = (int64_t)y1 - sdy;
        if (vy0 < 0 || vy1 > (int64_t)page->height) {
            continue;
        }
        uint32_t vy = (uint32_t)((vy0 + vy1) / 2);
        uint32_t v_ey = edge_dist(vy, page->height);
        if (v_ey < guard_y && v_ey < s_ey) {
            continue;
        }
        uint32_t vcx = sx / ROT_FIXED_CELL;
        uint32_t vcy = vy / ROT_FIXED_CELL;
        if (page->fixed_cells[(size_t)vcy * page->cells_w + vcx] == 0U) {
            *out_dx = 0;
            *out_dy = (int32_t)sdy;
            return true;
        }
    }
    return false;
}

static uint32_t abs_diff_u8(uint8_t a, uint8_t b) {
    return a > b ? (uint32_t)(a - b) : (uint32_t)(b - a);
}

static inline void accum_moved_pixel(moved_cell_stats *s, uint8_t vc, uint8_t vp, uint8_t vr, uint8_t qv, uint8_t vp_sh,
                                     uint8_t page_bg) {
    s->valid++;
    if (vc < s->cmin) {
        s->cmin = vc;
    }
    if (vc > s->cmax) {
        s->cmax = vc;
    }
    if (vr < s->rmin) {
        s->rmin = vr;
    }
    if (vr > s->rmax) {
        s->rmax = vr;
    }
    if (s->has_prev && vc == vp_sh) {
        s->exact_same_prev++;
    }
    if (vc == vr) {
        s->exact_same_ref++;
        if (abs_diff_u8(vc, page_bg) >= 16U) {
            s->same_non_bg++;
        }
        return;
    }
    uint32_t dref = abs_diff_u8(vc, vr);
    s->diff_ref++;
    if (dref >= 24U) {
        s->large_diff_px++;
    }
    if (qv < s->min_diff_q) {
        s->min_diff_q = qv;
    }
    if (vc == vp) {
        s->same_view++;
    }
    if (s->has_prev) {
        if (vc == vp_sh) {
            s->agree_prev++;
        } else {
            uint32_t dc_bg = abs_diff_u8(vc, page_bg);
            uint32_t dp_bg = abs_diff_u8(vp_sh, page_bg);
            uint32_t dr_bg = abs_diff_u8(vr, page_bg);
            if (((vc < vp_sh && vp_sh < vr) || (vc > vp_sh && vp_sh > vr)) && dc_bg > dp_bg && dp_bg > dr_bg) {
                s->mono_fade++;
            }
        }
    }
    if (dref >= 8U) {
        s->strong_diff++;
        if (qv < s->min_strong_q) {
            s->min_strong_q = qv;
        }
        if (s->has_prev && abs_diff_u8(vc, vp_sh) <= 3U) {
            s->strong_agree_prev++;
        }
    }
}

/* The pixels of one cell, without the rows of the view between them. */
typedef struct cell_pixels {
    uint8_t curr[CELL_PIXELS];
    uint8_t prev[CELL_PIXELS];
    uint8_t ref[CELL_PIXELS];
    uint8_t back[CELL_PIXELS]; /* the current view where the content of this cell was one step before */
    uint8_t seen[CELL_PIXELS]; /* all ones where the page has a pixel to compare with */
    uint8_t same[CELL_PIXELS]; /* all ones where the last view looked the same */
    uint32_t count;
} cell_pixels;

typedef struct cell_tolerance {
    uint8_t same;
    uint8_t contra;
    uint8_t strong;
} cell_tolerance;

/* One picture of a cell against another. Pixels that contradict it although the view stands still are held. */
typedef struct cell_side {
    corr_accum corr;
    uint32_t sum_diff;
    uint32_t contra;
    uint32_t held;
    uint32_t held_strong;
    uint8_t held_min;
    uint8_t held_max;
} cell_side;

ROT_AVX2_CLONES
static cell_side measure_cell_side(const cell_pixels *restrict cell, const uint8_t *restrict a,
                                   const uint8_t *restrict b, const uint8_t *restrict keep, cell_tolerance tol) {
    const uint32_t n = cell->count;
    int16_t wide_a[CELL_PIXELS];
    int16_t wide_b[CELL_PIXELS];
    uint8_t kept = 0U;
    uint8_t contra = 0U;
    uint8_t held = 0U;
    uint8_t strong = 0U;
    corr_accum c = {.amin = 255U, .bmin = 255U};
    cell_side side = {.held_min = 255U};
    uint32_t sum_diff = 0U;
    for (uint32_t i = 0U; i < n; ++i) {
        uint8_t va = a[i] & keep[i];
        uint8_t vb = b[i] & keep[i];
        uint8_t diff = va > vb ? (uint8_t)(va - vb) : (uint8_t)(vb - va);
        /* Tolerances are above zero, so a pixel that is not kept contradicts nothing. */
        uint8_t is_contra = diff >= tol.contra ? UINT8_MAX : 0U;
        uint8_t is_held = is_contra & cell->same[i];
        uint8_t is_strong = diff >= tol.strong ? is_held : 0U;
        kept = (uint8_t)(kept + (keep[i] & 1U));
        contra = (uint8_t)(contra + (is_contra & 1U));
        held = (uint8_t)(held + (is_held & 1U));
        strong = (uint8_t)(strong + (is_strong & 1U));
        sum_diff += diff;
        wide_a[i] = va;
        wide_b[i] = vb;
    }
    for (uint32_t i = 0U; i < n; ++i) {
        uint8_t va = a[i] & keep[i];
        uint8_t vb = b[i] & keep[i];
        uint8_t low_a = a[i] | (uint8_t)~keep[i];
        uint8_t low_b = b[i] | (uint8_t)~keep[i];
        c.amin = low_a < c.amin ? low_a : c.amin;
        c.amax = va > c.amax ? va : c.amax;
        c.bmin = low_b < c.bmin ? low_b : c.bmin;
        c.bmax = vb > c.bmax ? vb : c.bmax;
    }
    int32_t sums[5] = {0};
    for (uint32_t i = 0U; i < n; ++i) {
        sums[0] += wide_a[i];
        sums[1] += wide_b[i];
        sums[2] += wide_a[i] * wide_a[i];
        sums[3] += wide_b[i] * wide_b[i];
        sums[4] += wide_a[i] * wide_b[i];
    }
    for (uint32_t i = 0U; held > 0U && i < n; ++i) {
        uint8_t diff = a[i] > b[i] ? (uint8_t)(a[i] - b[i]) : (uint8_t)(b[i] - a[i]);
        if ((keep[i] & cell->same[i]) != 0U && diff >= tol.contra) {
            side.held_min = cell->curr[i] < side.held_min ? cell->curr[i] : side.held_min;
            side.held_max = cell->curr[i] > side.held_max ? cell->curr[i] : side.held_max;
        }
    }
    c.n = kept;
    c.sum_a = (uint32_t)sums[0];
    c.sum_b = (uint32_t)sums[1];
    c.sum_aa = (uint32_t)sums[2];
    c.sum_bb = (uint32_t)sums[3];
    c.sum_ab = (uint32_t)sums[4];
    side.corr = c;
    side.sum_diff = sum_diff;
    side.contra = contra;
    side.held = held;
    side.held_strong = strong;
    return side;
}

ROT_AVX2_CLONES
static void measure_cell_view(cell_pixels *restrict cell, cell_tolerance tol, cell_metrics *restrict m) {
    uint8_t same = 0U;
    uint8_t glass = 0U;
    uint32_t sum = 0U;
    for (uint32_t i = 0U; i < cell->count; ++i) {
        uint8_t vc = cell->curr[i];
        uint8_t vp = cell->prev[i];
        uint8_t diff = vc > vp ? (uint8_t)(vc - vp) : (uint8_t)(vp - vc);
        uint8_t is_same = diff <= tol.same ? UINT8_MAX : 0U;
        cell->same[i] = is_same;
        cell->seen[i] = cell->seen[i] >= 2U ? UINT8_MAX : 0U;
        same = (uint8_t)(same + (is_same & 1U));
        glass = (uint8_t)(glass + (diff <= 14U ? 1U : 0U));
        sum += diff;
    }
    m->pixels = cell->count;
    m->same_px = same;
    m->glass_same_px = glass;
    m->sum_view_diff = sum;
}

static void copy_cell(uint8_t *restrict out, const uint8_t *restrict from, uint32_t stride, uint32_t w, uint32_t h) {
    for (uint32_t y = 0U; y < h; ++y) {
        if (w == ROT_FIXED_CELL) {
            memcpy(out + (size_t)y * ROT_FIXED_CELL, from + (size_t)y * stride, ROT_FIXED_CELL);
        } else {
            memcpy(out + (size_t)y * w, from + (size_t)y * stride, w);
        }
    }
}

static cell_metrics measure_cell(const rot_page *page, const rot_part_rec *part, int32_t px, int32_t py, uint32_t cx,
                                 uint32_t cy, int32_t dx, int32_t dy, bool exact) {
    const uint32_t x0 = cx * ROT_FIXED_CELL;
    const uint32_t y0 = cy * ROT_FIXED_CELL;
    const uint32_t x1 = x0 + ROT_FIXED_CELL < page->width ? x0 + ROT_FIXED_CELL : page->width;
    const uint32_t y1 = y0 + ROT_FIXED_CELL < page->height ? y0 + ROT_FIXED_CELL : page->height;
    const uint32_t w = x1 - x0;
    const uint32_t h = y1 - y0;
    const cell_tolerance tol =
        exact ? (cell_tolerance){.same = 0U, .contra = 6U, .strong = 16U} : (cell_tolerance){6U, 22U, 24U};
    cell_metrics m = {.bdx = dx, .bdy = dy};
    m.use_bwd = find_bwd_shift(page, part, px, py, x0, y0, x1, y1, dx, dy, &m.bdx, &m.bdy);

    const size_t off = (size_t)y0 * page->width + x0;
    cell_pixels cell;
    cell.count = w * h;
    copy_cell(cell.curr, page->curr_plane.luma + off, page->width, w, h);
    copy_cell(cell.prev, page->prev_plane.luma + off, page->width, w, h);
    copy_cell(cell.ref, page->ref_plane.luma + off, page->width, w, h);
    copy_cell(cell.seen, page->ref_qual + off, page->width, w, h);
    measure_cell_view(&cell, tol, &m);

    cell_side fwd = measure_cell_side(&cell, cell.curr, cell.ref, cell.seen, tol);
    cell_side bwd = {.corr = {.amin = 255U, .bmin = 255U}, .held_min = 255U};
    if (m.use_bwd) {
        uint8_t all[CELL_PIXELS];
        memset(all, UINT8_MAX, sizeof all);
        size_t from = (size_t)((int64_t)y0 - m.bdy) * page->width + (size_t)((int64_t)x0 - m.bdx);
        copy_cell(cell.back, page->curr_plane.luma + from, page->width, w, h);
        bwd = measure_cell_side(&cell, cell.prev, cell.back, all, tol);
    }
    m.fwd = fwd.corr;
    m.bwd = bwd.corr;
    m.valid_fwd = fwd.corr.n;
    m.fwd_contra_px = fwd.contra;
    m.static_fwd_px = fwd.held;
    m.static_bwd_px = bwd.held;
    m.static_strong_px = fwd.held_strong + bwd.held_strong;
    m.sum_fwd_diff = fwd.sum_diff;
    m.sum_bwd_diff = bwd.sum_diff;
    m.static_min = fwd.held_min < bwd.held_min ? fwd.held_min : bwd.held_min;
    m.static_max = fwd.held_max > bwd.held_max ? fwd.held_max : bwd.held_max;
    return m;
}

static uint8_t cell_max_view_qual(const rot_page *page, uint32_t cx, uint32_t cy) {
    uint32_t x0 = cx * ROT_FIXED_CELL;
    uint32_t y0 = cy * ROT_FIXED_CELL;
    uint32_t x1 = x0 + ROT_FIXED_CELL < page->width ? x0 + ROT_FIXED_CELL : page->width;
    uint32_t y1 = y0 + ROT_FIXED_CELL < page->height ? y0 + ROT_FIXED_CELL : page->height;
    uint8_t max_r = 0U;
    uint8_t max_c = 0U;
    for (uint32_t y = y0; y < y1; ++y) {
        if (page->qual_row[y] > max_r) {
            max_r = page->qual_row[y];
        }
    }
    for (uint32_t x = x0; x < x1; ++x) {
        if (page->qual_col[x] > max_c) {
            max_c = page->qual_col[x];
        }
    }
    return max_r < max_c ? max_r : max_c;
}

static rot_status distrust_cell_history(rot_page *page, rot_part_rec *part, uint32_t cx, uint32_t cy, uint32_t depth) {
    int32_t x0 = (int32_t)(cx * ROT_FIXED_CELL);
    int32_t y0 = (int32_t)(cy * ROT_FIXED_CELL);
    int32_t x1 = (int32_t)(x0 + ROT_FIXED_CELL < (int32_t)page->width ? x0 + ROT_FIXED_CELL : (int32_t)page->width);
    int32_t y1 = (int32_t)(y0 + ROT_FIXED_CELL < (int32_t)page->height ? y0 + ROT_FIXED_CELL : (int32_t)page->height);
    uint8_t max_vq = cell_max_view_qual(page, cx, cy);
    uint8_t luma_buf[ROT_FIXED_CELL * ROT_FIXED_CELL];
    uint8_t qual_buf[ROT_FIXED_CELL * ROT_FIXED_CELL];
    size_t bw = (size_t)(x1 - x0);
    size_t bh = (size_t)(y1 - y0);

    uint32_t n = depth < part->recent_count ? depth : part->recent_count;
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t idx = (part->recent_head + ROT_RECENT_POS_MAX - 1U - k) % ROT_RECENT_POS_MAX;
        rot_page_pos pos = part->recent[idx];
        rot_box box = {
            .x0 = pos.x + x0,
            .y0 = pos.y + y0,
            .x1 = pos.x + x1,
            .y1 = pos.y + y1,
        };
        rot_status st = rot_canvas_read_luma(part->canvas, box, luma_buf, qual_buf, bw);
        if (st != ROT_OK) {
            return st;
        }
        uint8_t max_cq = 0U;
        uint32_t match_px = 0U;
        for (size_t ry = 0; ry < bh; ++ry) {
            const uint8_t *cl = page->curr_plane.luma + (size_t)((uint32_t)y0 + ry) * page->width + (size_t)x0;
            for (size_t rx = 0; rx < bw; ++rx) {
                size_t i = ry * bw + rx;
                uint8_t qv = qual_buf[i];
                if (qv > max_cq) {
                    max_cq = qv;
                }
                if (qv > 1U) {
                    int d = (int)luma_buf[i] - (int)cl[rx];
                    if (d >= -12 && d <= 12) {
                        match_px++;
                    }
                }
            }
        }
        /* Only distrust if no strictly better sighting replaced this cell and canvas still resembles it. */
        if (max_cq > 1U && max_cq <= max_vq && match_px >= 1U) {
            rot_page_invalidate_ref_cache(page);
            st = rot_canvas_distrust(part->canvas, box);
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    return ROT_OK;
}

static bool cell_has_fixed_neighbour(const rot_page *page, uint32_t cx, uint32_t cy) {
    uint32_t y0 = cy > 0U ? cy - 1U : 0U;
    uint32_t y1 = cy + 1U < page->cells_h ? cy + 1U : page->cells_h - 1U;
    uint32_t x0 = cx > 0U ? cx - 1U : 0U;
    uint32_t x1 = cx + 1U < page->cells_w ? cx + 1U : page->cells_w - 1U;
    for (uint32_t ny = y0; ny <= y1; ++ny) {
        for (uint32_t nx = x0; nx <= x1; ++nx) {
            if (nx == cx && ny == cy) {
                continue;
            }
            /* Only consult cells already confirmed before this pass so promotion cannot cascade in one frame. */
            if ((page->cells[(size_t)ny * page->cells_w + nx].flags & ROT_CELL_FLAG_PREV_FIXED) != 0U) {
                return true;
            }
        }
    }
    return false;
}

uint8_t rot_page_estimate_bg(const rot_page *page) {
    uint32_t hist[256] = {0};
    uint32_t total = 0U;
    uint32_t y0 = page->height / 4U;
    uint32_t y1 = (page->height * 3U) / 4U;
    if (y1 <= y0) {
        y0 = 0U;
        y1 = page->height;
    }
    uint32_t stride_y = (y1 - y0) > 64U ? (y1 - y0) / 64U : 1U;
    uint32_t margin = page->width >= 16U ? 8U : page->width / 2U;
    for (uint32_t y = y0; y < y1; y += stride_y) {
        const uint8_t *row = page->curr_plane.luma + (size_t)y * page->width;
        for (uint32_t x = 0U; x < margin; ++x) {
            hist[row[x]]++;
            hist[row[page->width - 1U - x]]++;
            total += 2U;
        }
    }
    if (total == 0U) {
        return 250U;
    }
    uint32_t best_v = 0U;
    uint32_t best_c = 0U;
    for (uint32_t v = 0U; v < 256U; ++v) {
        if (hist[v] > best_c) {
            best_c = hist[v];
            best_v = v;
        }
    }
    return (uint8_t)best_v;
}

static bool edge_fade_rows_ramp(const uint8_t *co, const uint8_t *cm, const uint8_t *ci, const uint8_t *ro,
                                const uint8_t *rm, const uint8_t *ri, const uint8_t *qo, const uint8_t *qm,
                                const uint8_t *qi, uint32_t x0, uint32_t x1, int32_t b_dx, uint8_t page_bg,
                                bool a_between, bool b_between) {
    uint32_t pairs = 0U;
    uint32_t sum_do = 0U;
    uint32_t sum_dm = 0U;
    uint32_t sum_di = 0U;
    uint32_t ramp_pairs = 0U;
    uint32_t sum_bo = 0U;
    uint32_t sum_bm = 0U;
    uint32_t sum_bi = 0U;
    for (uint32_t x = x0; x < x1; ++x) {
        size_t bx = (size_t)((int64_t)x + (int64_t)b_dx);
        if (qo != NULL && (qo[bx] < 2U || qm[bx] < 2U || qi[bx] < 2U)) {
            continue;
        }
        if (b_between) {
            uint32_t bo_bg = abs_diff_u8(ro[bx], page_bg);
            uint32_t bm_bg = abs_diff_u8(rm[bx], page_bg);
            uint32_t bi_bg = abs_diff_u8(ri[bx], page_bg);
            uint32_t co_bg = abs_diff_u8(co[x], page_bg);
            if (co_bg > bo_bg) {
                sum_bo += bo_bg;
                sum_bm += bm_bg;
                sum_bi += bi_bg;
                ramp_pairs++;
            }
        }
        bool ref_flat = a_between && abs_diff_u8(ro[bx], ri[bx]) <= 4U && abs_diff_u8(ro[bx], rm[bx]) <= 4U;
        bool cur_flat = b_between && abs_diff_u8(co[x], ci[x]) <= 4U && abs_diff_u8(co[x], cm[x]) <= 4U;
        if (!ref_flat && !cur_flat) {
            continue;
        }
        sum_do += abs_diff_u8(co[x], ro[bx]);
        sum_dm += abs_diff_u8(cm[x], rm[bx]);
        sum_di += abs_diff_u8(ci[x], ri[bx]);
        pairs++;
    }
    /* A true fade ramps smoothly across both halves, whereas a header border jumps only on its last pixel. */
    if (pairs >= 2U && sum_dm < sum_do && sum_di < sum_dm && sum_di + pairs * 2U <= sum_do) {
        return true;
    }
    return ramp_pairs >= 2U && sum_bo < sum_bm && sum_bm < sum_bi && sum_bo + ramp_pairs * 2U <= sum_bi;
}

/* Detects uniform or edge-clipped vertical fade bands that ramp monotonically from page_bg toward ref. */
static bool plane_pair_is_edge_fade(const rot_page *page, const uint8_t *a_luma, const uint8_t *b_luma,
                                    const uint8_t *b_qual, int32_t b_dx, int32_t b_dy, uint32_t cx, uint32_t cy,
                                    const corr_accum *ca, uint8_t page_bg, bool allow_sharper) {
    if (ca->n < 16U) {
        return false;
    }
    bool in_top = cy < page->cells_h / 3U;
    bool in_bot = cy >= (page->cells_h * 2U) / 3U;
    if (!in_top && !in_bot) {
        return false;
    }
    int mean_a = (int)(ca->sum_a / ca->n);
    int mean_b = (int)(ca->sum_b / ca->n);
    int bg = (int)page_bg;
    bool a_between = (mean_b < bg && mean_a > mean_b + 2 && mean_a <= bg + 2) ||
                     (mean_b > bg && mean_a < mean_b - 2 && mean_a >= bg - 2);
    bool b_between = allow_sharper && ((mean_a < bg && mean_b > mean_a + 2 && mean_b <= bg + 2) ||
                                       (mean_a > bg && mean_b < mean_a - 2 && mean_b >= bg - 2));
    if (!a_between && !b_between) {
        return false;
    }

    uint32_t x0 = cx * ROT_FIXED_CELL;
    uint32_t y0 = cy * ROT_FIXED_CELL;
    uint32_t x1 = x0 + ROT_FIXED_CELL < page->width ? x0 + ROT_FIXED_CELL : page->width;
    uint32_t y1 = y0 + ROT_FIXED_CELL < page->height ? y0 + ROT_FIXED_CELL : page->height;
    if (y1 <= y0 + 2U) {
        return false;
    }
    uint32_t y_out = in_top ? y0 : y1 - 1U;
    uint32_t y_mid = (y0 + y1) / 2U;
    uint32_t y_in = in_top ? y1 - 1U : y0;
    int64_t bo = (int64_t)y_out + (int64_t)b_dy;
    int64_t bm = (int64_t)y_mid + (int64_t)b_dy;
    int64_t bi = (int64_t)y_in + (int64_t)b_dy;
    if (bo < 0 || bm < 0 || bi < 0 || bo >= (int64_t)page->height || bm >= (int64_t)page->height ||
        bi >= (int64_t)page->height || (int64_t)x0 + b_dx < 0 || (int64_t)x1 + b_dx > (int64_t)page->width) {
        return false;
    }

    size_t w = page->width;
    return edge_fade_rows_ramp(
        a_luma + (size_t)y_out * w, a_luma + (size_t)y_mid * w, a_luma + (size_t)y_in * w, b_luma + (size_t)bo * w,
        b_luma + (size_t)bm * w, b_luma + (size_t)bi * w, b_qual != NULL ? b_qual + (size_t)bo * w : NULL,
        b_qual != NULL ? b_qual + (size_t)bm * w : NULL, b_qual != NULL ? b_qual + (size_t)bi * w : NULL, x0, x1, b_dx,
        page_bg, a_between, b_between);
}

/* What a changed cell of a view at rest calls for. */
typedef enum cell_change {
    CELL_SAME = 0,
    CELL_NEW, /* it is what the page shows now */
    CELL_UNSURE, /* it may be back to what it was in the next frame */
    CELL_COVERED, /* the same, over a part of the page that was seen well */
} cell_change;

/* What there is to know of a cell before deciding on it. It does not depend on what is decided on other cells, except
 * that find_bwd_shift looks at where the fixed ones are. */
typedef struct cell_look {
    uint32_t cx;
    cell_metrics m;
    moved_cell_stats moved; /* where has_moved is set */
    bool has_moved;
    cell_change change; /* of a view at rest */
    bool fwd_true_fade;
    bool curr_faded;
    bool curr_is_bg;
    bool bwd_fade;
} cell_look;

/* fwd is the view against the page. */
static void judge_view_fades(const rot_page *page, uint32_t cy, uint8_t page_bg, const corr_accum *fwd,
                             cell_look *look) {
    const uint8_t *curr = page->curr_plane.luma;
    const uint8_t *ref = page->ref_plane.luma;
    look->fwd_true_fade = corr_is_fade(fwd, true) || plane_pair_is_edge_fade(page, curr, ref, page->ref_qual, 0, 0,
                                                                             look->cx, cy, fwd, page_bg, true);
    look->curr_faded = corr_is_fade(fwd, false) || plane_pair_is_edge_fade(page, curr, ref, page->ref_qual, 0, 0,
                                                                           look->cx, cy, fwd, page_bg, false);
    look->curr_is_bg = corr_is_blank_bg(fwd, page_bg);
}

static void judge_fades(const rot_page *page, uint32_t cx, uint32_t cy, uint8_t page_bg, cell_look *look) {
    const cell_metrics *m = &look->m;
    const uint8_t *curr = page->curr_plane.luma;
    judge_view_fades(page, cy, page_bg, &m->fwd, look);
    look->bwd_fade = corr_is_fade(&m->bwd, false) || corr_is_blank_bg(&m->bwd, page_bg) ||
                     (m->use_bwd && plane_pair_is_edge_fade(page, page->prev_plane.luma, curr, NULL, -m->bdx, -m->bdy,
                                                            cx, cy, &m->bwd, page_bg, false));
}

/* Whether a cell shows what the page has there, or nearly so. */
static bool cell_agrees(const cell_metrics *m) {
    return m->valid_fwd >= 16U && m->fwd_contra_px < 4U && m->sum_fwd_diff <= m->valid_fwd * 4U;
}

static rot_status update_one_fixed_cell(rot_page *page, rot_part_rec *part, uint32_t cy, bool exact, bool on_edge,
                                        uint8_t page_bg, const cell_look *look) {
    const cell_metrics *m = &look->m;
    uint32_t cx = look->cx;
    size_t idx = (size_t)cy * page->cells_w + cx;
    rot_cell_state *cs = &page->cells[idx];
    uint32_t min_core = exact ? 16U : CELL_CORE;
    uint32_t static_contra = m->static_fwd_px > m->static_bwd_px ? m->static_fwd_px : m->static_bwd_px;
    uint32_t static_range = m->static_max >= m->static_min ? (uint32_t)(m->static_max - m->static_min) : 0U;
    bool mostly_same =
        m->pixels > 0U && (m->same_px * 4U >= m->pixels * 3U) && (exact || m->sum_view_diff <= m->pixels * 5U);
    bool near_fixed = exact && !on_edge && cell_has_fixed_neighbour(page, cx, cy);
    bool fwd_fade = look->fwd_true_fade || look->curr_is_bg;
    bool bwd_fade = look->bwd_fade;
    bool corr_fade = (m->static_bwd_px > m->static_fwd_px) ? bwd_fade : fwd_fade;
    int bg_dmin = (int)m->static_min - (int)page_bg;
    int bg_dmax = (int)m->static_max - (int)page_bg;
    bool static_is_bg = m->static_max >= m->static_min && static_range <= 2U && bg_dmin >= -1 && bg_dmin <= 1 &&
                        bg_dmax >= -1 && bg_dmax <= 1;

    /* Translucent blurred chrome (glass headers) shifts slightly as text scrolls behind it while contradicting ref. */
    bool glass_contra = exact && !corr_fade && m->pixels > 0U && m->valid_fwd >= 32U &&
                        m->glass_same_px * 4U >= m->pixels * 3U && m->fwd_contra_px * 4U >= m->valid_fwd * 3U &&
                        m->sum_fwd_diff > 2U * m->sum_view_diff + 64U;

    bool has_contra =
        static_contra >= min_core || glass_contra || (near_fixed && (static_contra >= 2U || m->static_strong_px >= 2U));
    if (has_contra && (corr_fade || (static_is_bg && !glass_contra))) {
        has_contra = false;
    }
    if (has_contra && on_edge && !glass_contra && static_contra < 32U && static_range < 24U) {
        has_contra = false;
    }
    if (has_contra && on_edge && !glass_contra && !mostly_same && static_range < 24U) {
        has_contra = false;
    }

    bool agrees_canvas = cell_agrees(m);
    bool holds_glass = (cs->flags & ROT_CELL_FLAG_FIXED) != 0U && exact && !corr_fade && m->valid_fwd >= 16U &&
                       m->fwd_contra_px * 2U >= m->valid_fwd && m->sum_view_diff < m->sum_fwd_diff;

    /* A cell that matches the moving canvas without contradicting it must not promote on stale history. */
    if (agrees_canvas && !has_contra && (cs->flags & ROT_CELL_FLAG_FIXED) == 0U) {
        cs->same_streak = 0U;
        cs->contra_count = 0U;
        cs->diff_streak = 0U;
        return ROT_OK;
    }

    if (mostly_same || has_contra || holds_glass) {
        cs->diff_streak = 0U;
        if (has_contra && cs->contra_count < 255U) {
            cs->contra_count++;
        }
        if (cs->contra_count > 0U && cs->same_streak < 255U) {
            cs->same_streak++;
        }
        bool promote = cs->contra_count >= 2U || (cs->same_streak >= 3U && cs->contra_count >= 1U);
        if ((cs->flags & ROT_CELL_FLAG_FIXED) == 0U && promote) {
            cs->flags |= ROT_CELL_FLAG_FIXED;
            page->fixed_cells[idx] = 1U;
            page->fixed_count++;
            page->view_mask_dirty = true;
            return distrust_cell_history(page, part, cx, cy, ROT_RECENT_POS_MAX);
        }
        return ROT_OK;
    }

    cs->same_streak = 0U;
    if ((cs->flags & ROT_CELL_FLAG_FIXED) == 0U) {
        cs->contra_count = 0U;
        cs->diff_streak = 0U;
    } else {
        if (cs->diff_streak < 255U) {
            cs->diff_streak++;
        }
        if (agrees_canvas || cs->diff_streak >= 2U) {
            cs->flags = 0U;
            cs->contra_count = 0U;
            cs->diff_streak = 0U;
            page->fixed_cells[idx] = 0U;
            page->fixed_count--;
            page->view_mask_dirty = true;
        }
    }
    return ROT_OK;
}

static cell_change judge_changed_cell(const rot_page *page, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    uint8_t rmin = 255U;
    uint8_t rmax = 0U;
    uint8_t cmin = 255U;
    uint8_t cmax = 0U;
    uint8_t min_diff_q = 255U;
    uint32_t valid = 0U;
    uint32_t diff_ref = 0U;
    uint32_t agree_prev = 0U;
    uint32_t mono_fade = 0U;
    corr_accum ref_corr = {.amin = 255U, .amax = 0U, .bmin = 255U, .bmax = 0U};
    corr_accum prev_corr = {.amin = 255U, .amax = 0U, .bmin = 255U, .bmax = 0U};

    for (uint32_t py = y0; py < y1; ++py) {
        size_t off = (size_t)py * page->width;
        const uint8_t *pc = page->curr_plane.luma + off;
        const uint8_t *pp = page->prev_plane.luma + off;
        const uint8_t *pr = page->ref_plane.luma + off;
        const uint8_t *pq = page->ref_qual + off;
        for (uint32_t px = x0; px < x1; ++px) {
            uint8_t qv = pq[px];
            if (qv < 2U) {
                continue;
            }
            valid++;
            uint8_t vc = pc[px];
            uint8_t vp = pp[px];
            uint8_t vr = pr[px];
            corr_add(&ref_corr, vc, vr);
            corr_add(&prev_corr, vc, vp);
            if (vc < cmin) {
                cmin = vc;
            }
            if (vc > cmax) {
                cmax = vc;
            }
            if (vr < rmin) {
                rmin = vr;
            }
            if (vr > rmax) {
                rmax = vr;
            }
            if (vc != vr) {
                diff_ref++;
                if (qv < min_diff_q) {
                    min_diff_q = qv;
                }
                if (vc == vp) {
                    agree_prev++;
                } else if ((vc < vp && vp < vr) || (vc > vp && vp > vr)) {
                    mono_fade++;
                }
            }
        }
    }
    if (valid < 16U || diff_ref == 0U) {
        return CELL_SAME;
    }
    uint32_t c_range = (uint32_t)(cmax - cmin);
    uint32_t r_range = (uint32_t)(rmax - rmin);
    bool fade_in = (c_range > r_range && (corr_is_fade(&ref_corr, true) || corr_is_fade(&prev_corr, true))) ||
                   (mono_fade * 4U >= diff_ref * 3U && c_range >= r_range);
    bool confirmed = agree_prev == diff_ref && c_range >= r_range;
    if (fade_in || confirmed) {
        return CELL_NEW;
    }
    return min_diff_q >= 16U ? CELL_COVERED : CELL_UNSURE;
}

/* Keeps a cell of the page as it is in this frame. */
static void shield_cell(rot_page *page, size_t idx, bool *io_shielded) {
    if (!*io_shielded) {
        memcpy(page->refresh_fixed, page->fixed_cells, page->cell_count);
        *io_shielded = true;
    }
    page->refresh_fixed[idx] = 1U;
}

static bool row_diff_stats(const rot_page *page, uint32_t y, uint32_t *out_valid, uint32_t *out_diff,
                           uint64_t *out_sum_d, uint8_t *out_max_q) {
    size_t off = (size_t)y * page->width;
    const uint8_t *pc = page->curr_plane.luma + off;
    const uint8_t *pr = page->ref_plane.luma + off;
    const uint8_t *pq = page->ref_qual + off;
    uint32_t valid = 0U;
    uint32_t diff = 0U;
    uint64_t sum_d = 0U;
    uint8_t max_q = 0U;
    for (uint32_t x = 0U; x < page->width; ++x) {
        if (pq[x] < 2U) {
            continue;
        }
        valid++;
        if (pq[x] > max_q) {
            max_q = pq[x];
        }
        uint32_t d = pc[x] > pr[x] ? (uint32_t)(pc[x] - pr[x]) : (uint32_t)(pr[x] - pc[x]);
        if (d >= 16U) {
            diff++;
        }
        sum_d += d;
    }
    *out_valid = valid;
    *out_diff = diff;
    *out_sum_d = sum_d;
    if (out_max_q != NULL) {
        *out_max_q = max_q;
    }
    return valid * 4U >= page->width * 3U;
}

/* Distrust a vanished autohide edge bar when ref has a full-width edge bar seam and curr is smooth across it. */
static rot_status distrust_vanished_edge_bar(rot_page *page, rot_part_rec *part, int32_t x, int32_t y, int32_t dx,
                                             int32_t dy) {
    if (dx != 0 || dy <= 0 || page->height < 64U) {
        return ROT_OK;
    }
    uint32_t max_band = page->height / 4U;
    uint32_t band = 0U;
    uint8_t band_max_q = 0U;
    while (band < max_band) {
        uint32_t v = 0U;
        uint32_t d = 0U;
        uint64_t sd = 0U;
        uint8_t mq = 0U;
        if (!row_diff_stats(page, band, &v, &d, &sd, &mq) || d * 5U < v * 4U || sd < (uint64_t)v * 24U) {
            break;
        }
        /* Require both outer left and right edges to disagree so a centred picture never looks like a bar. */
        size_t off = (size_t)band * page->width;
        uint32_t dl = page->curr_plane.luma[off] > page->ref_plane.luma[off]
                          ? (uint32_t)(page->curr_plane.luma[off] - page->ref_plane.luma[off])
                          : (uint32_t)(page->ref_plane.luma[off] - page->curr_plane.luma[off]);
        size_t right = off + page->width - 1U;
        uint32_t dr = page->curr_plane.luma[right] > page->ref_plane.luma[right]
                          ? (uint32_t)(page->curr_plane.luma[right] - page->ref_plane.luma[right])
                          : (uint32_t)(page->ref_plane.luma[right] - page->curr_plane.luma[right]);
        if (dl < 16U || dr < 16U) {
            break;
        }
        if (mq > band_max_q) {
            band_max_q = mq;
        }
        band++;
    }
    /* A vanished header was only ever painted near the top edge (low quality), never in the clean interior. */
    if (band < 4U || band >= max_band || band + 4U >= page->height || band_max_q >= 80U) {
        return ROT_OK;
    }
    for (uint32_t k = 0U; k < 4U; ++k) {
        uint32_t v = 0U;
        uint32_t d = 0U;
        uint64_t sd = 0U;
        if (!row_diff_stats(page, band + k, &v, &d, &sd, NULL) || d * 10U > v) {
            return ROT_OK;
        }
    }
    const uint8_t *r0 = page->ref_plane.luma + (size_t)(band - 1U) * page->width;
    const uint8_t *r1 = page->ref_plane.luma + (size_t)band * page->width;
    const uint8_t *c0 = page->curr_plane.luma + (size_t)(band - 1U) * page->width;
    const uint8_t *c1 = page->curr_plane.luma + (size_t)band * page->width;
    uint64_t r_step = 0U;
    uint64_t c_step = 0U;
    for (uint32_t px = 0U; px < page->width; ++px) {
        r_step += r0[px] > r1[px] ? (uint64_t)(r0[px] - r1[px]) : (uint64_t)(r1[px] - r0[px]);
        c_step += c0[px] > c1[px] ? (uint64_t)(c0[px] - c1[px]) : (uint64_t)(c1[px] - c0[px]);
    }
    if (r_step >= (uint64_t)page->width * 32U && c_step * 4U <= r_step) {
        rot_page_invalidate_ref_cache(page);
        rot_status st = rot_canvas_distrust(part->canvas, (rot_box){x, y, x + (int32_t)page->width, y + (int32_t)band});
        if (st == ROT_OK) {
            memset(page->ref_qual, 1, (size_t)band * page->width);
        }
        return st;
    }
    return ROT_OK;
}

static moved_cell_stats scan_moved_cell(const rot_page *page, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                                        int32_t dx, int32_t dy, uint8_t page_bg, corr_accum *out_fwd) {
    int64_t sx0 = (int64_t)x0 + (int64_t)dx;
    int64_t sy0 = (int64_t)y0 + (int64_t)dy;
    int64_t sx1 = (int64_t)x1 + (int64_t)dx;
    int64_t sy1 = (int64_t)y1 + (int64_t)dy;
    moved_cell_stats s = {
        .has_prev = sx0 >= 0 && sy0 >= 0 && sx1 <= (int64_t)page->width && sy1 <= (int64_t)page->height,
        .min_diff_q = 255U,
        .min_strong_q = 255U,
        .cmin = 255U,
        .rmin = 255U,
    };
    *out_fwd = (corr_accum){.amin = 255U, .amax = 0U, .bmin = 255U, .bmax = 0U};

    for (uint32_t py = y0; py < y1; ++py) {
        size_t off = (size_t)py * page->width;
        const uint8_t *pc = page->curr_plane.luma + off;
        const uint8_t *pv = page->prev_plane.luma + off;
        const uint8_t *pr = page->ref_plane.luma + off;
        const uint8_t *pq = page->ref_qual + off;
        const uint8_t *pp =
            s.has_prev ? page->prev_plane.luma + (size_t)((int64_t)py + (int64_t)dy) * page->width : NULL;
        for (uint32_t px = x0; px < x1; ++px) {
            uint8_t qv = pq[px];
            if (qv < 2U) {
                continue;
            }
            uint8_t vc = pc[px];
            uint8_t vr = pr[px];
            corr_add(out_fwd, vc, vr);
            uint8_t vp_sh = s.has_prev ? pp[(size_t)((int64_t)px + (int64_t)dx)] : 0U;
            accum_moved_pixel(&s, vc, pv[px], vr, qv, vp_sh, page_bg);
        }
    }
    return s;
}

static rot_status apply_moved_cell_policy(rot_page *page, rot_part_rec *part, int32_t x, int32_t y, uint32_t cx,
                                          uint32_t cy, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, int32_t dx,
                                          int32_t dy, const moved_cell_stats *s, bool fwd_true_fade, bool curr_faded,
                                          bool curr_is_bg, bool row_has_fixed, bool *io_shielded) {
    if (s->diff_ref == 0U || s->valid < 16U) {
        return ROT_OK;
    }
    size_t idx = (size_t)cy * page->cells_w + cx;
    uint32_t c_range = (uint32_t)(s->cmax - s->cmin);
    uint32_t r_range = (uint32_t)(s->rmax - s->rmin);
    int32_t adx = dx < 0 ? -dx : dx;
    int32_t ady = dy < 0 ? -dy : dy;
    bool real_move = adx >= 4 || ady >= 4;
    bool clean_view = page->cells[idx].contra_count == 0U;
    uint8_t cell_q = cell_max_view_qual(page, cx, cy);
    bool flicker_cell = (s->exact_same_ref * 4U < s->valid) || (s->has_prev && s->exact_same_prev * 4U < s->valid);
    bool allow_lower_q = !row_has_fixed && !curr_faded && (s->same_view < s->diff_ref || curr_is_bg);
    bool exact_consensus = s->has_prev && s->agree_prev == s->diff_ref && clean_view &&
                           ((real_move && (cell_q >= s->min_diff_q || allow_lower_q)) ||
                            (s->same_view < s->diff_ref && c_range >= r_range + 8U) ||
                            (s->same_view < s->diff_ref && c_range >= r_range && cell_q >= s->min_diff_q));
    bool flicker_consensus = flicker_cell && s->has_prev && s->strong_diff >= 1U &&
                             s->strong_agree_prev == s->strong_diff && clean_view && real_move &&
                             (cell_q >= s->min_strong_q || allow_lower_q);
    bool prev_fade_in = s->has_prev && clean_view && cell_q >= s->min_diff_q && s->mono_fade * 4U >= s->diff_ref * 3U &&
                        c_range >= r_range;
    if (exact_consensus || flicker_consensus || prev_fade_in) {
        rot_page_invalidate_ref_cache(page);
        rot_box box = {x + (int32_t)x0, y + (int32_t)y0, x + (int32_t)x1, y + (int32_t)y1};
        return rot_canvas_distrust(part->canvas, box);
    }
    /* Shield any previously seen non-faded cell against unconfirmed 1-frame occluders, including outer margins. */
    bool cell_fade = fwd_true_fade && !(s->same_non_bg >= 4U && s->large_diff_px >= 4U);
    if (!cell_fade &&
        ((!flicker_cell && s->min_diff_q >= 16U) || (flicker_cell && s->strong_diff > 0U && s->min_strong_q >= 16U))) {
        shield_cell(page, idx, io_shielded);
    }
    return ROT_OK;
}

static bool cell_row_has_fixed(const rot_page *page, uint32_t cy) {
    if (page->fixed_count == 0U) {
        return false;
    }
    const uint8_t *frow = page->fixed_cells + (size_t)cy * page->cells_w;
    return memchr(frow, 1, page->cells_w) != NULL;
}

#define BYTE_LOW_BITS UINT64_C(0x7F7F7F7F7F7F7F7F)
static_assert(ROT_FIXED_CELL == 8, "one word holds a row of a cell");

static inline uint64_t cell_row(const uint8_t *p) {
    uint64_t word;
    memcpy(&word, p, sizeof word);
    return word;
}

/* Gathers, for the first cells of a row, one word a cell: seen_all and seen_any have the top bit of each byte whose
 * column was seen in every row or in any, and differs and moved are zero where the cell equals the page and where it
 * shows what the last frame had there. Whole rows are read at a time because the planes lie outside the cache. */
ROT_AVX2_CLONES
static void scan_cell_row(const rot_page *page, uint32_t cy, uint32_t cells, int32_t dx, int32_t dy,
                          uint64_t *restrict scan) {
    uint64_t *restrict seen_all = scan;
    uint64_t *restrict seen_any = scan + cells;
    uint64_t *restrict differs = scan + (size_t)cells * 2U;
    uint64_t *restrict moved = scan + (size_t)cells * 3U;
    memset(seen_all, 0xFF, cells * sizeof *scan);
    memset(seen_any, 0, (size_t)cells * 3U * sizeof *scan);
    int64_t from_y = (int64_t)cy * ROT_FIXED_CELL - (int64_t)dy;
    bool inside = from_y >= 0 && from_y + ROT_FIXED_CELL <= (int64_t)page->height;
    /* Cells whose source lies in the view. The shift is never larger than the view. */
    uint32_t first = dx > 0 ? ((uint32_t)dx + ROT_FIXED_CELL - 1U) / ROT_FIXED_CELL : 0U;
    uint32_t last = dx < 0 ? (page->width - (uint32_t)-dx) / ROT_FIXED_CELL : cells;
    last = inside ? last : 0U;

    for (uint32_t r = 0U; r < ROT_FIXED_CELL; ++r) {
        size_t off = ((size_t)cy * ROT_FIXED_CELL + r) * page->width;
        const uint8_t *qual = page->ref_qual + off;
        const uint8_t *curr = page->curr_plane.luma + off;
        const uint8_t *ref = page->ref_plane.luma + off;
        for (uint32_t cx = 0U; cx < cells; ++cx) {
            uint64_t seen = cell_row(qual + (size_t)cx * ROT_FIXED_CELL) & UINT64_C(0xFEFEFEFEFEFEFEFE);
            seen = (((seen & BYTE_LOW_BITS) + BYTE_LOW_BITS) | seen) & ~BYTE_LOW_BITS;
            seen_all[cx] &= seen;
            seen_any[cx] |= seen;
            differs[cx] |= cell_row(curr + (size_t)cx * ROT_FIXED_CELL) ^ cell_row(ref + (size_t)cx * ROT_FIXED_CELL);
        }
        const uint8_t *prev = page->prev_plane.luma + off;
        for (uint32_t cx = first; cx < last; ++cx) {
            size_t x = (size_t)cx * ROT_FIXED_CELL;
            const uint8_t *from =
                page->curr_plane.luma + (size_t)(from_y + r) * page->width + (size_t)((int64_t)x - (int64_t)dx);
            moved[cx] |= cell_row(prev + x) ^ cell_row(from);
        }
    }
}

static bool cell_shows_page(const rot_page *page, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    if (x1 - x0 != ROT_FIXED_CELL) {
        return false;
    }
    uint64_t differs = 0U;
    for (uint32_t y = y0; y < y1; ++y) {
        size_t at = (size_t)y * page->width + x0;
        differs |= cell_row(page->curr_plane.luma + at) ^ cell_row(page->ref_plane.luma + at);
    }
    return differs == 0U;
}

static bool cell_shows_last_frame(const rot_page *page, uint32_t x0, uint32_t y0, int32_t dx, int32_t dy) {
    for (uint32_t y = y0; y < y0 + ROT_FIXED_CELL; ++y) {
        const uint8_t *prev = page->prev_plane.luma + (size_t)y * page->width + x0;
        const uint8_t *from = page->curr_plane.luma + (size_t)((int64_t)y - (int64_t)dy) * page->width +
                              (size_t)((int64_t)x0 - (int64_t)dx);
        if (cell_row(prev) != cell_row(from)) {
            return false;
        }
    }
    return true;
}

/* Whether a cell has nothing to tell: it shows what the page has there, or on an exact match the page has nothing there,
 * and the last frame shows it where it was then. */
static bool cell_can_skip(const rot_page *page, const rot_part_rec *part, const uint64_t *row_scan, int32_t px,
                          int32_t py, uint32_t cx, uint32_t cy, int32_t dx, int32_t dy, bool exact) {
    const rot_cell_state *cs = &page->cells[(size_t)cy * page->cells_w + cx];
    if ((cs->flags & ROT_CELL_FLAG_FIXED) != 0U) {
        return false;
    }
    uint32_t x0 = cx * ROT_FIXED_CELL;
    uint32_t y0 = cy * ROT_FIXED_CELL;
    if (x0 + ROT_FIXED_CELL > page->width || y0 + ROT_FIXED_CELL > page->height) {
        return false;
    }
    uint32_t x1 = x0 + ROT_FIXED_CELL;
    uint32_t y1 = y0 + ROT_FIXED_CELL;

    const uint32_t cells = page->width / ROT_FIXED_CELL;
    const uint64_t *scan = row_scan + cx;
    bool all_seen = scan[0] == ~BYTE_LOW_BITS;
    bool all_unseen = scan[cells] == 0U;
    if ((!all_seen && !all_unseen) || (all_seen && scan[(size_t)cells * 2U] != 0U)) {
        return false;
    }
    if (all_unseen && (!exact || cs->contra_count != 0U)) {
        return false;
    }

    int32_t bdx = dx;
    int32_t bdy = dy;
    if (find_bwd_shift(page, part, px, py, x0, y0, x1, y1, dx, dy, &bdx, &bdy)) {
        return (bdx == dx && bdy == dy) ? scan[(size_t)cells * 3U] == 0U
                                        : cell_shows_last_frame(page, x0, y0, bdx, bdy);
    }
    return true;
}

/* One pass over the cells of a view that moved. A few rows of cells at a time are looked at side by side, and then
 * decided on one after the other. */
typedef struct cell_pass {
    rot_page *page;
    rot_part_rec *part;
    int32_t x;
    int32_t y;
    int32_t dx;
    int32_t dy;
    bool exact;
    uint8_t page_bg;
    bool *shielded;
    uint32_t cy0; /* the rows that are looked at now */
    uint32_t rows;
    uint32_t parts;
    uint32_t look_count[ROT_CELL_ROWS]; /* in each row */
} cell_pass;

/* Looks at a cell. Returns false where there is nothing to decide, just as in cell_can_skip. */
static bool look_at_cell(const cell_pass *pass, uint32_t cx, uint32_t cy, cell_look *look) {
    const rot_page *page = pass->page;
    look->cx = cx;
    look->has_moved = false;
    look->m = measure_cell(page, pass->part, pass->x, pass->y, cx, cy, pass->dx, pass->dy, pass->exact);
    bool fixed = page->fixed_cells[(size_t)cy * page->cells_w + cx] != 0U;
    if (!pass->exact && !fixed && cell_agrees(&look->m) && look->m.static_fwd_px < CELL_CORE &&
        look->m.static_bwd_px < CELL_CORE) {
        return false;
    }
    judge_fades(page, cx, cy, pass->page_bg, look);
    return true;
}

/* Returns the view against the page. */
static corr_accum look_at_move(const cell_pass *pass, uint32_t cy, cell_look *look) {
    const rot_page *page = pass->page;
    uint32_t x0 = look->cx * ROT_FIXED_CELL;
    uint32_t y0 = cy * ROT_FIXED_CELL;
    uint32_t x1 = x0 + ROT_FIXED_CELL < page->width ? x0 + ROT_FIXED_CELL : page->width;
    uint32_t y1 = y0 + ROT_FIXED_CELL < page->height ? y0 + ROT_FIXED_CELL : page->height;
    corr_accum fwd = {0};
    look->moved = scan_moved_cell(page, x0, y0, x1, y1, pass->dx, pass->dy, pass->page_bg, &fwd);
    look->has_moved = true;
    return fwd;
}

/* Scans a row for cell_can_skip. Returns whether any of its cells can be skipped. */
static bool scan_row(const cell_pass *pass, uint32_t cy, uint64_t *scan) {
    const rot_page *page = pass->page;
    if ((cy + 1U) * ROT_FIXED_CELL > page->height) {
        return false;
    }
    scan_cell_row(page, cy, page->width / ROT_FIXED_CELL, pass->dx, pass->dy, scan);
    return true;
}

static void look_at_rows(void *context, uint32_t part) {
    cell_pass *pass = context;
    const rot_page *page = pass->page;
    uint64_t *scan = page->cell_scan + (size_t)part * page->cells_w * ROT_CELL_SCAN_WORDS;
    uint32_t end = rot_crew_share(pass->rows, pass->parts, part + 1U);
    for (uint32_t r = rot_crew_share(pass->rows, pass->parts, part); r < end; ++r) {
        uint32_t cy = pass->cy0 + r;
        uint8_t *skipped = page->cell_skipped + (size_t)r * page->cells_w;
        cell_look *looks = page->cell_looks + (size_t)r * page->cells_w;
        uint32_t count = 0U;
        bool can_skip = scan_row(pass, cy, scan);
        for (uint32_t cx = 0U; cx < page->cells_w; ++cx) {
            skipped[cx] = can_skip && cell_can_skip(page, pass->part, scan, pass->x, pass->y, cx, cy, pass->dx,
                                                    pass->dy, pass->exact)
                              ? 1U
                              : 0U;
            if (skipped[cx] != 0U) {
                continue;
            }
            if (!look_at_cell(pass, cx, cy, &looks[count])) {
                skipped[cx] = 1U;
                continue;
            }
            if (pass->exact && page->fixed_cells[(size_t)cy * page->cells_w + cx] == 0U) {
                (void)look_at_move(pass, cy, &looks[count]);
            }
            count++;
        }
        pass->look_count[r] = count;
    }
}

static void forget_streaks(rot_cell_state *restrict cells, const uint8_t *restrict skipped, uint32_t count) {
    for (uint32_t i = 0U; i < count; ++i) {
        uint8_t keep = skipped[i] != 0U ? 0U : UINT8_MAX;
        cells[i].same_streak &= keep;
        cells[i].contra_count &= keep;
        cells[i].diff_streak &= keep;
    }
}

static rot_status decide_on_cell(const cell_pass *pass, uint32_t cy, cell_look *look, bool *io_row_has_fixed) {
    rot_page *page = pass->page;
    uint32_t cx = look->cx;
    size_t idx = (size_t)cy * page->cells_w + cx;
    bool on_edge = cy == 0U || cy + 1U == page->cells_h || cx == 0U || cx + 1U == page->cells_w;
    rot_status st = update_one_fixed_cell(page, pass->part, cy, pass->exact, on_edge, pass->page_bg, look);
    if (st != ROT_OK) {
        return st;
    }
    if (*pass->shielded) {
        page->refresh_fixed[idx] = page->fixed_cells[idx];
    }
    if (page->fixed_cells[idx] != 0U) {
        *io_row_has_fixed = true;
        return ROT_OK;
    }
    if (!pass->exact) {
        return ROT_OK;
    }
    if (!look->has_moved) {
        (void)look_at_move(pass, cy, look);
    }
    uint32_t x0 = cx * ROT_FIXED_CELL;
    uint32_t y0 = cy * ROT_FIXED_CELL;
    uint32_t x1 = x0 + ROT_FIXED_CELL < page->width ? x0 + ROT_FIXED_CELL : page->width;
    uint32_t y1 = y0 + ROT_FIXED_CELL < page->height ? y0 + ROT_FIXED_CELL : page->height;
    return apply_moved_cell_policy(page, pass->part, pass->x, pass->y, cx, cy, x0, y0, x1, y1, pass->dx, pass->dy,
                                   &look->moved, look->fwd_true_fade, look->curr_faded, look->curr_is_bg,
                                   *io_row_has_fixed, pass->shielded);
}

/* Looks at the cells of a row from first on and decides on each before looking at the next. */
static rot_status finish_cell_row(const cell_pass *pass, uint32_t cy, uint32_t first, bool row_has_fixed) {
    rot_page *page = pass->page;
    uint64_t *scan = page->cell_scan;
    bool can_skip = scan_row(pass, cy, scan);
    for (uint32_t cx = first; cx < page->cells_w; ++cx) {
        uint8_t skipped = 1U;
        if (can_skip &&
            cell_can_skip(page, pass->part, scan, pass->x, pass->y, cx, cy, pass->dx, pass->dy, pass->exact)) {
            forget_streaks(&page->cells[(size_t)cy * page->cells_w + cx], &skipped, 1U);
            continue;
        }
        cell_look look;
        if (!look_at_cell(pass, cx, cy, &look)) {
            forget_streaks(&page->cells[(size_t)cy * page->cells_w + cx], &skipped, 1U);
            continue;
        }
        rot_status st = decide_on_cell(pass, cy, &look, &row_has_fixed);
        if (st != ROT_OK) {
            return st;
        }
    }
    return ROT_OK;
}

/* Decides on the rows that were looked at. Once a cell becomes fixed or ceases to be, what was seen of those after it
 * may not hold, so they are looked at again. */
static rot_status decide_on_rows(const cell_pass *pass) {
    rot_page *page = pass->page;
    bool stale = false;
    for (uint32_t r = 0U; r < pass->rows; ++r) {
        uint32_t cy = pass->cy0 + r;
        bool row_has_fixed = cell_row_has_fixed(page, cy);
        uint32_t settled = stale ? 0U : page->cells_w;
        cell_look *looks = page->cell_looks + (size_t)r * page->cells_w;
        for (uint32_t i = 0U; !stale && i < pass->look_count[r]; ++i) {
            size_t idx = (size_t)cy * page->cells_w + looks[i].cx;
            uint8_t was_fixed = page->fixed_cells[idx];
            rot_status st = decide_on_cell(pass, cy, &looks[i], &row_has_fixed);
            if (st != ROT_OK) {
                return st;
            }
            if (page->fixed_cells[idx] != was_fixed) {
                stale = true;
                settled = looks[i].cx + 1U;
            }
        }
        forget_streaks(page->cells + (size_t)cy * page->cells_w, page->cell_skipped + (size_t)r * page->cells_w,
                       settled);
        rot_status st = settled < page->cells_w ? finish_cell_row(pass, cy, settled, row_has_fixed) : ROT_OK;
        if (st != ROT_OK) {
            return st;
        }
    }
    return ROT_OK;
}

size_t rot_page_cell_scratch_bytes(const rot_page *page) {
    size_t looks = ROT_CELL_ROWS * (sizeof *page->cell_looks + sizeof *page->cell_skipped);
    return page->cells_w * (looks + ROT_CELL_PARTS * ROT_CELL_SCAN_WORDS * sizeof *page->cell_scan);
}

static rot_status prepare_cell_scratch(rot_page *page) {
    size_t cells = (size_t)page->cells_w * ROT_CELL_ROWS;
    if (page->cell_looks == NULL) {
        page->cell_looks = malloc(cells * sizeof *page->cell_looks);
    }
    if (page->cell_skipped == NULL) {
        page->cell_skipped = malloc(cells);
    }
    if (page->cell_scan == NULL) {
        page->cell_scan = malloc((size_t)page->cells_w * ROT_CELL_PARTS * ROT_CELL_SCAN_WORDS * sizeof(uint64_t));
    }
    return page->cell_looks != NULL && page->cell_skipped != NULL && page->cell_scan != NULL ? ROT_OK
                                                                                             : ROT_ERR_NO_MEMORY;
}

/* Goes through the view a few rows of cells at a time. */
static rot_status run_cell_rounds(cell_pass *pass, rot_crew_part look, rot_status (*decide)(const cell_pass *)) {
    const rot_page *page = pass->page;
    rot_status st = ROT_OK;
    for (; st == ROT_OK && pass->cy0 < page->cells_h; pass->cy0 += pass->rows) {
        uint32_t left = page->cells_h - pass->cy0;
        pass->rows = left < ROT_CELL_ROWS ? left : ROT_CELL_ROWS;
        uint32_t most = pass->rows < ROT_CELL_PARTS ? pass->rows : ROT_CELL_PARTS;
        pass->parts = rot_crew_parts((uint64_t)pass->rows * page->width * 4U * ROT_FIXED_CELL, most);
        rot_crew_run(pass->parts, look, pass);
        st = decide(pass);
    }
    return st;
}

static rot_status run_fused_fixed_and_paint(rot_page *page, rot_part_rec *part, int32_t x, int32_t y, int32_t dx,
                                            int32_t dy, bool exact, bool *io_shielded) {
    rot_status st = prepare_cell_scratch(page);
    if (st != ROT_OK) {
        return st;
    }
    /* Snapshot previously confirmed fixed cells into bit 1 before scanning this frame. */
    for (size_t i = 0U; i < page->cell_count; ++i) {
        if ((page->cells[i].flags & ROT_CELL_FLAG_FIXED) != 0U) {
            page->cells[i].flags |= ROT_CELL_FLAG_PREV_FIXED;
        } else {
            page->cells[i].flags &= (uint8_t)~ROT_CELL_FLAG_PREV_FIXED;
        }
    }
    cell_pass pass = {
        .page = page,
        .part = part,
        .x = x,
        .y = y,
        .dx = dx,
        .dy = dy,
        .exact = exact,
        .page_bg = rot_page_estimate_bg(page),
        .shielded = io_shielded,
    };
    return run_cell_rounds(&pass, look_at_rows, decide_on_rows);
}

/* Looks at the cells that are not fixed and do not show what the page has there. */
static void look_at_changes(void *context, uint32_t part) {
    cell_pass *pass = context;
    const rot_page *page = pass->page;
    bool at_rest = pass->dx == 0 && pass->dy == 0;
    uint32_t end = rot_crew_share(pass->rows, pass->parts, part + 1U);
    for (uint32_t r = rot_crew_share(pass->rows, pass->parts, part); r < end; ++r) {
        uint32_t cy = pass->cy0 + r;
        uint32_t y0 = cy * ROT_FIXED_CELL;
        uint32_t y1 = y0 + ROT_FIXED_CELL < page->height ? y0 + ROT_FIXED_CELL : page->height;
        cell_look *looks = page->cell_looks + (size_t)r * page->cells_w;
        uint32_t count = 0U;
        for (uint32_t cx = 0U; cx < page->cells_w; ++cx) {
            uint32_t x0 = cx * ROT_FIXED_CELL;
            uint32_t x1 = x0 + ROT_FIXED_CELL < page->width ? x0 + ROT_FIXED_CELL : page->width;
            if (page->fixed_cells[(size_t)cy * page->cells_w + cx] != 0U || cell_shows_page(page, x0, y0, x1, y1)) {
                continue;
            }
            cell_look *look = &looks[count];
            look->cx = cx;
            if (at_rest) {
                look->change = judge_changed_cell(page, x0, y0, x1, y1);
                count += look->change != CELL_SAME ? 1U : 0U;
            } else {
                corr_accum fwd = look_at_move(pass, cy, look);
                judge_view_fades(page, cy, pass->page_bg, &fwd, look);
                count++;
            }
        }
        pass->look_count[r] = count;
    }
}

static rot_status decide_on_changes(const cell_pass *pass) {
    rot_page *page = pass->page;
    bool at_rest = pass->dx == 0 && pass->dy == 0;
    for (uint32_t r = 0U; r < pass->rows; ++r) {
        uint32_t cy = pass->cy0 + r;
        uint32_t y0 = cy * ROT_FIXED_CELL;
        uint32_t y1 = y0 + ROT_FIXED_CELL < page->height ? y0 + ROT_FIXED_CELL : page->height;
        bool row_has_fixed = cell_row_has_fixed(page, cy);
        const cell_look *looks = page->cell_looks + (size_t)r * page->cells_w;
        for (uint32_t i = 0U; i < pass->look_count[r]; ++i) {
            const cell_look *look = &looks[i];
            uint32_t x0 = look->cx * ROT_FIXED_CELL;
            uint32_t x1 = x0 + ROT_FIXED_CELL < page->width ? x0 + ROT_FIXED_CELL : page->width;
            rot_status st = ROT_OK;
            if (!at_rest) {
                st = apply_moved_cell_policy(page, pass->part, pass->x, pass->y, look->cx, cy, x0, y0, x1, y1, pass->dx,
                                             pass->dy, &look->moved, look->fwd_true_fade, look->curr_faded,
                                             look->curr_is_bg, row_has_fixed, pass->shielded);
            } else if (look->change == CELL_NEW) {
                rot_page_invalidate_ref_cache(page);
                rot_box box = {pass->x + (int32_t)x0, pass->y + (int32_t)y0, pass->x + (int32_t)x1,
                               pass->y + (int32_t)y1};
                st = rot_canvas_distrust(pass->part->canvas, box);
            } else {
                page->unconfirmed_change = true;
                /* Shield clean background against unconfirmed 1-frame stationary occluders. */
                if (look->change == CELL_COVERED) {
                    shield_cell(page, (size_t)cy * page->cells_w + look->cx, pass->shielded);
                }
            }
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    return ROT_OK;
}

rot_status rot_page_update_and_prepare_fixed(rot_page *page, rot_part_rec *part, int32_t x, int32_t y, int32_t dx,
                                             int32_t dy, bool exact, bool *out_ref_valid,
                                             const uint8_t **out_paint_fixed) {
    *out_ref_valid = false;
    *out_paint_fixed = page->fixed_count > 0U ? page->fixed_cells : NULL;
    bool stationary = (dx == 0 && dy == 0);
    int64_t dx64 = (int64_t)x - (int64_t)part->last_x;
    int64_t dy64 = (int64_t)y - (int64_t)part->last_y;
    int64_t adx = dx64 < 0 ? -dx64 : dx64;
    int64_t ady = dy64 < 0 ? -dy64 : dy64;
    bool run_fixed =
        page->prev_same_part && (adx >= 4 || ady >= 4) && adx <= (int64_t)page->width && ady <= (int64_t)page->height;
    bool run_exact_paint = exact && (stationary || page->prev_same_part);
    if (!run_fixed && !run_exact_paint) {
        return ROT_OK;
    }

    rot_status st = rot_page_read_ref(page, part->canvas, x, y);
    if (st != ROT_OK) {
        return st;
    }
    *out_ref_valid = true;

    if (run_exact_paint && !stationary) {
        st = distrust_vanished_edge_bar(page, part, x, y, dx, dy);
        if (st != ROT_OK) {
            return st;
        }
    }

    bool shielded_any = false;
    if (run_fixed) {
        st = run_fused_fixed_and_paint(page, part, x, y, (int32_t)dx64, (int32_t)dy64, run_exact_paint, &shielded_any);
        if (st != ROT_OK) {
            return st;
        }
    } else if (run_exact_paint) {
        st = prepare_cell_scratch(page);
        cell_pass pass = {
            .page = page,
            .part = part,
            .x = x,
            .y = y,
            .dx = dx,
            .dy = dy,
            .page_bg = stationary ? 0U : rot_page_estimate_bg(page),
            .shielded = &shielded_any,
        };
        if (st == ROT_OK) {
            st = run_cell_rounds(&pass, look_at_changes, decide_on_changes);
        }
        if (st != ROT_OK) {
            return st;
        }
    }
    if (shielded_any) {
        *out_paint_fixed = page->refresh_fixed;
    } else {
        *out_paint_fixed = page->fixed_count > 0U ? page->fixed_cells : NULL;
    }
    return ROT_OK;
}

rot_status rot_page_distrust_frontier(rot_page *page, const rot_part_rec *part, int32_t x, int32_t y, int32_t dx,
                                      int32_t dy) {
    /* Clear corner-capped fade pixels at the advancing frontier so the sharper view wins across all edges. */
    int32_t w = (int32_t)page->width;
    int32_t h = (int32_t)page->height;
    int32_t cap = (w < h ? w : h) / 2;
    if (cap <= 0) {
        return ROT_OK;
    }

    if (dx == 0 && dy > 0 && y > part->max_y && dy < h) {
        int32_t y0 = part->last_y + (h + dy) / 2;
        int32_t y1 = part->last_y + h;
        if (y0 < y) {
            y0 = y;
        }
        if (y0 < y1) {
            rot_page_invalidate_ref_cache(page);
            rot_status st = rot_canvas_distrust(part->canvas, (rot_box){x, y0, x + cap, y1});
            if (st != ROT_OK) {
                return st;
            }
            return rot_canvas_distrust(part->canvas, (rot_box){x + w - cap, y0, x + w, y1});
        }
    } else if (dx == 0 && dy < 0 && y < part->min_y && -dy < h) {
        int32_t y0 = part->last_y;
        int32_t y1 = part->last_y + (h + dy) / 2;
        if (y1 > y + h) {
            y1 = y + h;
        }
        if (y0 < y1) {
            rot_page_invalidate_ref_cache(page);
            rot_status st = rot_canvas_distrust(part->canvas, (rot_box){x, y0, x + cap, y1});
            if (st != ROT_OK) {
                return st;
            }
            return rot_canvas_distrust(part->canvas, (rot_box){x + w - cap, y0, x + w, y1});
        }
    } else if (dy == 0 && dx > 0 && x > part->max_x && dx < w) {
        int32_t x0 = part->last_x + (w + dx) / 2;
        int32_t x1 = part->last_x + w;
        if (x0 < x) {
            x0 = x;
        }
        if (x0 < x1) {
            rot_page_invalidate_ref_cache(page);
            rot_status st = rot_canvas_distrust(part->canvas, (rot_box){x0, y, x1, y + cap});
            if (st != ROT_OK) {
                return st;
            }
            return rot_canvas_distrust(part->canvas, (rot_box){x0, y + h - cap, x1, y + h});
        }
    } else if (dy == 0 && dx < 0 && x < part->min_x && -dx < w) {
        int32_t x0 = part->last_x;
        int32_t x1 = part->last_x + (w + dx) / 2;
        if (x1 > x + w) {
            x1 = x + w;
        }
        if (x0 < x1) {
            rot_page_invalidate_ref_cache(page);
            rot_status st = rot_canvas_distrust(part->canvas, (rot_box){x0, y, x1, y + cap});
            if (st != ROT_OK) {
                return st;
            }
            return rot_canvas_distrust(part->canvas, (rot_box){x0, y + h - cap, x1, y + h});
        }
    }
    return ROT_OK;
}

static bool cell_has_only_low_qual(const rot_page *page, uint32_t cx, uint32_t cy, bool *out_any_one) {
    uint32_t x0 = cx * ROT_FIXED_CELL;
    uint32_t y0 = cy * ROT_FIXED_CELL;
    uint32_t x1 = x0 + ROT_FIXED_CELL < page->width ? x0 + ROT_FIXED_CELL : page->width;
    uint32_t y1 = y0 + ROT_FIXED_CELL < page->height ? y0 + ROT_FIXED_CELL : page->height;
    bool any_one = false;

    for (uint32_t py = y0; py < y1; ++py) {
        const uint8_t *pq = page->ref_qual + (size_t)py * page->width;
        for (uint32_t px = x0; px < x1; ++px) {
            if (pq[px] >= 2U) {
                return false;
            }
            if (pq[px] == 1U) {
                any_one = true;
            }
        }
    }
    *out_any_one = any_one;
    return any_one;
}

rot_status rot_page_refresh_frontier_fixed(rot_page *page, rot_part_rec *part, const rot_frame *frame, int32_t x,
                                           int32_t y, int32_t dx, int32_t dy, bool ref_valid) {
    if (page->fixed_count == 0U) {
        return ROT_OK;
    }
    bool ext_bottom = dy > 0 && y > part->max_y;
    bool ext_top = dy < 0 && y < part->min_y;
    bool ext_right = dx > 0 && x > part->max_x;
    bool ext_left = dx < 0 && x < part->min_x;
    if (!ext_bottom && !ext_top && !ext_right && !ext_left) {
        return ROT_OK;
    }
    if (!ref_valid) {
        rot_status st = rot_page_read_ref(page, part->canvas, x, y);
        if (st != ROT_OK) {
            return st;
        }
    }

    memset(page->refresh_fixed, 1, page->cell_count);
    uint32_t count = 0U;
    for (uint32_t cy = 0; cy < page->cells_h; ++cy) {
        for (uint32_t cx = 0; cx < page->cells_w; ++cx) {
            size_t idx = (size_t)cy * page->cells_w + cx;
            if (page->fixed_cells[idx] == 0U) {
                continue;
            }
            bool in_zone = (ext_bottom && cy >= page->cells_h / 2U) || (ext_top && cy < page->cells_h / 2U) ||
                           (ext_right && cx >= page->cells_w / 2U) || (ext_left && cx < page->cells_w / 2U);
            bool any_one = false;
            if (in_zone && cell_has_only_low_qual(page, cx, cy, &any_one)) {
                page->refresh_fixed[idx] = 0U;
                count++;
            }
        }
    }
    if (count == 0U) {
        return ROT_OK;
    }

    rot_view_quality q2 = {
        .row = page->qual_two_row,
        .column = page->qual_two_col,
        .fixed = page->refresh_fixed,
    };
    rot_page_invalidate_ref_cache(page);
    rot_status st = rot_canvas_paint(part->canvas, frame, x, y, &q2);
    if (st != ROT_OK) {
        return st;
    }
    for (uint32_t cy = 0; cy < page->cells_h; ++cy) {
        for (uint32_t cx = 0; cx < page->cells_w; ++cx) {
            size_t idx = (size_t)cy * page->cells_w + cx;
            if (page->refresh_fixed[idx] != 0U) {
                continue;
            }
            int32_t x0 = x + (int32_t)(cx * ROT_FIXED_CELL);
            int32_t y0 = y + (int32_t)(cy * ROT_FIXED_CELL);
            int32_t x1 =
                x + (int32_t)((cx + 1U) * ROT_FIXED_CELL < page->width ? (cx + 1U) * ROT_FIXED_CELL : page->width);
            int32_t y1 =
                y + (int32_t)((cy + 1U) * ROT_FIXED_CELL < page->height ? (cy + 1U) * ROT_FIXED_CELL : page->height);
            st = rot_canvas_distrust(part->canvas, (rot_box){x0, y0, x1, y1});
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    return ROT_OK;
}
