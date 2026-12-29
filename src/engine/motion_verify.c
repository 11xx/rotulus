#include "engine/motion_internal.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>

static const double ROT_CORR_THR = 0.60;
static const float ROT_HUBER_DELTA = 32.0f;
static const double ROT_NO_TEXTURE = -8.0; /* below every correlation */

enum {
    ROT_MOTION_SUBPIX_POOL = 96,
};

typedef struct rot_block_sums {
    uint32_t cnt;
    uint32_t sa;
    uint32_t sb;
    uint32_t saa;
    uint32_t sbb;
    uint32_t sab;
} rot_block_sums;

typedef struct rot_grid {
    uint32_t nx;
    uint32_t ny;
    uint32_t sx;
    uint32_t sy;
} rot_grid;

typedef struct rot_lk_acc {
    double hxx;
    double hxy;
    double hyy;
    double rx;
    double ry;
    double loss;
    uint32_t used;
} rot_lk_acc;

static uint32_t min_blocks_for_grid(uint32_t nx, uint32_t ny) {
    uint32_t total = nx * ny;
    if (total == 0u) {
        return 1u;
    }
    if (total >= 16u) {
        return 8u;
    }
    uint32_t need = total / 2u;
    if (need < 4u) {
        need = 4u;
    }
    return need <= total ? need : total;
}

static uint32_t min_coarse_blocks(rot_grid g, uint32_t step) {
    uint32_t eff_nx = (g.nx + step - 1u) / step;
    uint32_t eff_ny = (g.ny + step - 1u) / step;
    uint64_t total = (uint64_t)eff_nx * eff_ny;
    if (total == 0u) {
        return 1u;
    }
    return total < 3u ? (uint32_t)total : 3u;
}

static uint32_t grid_stride_for_cap(uint32_t nx, uint32_t ny, uint32_t cap) {
    uint32_t step = 1u;
    uint32_t max_step = nx > ny ? nx : ny;
    while (step < max_step) {
        uint32_t cx = (nx + step - 1u) / step;
        uint32_t cy = (ny + step - 1u) / step;
        if ((uint64_t)cx * cy <= cap) {
            break;
        }
        step++;
    }
    return step;
}

static inline bool eval_block_stats(rot_block_sums s, int64_t var_floor, double *out_corr) {
    int64_t n = (int64_t)s.cnt;
    int64_t va = n * (int64_t)s.saa - (int64_t)s.sa * (int64_t)s.sa;
    int64_t vb = n * (int64_t)s.sbb - (int64_t)s.sb * (int64_t)s.sb;
    int64_t vmax = va > vb ? va : vb;
    if (vmax <= var_floor * n * n) {
        return false;
    }
    int64_t cov = n * (int64_t)s.sab - (int64_t)s.sa * (int64_t)s.sb;
    int64_t denom = va + vb;
    *out_corr = denom > 0 ? (2.0 * (double)cov) / (double)denom : 0.0;
    return true;
}

static inline rot_block_sums sum_block_int_inline(const uint8_t *restrict ap, const uint8_t *restrict bp,
                                                  uint32_t stride, uint32_t bsz) {
    uint32_t sa = 0;
    uint32_t sb = 0;
    uint32_t saa = 0;
    uint32_t sbb = 0;
    uint32_t sab = 0;
    for (uint32_t j = 0; j < bsz; j++) {
        const uint8_t *ra = ap + (size_t)j * stride;
        const uint8_t *rb = bp + (size_t)j * stride;
        for (uint32_t i = 0; i < bsz; i++) {
            uint32_t va = ra[i];
            uint32_t vb = rb[i];
            sa += va;
            sb += vb;
            saa += va * va;
            sbb += vb * vb;
            sab += va * vb;
        }
    }
    return (rot_block_sums){.cnt = bsz * bsz, .sa = sa, .sb = sb, .saa = saa, .sbb = sbb, .sab = sab};
}

static rot_block_sums sum_block_masked(const uint8_t *pa, const uint8_t *ma, const uint8_t *pb, const uint8_t *mb,
                                       uint32_t pw, uint32_t x_a, uint32_t y_a, uint32_t x_b, uint32_t y_b,
                                       uint32_t bsz, bool is_frac, int32_t pad_x, int32_t pad_y, uint16_t w00,
                                       uint16_t w01, uint16_t w10, uint16_t w11) {
    rot_block_sums s = {0};
    for (uint32_t j = 0; j < bsz; j++) {
        size_t oa = (size_t)(y_a + j) * pw + x_a;
        size_t ob = (size_t)(y_b + j) * pw + x_b;
        for (uint32_t i = 0; i < bsz; i++) {
            if (mb != NULL && mb[ob + i] != 0u) {
                continue;
            }
            if (ma != NULL) {
                uint8_t m = ma[oa + i];
                if (pad_x != 0) {
                    m |= ma[oa + i + 1u];
                }
                if (pad_y != 0) {
                    m |= ma[oa + pw + i];
                }
                if (pad_x != 0 && pad_y != 0) {
                    m |= ma[oa + pw + i + 1u];
                }
                if (m != 0u) {
                    continue;
                }
            }
            uint32_t va = !is_frac ? (uint32_t)pa[oa + i]
                                   : (((uint32_t)w00 * pa[oa + i] + (uint32_t)w01 * pa[oa + i + 1u] +
                                       (uint32_t)w10 * pa[oa + pw + i] + (uint32_t)w11 * pa[oa + pw + i + 1u] + 128u) >>
                                      8u);
            uint32_t vb = pb[ob + i];
            s.sa += va;
            s.sb += vb;
            s.saa += va * va;
            s.sbb += vb * vb;
            s.sab += va * vb;
            s.cnt++;
        }
    }
    return s;
}

static bool compute_overlap_grid(uint32_t pw, uint32_t ph, uint32_t bsz, int32_t dx, int32_t dy, int32_t pad_x,
                                 int32_t pad_y, uint32_t min_w, uint32_t min_h, rot_grid *out) {
    int32_t bx0 = dx < 0 ? -dx : 0;
    int32_t by0 = dy < 0 ? -dy : 0;
    int32_t bx1 = (int32_t)pw - (dx > 0 ? dx : 0) - pad_x;
    int32_t by1 = (int32_t)ph - (dy > 0 ? dy : 0) - pad_y;
    if (bx1 - bx0 < (int32_t)min_w || by1 - by0 < (int32_t)min_h) {
        return false;
    }
    uint32_t ov_w = (uint32_t)(bx1 - bx0);
    uint32_t ov_h = (uint32_t)(by1 - by0);
    uint32_t nx = ov_w / bsz;
    uint32_t ny = ov_h / bsz;
    if (nx == 0 || ny == 0) {
        return false;
    }
    *out = (rot_grid){
        .nx = nx,
        .ny = ny,
        .sx = (uint32_t)bx0 + (ov_w - nx * bsz) / 2u,
        .sy = (uint32_t)by0 + (ov_h - ny * bsz) / 2u,
    };
    return true;
}

ROT_MOTION_HOT static double score_coarse_nomask(const uint8_t *restrict pa, const uint8_t *restrict pb, uint32_t pw,
                                                 rot_grid g, uint32_t bsz, int32_t dx, int32_t dy, uint32_t step) {
    int64_t vfloor = bsz >= 12u ? 36 : 9;
    uint32_t textured = 0;
    double corr_sum = 0.0;
    for (uint32_t by = 0; by < g.ny; by += step) {
        uint32_t y_b = g.sy + by * bsz;
        uint32_t y_a = (uint32_t)((int32_t)y_b + dy);
        for (uint32_t bx = 0; bx < g.nx; bx += step) {
            uint32_t x_b = g.sx + bx * bsz;
            uint32_t x_a = (uint32_t)((int32_t)x_b + dx);
            rot_block_sums s = sum_block_int_inline(pa + (size_t)y_a * pw + x_a, pb + (size_t)y_b * pw + x_b, pw, bsz);
            double c = 0.0;
            if (eval_block_stats(s, vfloor, &c)) {
                textured++;
                if (c > 0.0) {
                    corr_sum += c;
                }
            }
        }
    }
    return textured < min_coarse_blocks(g, step) ? -1.0 : corr_sum / (double)(textured + 3u);
}

ROT_MOTION_HOT static double score_coarse_masked(const uint8_t *restrict pa, const uint8_t *restrict ma,
                                                 const uint8_t *restrict pb, const uint8_t *restrict mb, uint32_t pw,
                                                 rot_grid g, uint32_t bsz, int32_t dx, int32_t dy, uint32_t step) {
    int64_t vfloor = bsz >= 12u ? 36 : 9;
    uint32_t textured = 0;
    double corr_sum = 0.0;
    for (uint32_t by = 0; by < g.ny; by += step) {
        uint32_t y_b = g.sy + by * bsz;
        uint32_t y_a = (uint32_t)((int32_t)y_b + dy);
        for (uint32_t bx = 0; bx < g.nx; bx += step) {
            uint32_t x_b = g.sx + bx * bsz;
            uint32_t x_a = (uint32_t)((int32_t)x_b + dx);
            rot_block_sums s = {0};
            if (rot_motion_rect_mask_clear(ma, pw, x_a, y_a, bsz, bsz) &&
                rot_motion_rect_mask_clear(mb, pw, x_b, y_b, bsz, bsz)) {
                s = sum_block_int_inline(pa + (size_t)y_a * pw + x_a, pb + (size_t)y_b * pw + x_b, pw, bsz);
            } else {
                s = sum_block_masked(pa, ma, pb, mb, pw, x_a, y_a, x_b, y_b, bsz, false, 0, 0, 0, 0, 0, 0);
                if (s.cnt * 2u < bsz * bsz) {
                    continue;
                }
            }
            double c = 0.0;
            if (eval_block_stats(s, vfloor, &c)) {
                textured++;
                if (c > 0.0) {
                    corr_sum += c;
                }
            }
        }
    }
    return textured < min_coarse_blocks(g, step) ? -1.0 : corr_sum / (double)(textured + 3u);
}

double rot_motion_score_coarse(const uint8_t *pa, const uint8_t *ma, const uint8_t *pb, const uint8_t *mb, uint32_t pw,
                               uint32_t ph, uint32_t bsz, int32_t dx, int32_t dy, uint32_t max_blocks) {
    rot_grid g = {0};
    if (!compute_overlap_grid(pw, ph, bsz, dx, dy, 0, 0, bsz, bsz, &g)) {
        return -1.0;
    }
    uint32_t step = grid_stride_for_cap(g.nx, g.ny, max_blocks);
    if (ma == NULL && mb == NULL) {
        return score_coarse_nomask(pa, pb, pw, g, bsz, dx, dy, step);
    }
    return score_coarse_masked(pa, ma, pb, mb, pw, g, bsz, dx, dy, step);
}

static inline rot_block_sums sum_boxed_block_nomask(const uint8_t *restrict pa, const uint8_t *restrict pb, uint32_t pw,
                                                    uint32_t x_a, uint32_t y_a, uint32_t x_b, uint32_t y_b,
                                                    uint32_t box) {
    if (box == 1u) {
        return sum_block_int_inline(pa + (size_t)y_a * pw + x_a, pb + (size_t)y_b * pw + x_b, pw, ROT_MOTION_BLOCK);
    }
    rot_block_sums s = {0};
    if (box == 2u) {
        for (uint32_t j = 0; j < 12u; j++) {
            const uint8_t *a0 = pa + (size_t)(y_a + j * 2u) * pw + x_a;
            const uint8_t *a1 = a0 + pw;
            const uint8_t *b0 = pb + (size_t)(y_b + j * 2u) * pw + x_b;
            const uint8_t *b1 = b0 + pw;
            for (uint32_t i = 0; i < 12u; i++) {
                uint32_t va = ((uint32_t)a0[i * 2u] + a0[i * 2u + 1u] + a1[i * 2u] + a1[i * 2u + 1u]) >> 2u;
                uint32_t vb = ((uint32_t)b0[i * 2u] + b0[i * 2u + 1u] + b1[i * 2u] + b1[i * 2u + 1u]) >> 2u;
                s.sa += va;
                s.sb += vb;
                s.saa += va * va;
                s.sbb += vb * vb;
                s.sab += va * vb;
            }
        }
        s.cnt = 144u;
        return s;
    }
    for (uint32_t j = 0; j < 6u; j++) {
        const uint8_t *a0 = pa + (size_t)(y_a + j * 4u) * pw + x_a;
        const uint8_t *b0 = pb + (size_t)(y_b + j * 4u) * pw + x_b;
        for (uint32_t i = 0; i < 6u; i++) {
            uint32_t va = 0;
            uint32_t vb = 0;
            for (uint32_t qy = 0; qy < 4u; qy++) {
                const uint8_t *ar = a0 + (size_t)qy * pw + i * 4u;
                const uint8_t *br = b0 + (size_t)qy * pw + i * 4u;
                va += (uint32_t)ar[0] + ar[1] + ar[2] + ar[3];
                vb += (uint32_t)br[0] + br[1] + br[2] + br[3];
            }
            va >>= 4u;
            vb >>= 4u;
            s.sa += va;
            s.sb += vb;
            s.saa += va * va;
            s.sbb += vb * vb;
            s.sab += va * vb;
        }
    }
    s.cnt = 36u;
    return s;
}

static rot_block_sums sum_boxed_block_masked(const uint8_t *pa, const uint8_t *a_mask, const uint8_t *pb,
                                             const uint8_t *b_mask, uint32_t pw, uint32_t x_a, uint32_t y_a,
                                             uint32_t x_b, uint32_t y_b, uint32_t box) {
    uint32_t sub = ROT_MOTION_BLOCK / box;
    uint32_t area = box * box;
    rot_block_sums s = {0};
    for (uint32_t j = 0; j < sub; j++) {
        for (uint32_t i = 0; i < sub; i++) {
            uint32_t va = 0;
            uint32_t vb = 0;
            bool ok = true;
            for (uint32_t qy = 0; qy < box && ok; qy++) {
                size_t oa = (size_t)(y_a + j * box + qy) * pw + x_a + i * box;
                size_t ob = (size_t)(y_b + j * box + qy) * pw + x_b + i * box;
                for (uint32_t qx = 0; qx < box; qx++) {
                    if ((a_mask != NULL && a_mask[oa + qx] != 0u) || (b_mask != NULL && b_mask[ob + qx] != 0u)) {
                        ok = false;
                        break;
                    }
                    va += pa[oa + qx];
                    vb += pb[ob + qx];
                }
            }
            if (!ok) {
                continue;
            }
            va /= area;
            vb /= area;
            s.sa += va;
            s.sb += vb;
            s.saa += va * va;
            s.sbb += vb * vb;
            s.sab += va * vb;
            s.cnt++;
        }
    }
    return s;
}

ROT_MOTION_HOT static double score_boxed_nomask(const uint8_t *restrict pa, const uint8_t *restrict pb, uint32_t pw,
                                                rot_grid g, int32_t dx, int32_t dy, uint32_t box, uint32_t step) {
    uint32_t textured = 0;
    double corr_sum = 0.0;
    int64_t vfloor = box > 1u ? 36 : ROT_MOTION_VAR_FLOOR;

    for (uint32_t by = 0; by < g.ny; by += step) {
        uint32_t y_b = g.sy + by * ROT_MOTION_BLOCK;
        uint32_t y_a = (uint32_t)((int32_t)y_b + dy);
        for (uint32_t bx = 0; bx < g.nx; bx += step) {
            uint32_t x_b = g.sx + bx * ROT_MOTION_BLOCK;
            uint32_t x_a = (uint32_t)((int32_t)x_b + dx);
            rot_block_sums s = sum_boxed_block_nomask(pa, pb, pw, x_a, y_a, x_b, y_b, box);
            double c = 0.0;
            if (eval_block_stats(s, vfloor, &c)) {
                textured++;
                if (c > 0.0) {
                    corr_sum += c;
                }
            }
        }
    }
    return textured < min_coarse_blocks(g, step) ? -1.0 : corr_sum / (double)(textured + 3u);
}

ROT_MOTION_HOT static double score_boxed_masked(const uint8_t *restrict pa, const uint8_t *restrict a_mask,
                                                const uint8_t *restrict pb, const uint8_t *restrict b_mask, uint32_t pw,
                                                rot_grid g, int32_t dx, int32_t dy, uint32_t box, uint32_t step) {
    uint32_t sub = ROT_MOTION_BLOCK / box;
    uint32_t textured = 0;
    double corr_sum = 0.0;
    int64_t vfloor = box > 1u ? 36 : ROT_MOTION_VAR_FLOOR;

    for (uint32_t by = 0; by < g.ny; by += step) {
        uint32_t y_b = g.sy + by * ROT_MOTION_BLOCK;
        uint32_t y_a = (uint32_t)((int32_t)y_b + dy);
        for (uint32_t bx = 0; bx < g.nx; bx += step) {
            uint32_t x_b = g.sx + bx * ROT_MOTION_BLOCK;
            uint32_t x_a = (uint32_t)((int32_t)x_b + dx);
            rot_block_sums s = {0};
            if (rot_motion_block24_mask_clear(a_mask, pw, x_a, y_a) &&
                rot_motion_block24_mask_clear(b_mask, pw, x_b, y_b)) {
                s = sum_boxed_block_nomask(pa, pb, pw, x_a, y_a, x_b, y_b, box);
            } else {
                s = sum_boxed_block_masked(pa, a_mask, pb, b_mask, pw, x_a, y_a, x_b, y_b, box);
                if (s.cnt * 2u < sub * sub) {
                    continue;
                }
            }
            double c = 0.0;
            if (eval_block_stats(s, vfloor, &c)) {
                textured++;
                if (c > 0.0) {
                    corr_sum += c;
                }
            }
        }
    }
    return textured < min_coarse_blocks(g, step) ? -1.0 : corr_sum / (double)(textured + 3u);
}

static double score_full_boxed(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b, const uint8_t *b_mask,
                               int32_t dx, int32_t dy, uint32_t box, uint32_t target_blocks) {
    rot_grid g = {0};
    if (!compute_overlap_grid(a->width, a->height, ROT_MOTION_BLOCK, dx, dy, 0, 0, ROT_MOTION_BLOCK, ROT_MOTION_BLOCK,
                              &g)) {
        return -1.0;
    }
    uint32_t step = grid_stride_for_cap(g.nx, g.ny, target_blocks);
    if (a_mask == NULL && b_mask == NULL) {
        return score_boxed_nomask(a->luma, b->luma, a->width, g, dx, dy, box, step);
    }
    return score_boxed_masked(a->luma, a_mask, b->luma, b_mask, a->width, g, dx, dy, box, step);
}

/* Places to score, each of which is a part. */
typedef struct place_job {
    const rot_plane *a;
    const uint8_t *a_mask;
    const rot_plane *b;
    const uint8_t *b_mask;
    uint32_t box;
    uint32_t blocks;
    uint32_t count;
    int32_t x[ROT_MOTION_PLACES];
    int32_t y[ROT_MOTION_PLACES];
    double score[ROT_MOTION_PLACES];
} place_job;

static void score_place(void *context, uint32_t part) {
    place_job *job = context;
    job->score[part] =
        score_full_boxed(job->a, job->a_mask, job->b, job->b_mask, job->x[part], job->y[part], job->box, job->blocks);
}

static void add_place(place_job *job, int32_t x, int32_t y) {
    assert(job->count < ROT_MOTION_PLACES);
    job->x[job->count] = x;
    job->y[job->count] = y;
    job->count++;
}

void rot_motion_refine_int(const rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                           const uint8_t *b_mask, int32_t start_x, int32_t start_y, uint32_t start_step,
                           int32_t *out_dx, int32_t *out_dy) {
    int32_t max_dx = (int32_t)w->width - (int32_t)w->min_ov_w;
    int32_t max_dy = (int32_t)w->height - (int32_t)w->min_ov_h;
    int32_t cx = rot_motion_clamp_i32(start_x, -max_dx, max_dx);
    int32_t cy = rot_motion_clamp_i32(start_y, -max_dy, max_dy);

    for (uint32_t step = start_step; step >= 1u; step >>= 1u) {
        int32_t rad = step == start_step ? 2 : 1;
        uint32_t box = step >= 4u ? 4u : (step == 2u ? 2u : 1u);
        uint32_t nblk = step == 1u ? 40u : 32u;
        place_job job = {.a = a, .a_mask = a_mask, .b = b, .b_mask = b_mask, .box = box, .blocks = nblk};
        add_place(&job, cx, cy);
        for (int32_t ey = -rad; ey <= rad; ey++) {
            int32_t ny = cy + ey * (int32_t)step;
            for (int32_t ex = -rad; ex <= rad; ex++) {
                int32_t nx = cx + ex * (int32_t)step;
                bool inside = ny >= -max_dy && ny <= max_dy && nx >= -max_dx && nx <= max_dx;
                if (inside && (ex != 0 || ey != 0)) {
                    add_place(&job, nx, ny);
                }
            }
        }
        rot_crew_run(job.count, score_place, &job);
        int32_t best_x = cx;
        int32_t best_y = cy;
        double best_s = -1.0;
        for (uint32_t i = 0; i < job.count; i++) {
            if (job.score[i] >= 0.0 && job.score[i] > best_s) {
                best_s = job.score[i];
                best_x = job.x[i];
                best_y = job.y[i];
            }
        }
        cx = best_x;
        cy = best_y;
        if (step == 1u) {
            break;
        }
    }
    *out_dx = cx;
    *out_dy = cy;
}

static rot_motion_eval finish_eval(double x, double y, uint32_t textured, uint32_t agreed, double corr_sum,
                                   uint32_t eff_nx, uint32_t eff_ny) {
    rot_motion_eval res = {.x = x, .y = y};
    if (textured < min_blocks_for_grid(eff_nx, eff_ny)) {
        return res;
    }
    res.blocks = textured;
    res.agreed = agreed;
    res.agreement = (double)agreed / (double)textured;
    res.mean_corr = corr_sum / (double)textured;
    res.rank_score = ((double)agreed / (double)(textured + 2u)) + 0.50 * res.mean_corr;
    return res;
}

static inline rot_block_sums sum_block_frac_inline(const uint8_t *restrict ap, const uint8_t *restrict bp, uint32_t pw,
                                                   uint16_t w00, uint16_t w01, uint16_t w10, uint16_t w11) {
    uint32_t sa = 0;
    uint32_t sb = 0;
    uint32_t saa = 0;
    uint32_t sbb = 0;
    uint32_t sab = 0;
    for (uint32_t j = 0; j < ROT_MOTION_BLOCK; j++) {
        const uint8_t *ra0 = ap + (size_t)j * pw;
        const uint8_t *ra1 = ra0 + pw;
        const uint8_t *rb = bp + (size_t)j * pw;
        for (uint32_t i = 0; i < ROT_MOTION_BLOCK; i++) {
            uint32_t va = ((uint32_t)w00 * ra0[i] + (uint32_t)w01 * ra0[i + 1u] + (uint32_t)w10 * ra1[i] +
                           (uint32_t)w11 * ra1[i + 1u] + 128u) >>
                          8u;
            uint32_t vb = rb[i];
            sa += va;
            sb += vb;
            saa += va * va;
            sbb += vb * vb;
            sab += va * vb;
        }
    }
    return (rot_block_sums){
        .cnt = ROT_MOTION_BLOCK * ROT_MOTION_BLOCK,
        .sa = sa,
        .sb = sb,
        .saa = saa,
        .sbb = sbb,
        .sab = sab,
    };
}

/* A grid of blocks whose correlations are found side by side. A block without texture gets ROT_NO_TEXTURE. */
typedef struct eval_job {
    const uint8_t *pa;
    const uint8_t *a_mask;
    const uint8_t *pb;
    const uint8_t *b_mask;
    uint32_t pw;
    rot_grid g;
    int32_t ix;
    int32_t iy;
    bool is_frac;
    /* 8-bit bilinear weights summing to 256 keep interpolation inside uint16_t SIMD lanes. */
    uint16_t w00;
    uint16_t w01;
    uint16_t w10;
    uint16_t w11;
    uint32_t step;
    uint32_t across; /* blocks of a row that count */
    uint32_t first; /* the row that is done first, as those that count go */
    uint32_t rows;
    uint32_t parts;
    double *corr;
} eval_job;

static inline void correlate_block(const eval_job *job, uint32_t x_a, uint32_t y_a, uint32_t x_b, uint32_t y_b,
                                   bool masked, bool is_frac, double *out) {
    const uint32_t pw = job->pw;
    const uint8_t *ap = job->pa + (size_t)y_a * pw + x_a;
    const uint8_t *bp = job->pb + (size_t)y_b * pw + x_b;
    const uint32_t pad = is_frac ? 1u : 0u;
    rot_block_sums s = {0};
    if (!masked ||
        (rot_motion_rect_mask_clear(job->a_mask, pw, x_a, y_a, ROT_MOTION_BLOCK + pad, ROT_MOTION_BLOCK + pad) &&
         rot_motion_block24_mask_clear(job->b_mask, pw, x_b, y_b))) {
        s = !is_frac ? sum_block_int_inline(ap, bp, pw, ROT_MOTION_BLOCK)
                     : sum_block_frac_inline(ap, bp, pw, job->w00, job->w01, job->w10, job->w11);
    } else {
        s = sum_block_masked(job->pa, job->a_mask, job->pb, job->b_mask, pw, x_a, y_a, x_b, y_b, ROT_MOTION_BLOCK,
                             is_frac, (int32_t)pad, (int32_t)pad, job->w00, job->w01, job->w10, job->w11);
        if (s.cnt * 2u < ROT_MOTION_BLOCK * ROT_MOTION_BLOCK) {
            *out = ROT_NO_TEXTURE;
            return;
        }
    }
    if (!eval_block_stats(s, ROT_MOTION_VAR_FLOOR, out)) {
        *out = ROT_NO_TEXTURE;
    }
}

ROT_MOTION_HOT static void correlate_row(const eval_job *job, uint32_t row, double *restrict corr) {
    uint32_t y_b = job->g.sy + row * job->step * ROT_MOTION_BLOCK;
    uint32_t y_a = (uint32_t)((int32_t)y_b + job->iy);
    bool masked = job->a_mask != NULL || job->b_mask != NULL;
    for (uint32_t i = 0; i < job->across; i++) {
        uint32_t x_b = job->g.sx + i * job->step * ROT_MOTION_BLOCK;
        uint32_t x_a = (uint32_t)((int32_t)x_b + job->ix);
        if (job->is_frac) {
            correlate_block(job, x_a, y_a, x_b, y_b, masked, true, &corr[i]);
        } else {
            correlate_block(job, x_a, y_a, x_b, y_b, masked, false, &corr[i]);
        }
    }
}

static void correlate_rows(void *context, uint32_t part) {
    const eval_job *job = context;
    uint32_t end = rot_crew_share(job->rows, job->parts, part + 1u);
    for (uint32_t r = rot_crew_share(job->rows, job->parts, part); r < end; r++) {
        correlate_row(job, job->first + r, job->corr + (size_t)r * job->across);
    }
}

/* Adds the correlations up block by block, so the sum does not depend on who found them. */
static rot_motion_eval eval_grid(eval_job *job, double x, double y) {
    double corr[ROT_MOTION_EVAL_BLOCKS];
    uint32_t down = (job->g.ny + job->step - 1u) / job->step;
    uint32_t textured = 0;
    uint32_t agreed = 0;
    double corr_sum = 0.0;
    job->across = (job->g.nx + job->step - 1u) / job->step;
    job->corr = corr;
    uint32_t most = ROT_MOTION_EVAL_BLOCKS / job->across;
    for (job->first = 0; job->first < down; job->first += job->rows) {
        job->rows = down - job->first < most ? down - job->first : most;
        job->parts =
            rot_crew_parts((uint64_t)job->rows * job->across * ROT_MOTION_BLOCK * ROT_MOTION_BLOCK * 4u, job->rows);
        rot_crew_run(job->parts, correlate_rows, job);
        for (size_t i = 0; i < (size_t)job->rows * job->across; i++) {
            if (corr[i] == ROT_NO_TEXTURE) {
                continue;
            }
            textured++;
            if (corr[i] >= ROT_CORR_THR) {
                agreed++;
            }
            if (corr[i] > 0.0) {
                corr_sum += corr[i];
            }
        }
    }
    return finish_eval(x, y, textured, agreed, corr_sum, job->across, down);
}

rot_motion_eval rot_motion_eval_at(const rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask,
                                   const rot_plane *b, const uint8_t *b_mask, double x, double y) {
    rot_motion_eval empty = {.x = x, .y = y};
    uint32_t pw = w->width;
    uint32_t ph = w->height;
    if (!isfinite(x) || !isfinite(y) || !(fabs(x) <= (double)pw) || !(fabs(y) <= (double)ph)) {
        return empty;
    }

    int32_t ix = (int32_t)floor(x);
    int32_t iy = (int32_t)floor(y);
    double fx = x - (double)ix;
    double fy = y - (double)iy;
    bool is_frac = fx > 1e-4 || fy > 1e-4;
    int32_t pad_x = is_frac ? 1 : 0;
    int32_t pad_y = is_frac ? 1 : 0;
    rot_grid g = {0};
    if (!compute_overlap_grid(pw, ph, ROT_MOTION_BLOCK, ix, iy, pad_x, pad_y, w->min_ov_w, w->min_ov_h, &g)) {
        return empty;
    }

    uint32_t step = (uint64_t)g.nx * g.ny > 2048u ? 3u : ((uint64_t)g.nx * g.ny > 1024u ? 2u : 1u);
    uint32_t wx = (uint32_t)llround(fx * 256.0);
    uint32_t wy = (uint32_t)llround(fy * 256.0);
    uint16_t w01 = (uint16_t)((wx * (256u - wy)) >> 8u);
    uint16_t w10 = (uint16_t)(((256u - wx) * wy) >> 8u);
    uint16_t w11 = (uint16_t)((wx * wy) >> 8u);
    uint16_t w00 = (uint16_t)(256u - w01 - w10 - w11);

    eval_job job = {
        .pa = a->luma,
        .a_mask = a_mask,
        .pb = b->luma,
        .b_mask = b_mask,
        .pw = pw,
        .g = g,
        .ix = ix,
        .iy = iy,
        .is_frac = is_frac,
        .w00 = w00,
        .w01 = w01,
        .w10 = w10,
        .w11 = w11,
        .step = step,
    };
    return eval_grid(&job, x, y);
}

ROT_MOTION_HOT static uint32_t scan_subpix_pool(const uint8_t *restrict pa, const uint8_t *restrict a_mask,
                                                const uint8_t *restrict pb, const uint8_t *restrict b_mask, uint32_t pw,
                                                rot_grid g, int32_t dx0, int32_t dy0, uint32_t step, int32_t *pool_bx,
                                                int32_t *pool_by, uint32_t pool_cap) {
    uint32_t found = 0;
    for (uint32_t by = 0; by < g.ny && found < pool_cap; by += step) {
        uint32_t y_b = g.sy + by * ROT_MOTION_BLOCK;
        uint32_t y_a = (uint32_t)((int32_t)y_b + dy0);
        for (uint32_t bx = 0; bx < g.nx && found < pool_cap; bx += step) {
            uint32_t x_b = g.sx + bx * ROT_MOTION_BLOCK;
            uint32_t x_a = (uint32_t)((int32_t)x_b + dx0);
            rot_block_sums s = {0};
            if (rot_motion_block24_mask_clear(a_mask, pw, x_a, y_a) &&
                rot_motion_block24_mask_clear(b_mask, pw, x_b, y_b)) {
                s = sum_block_int_inline(pa + (size_t)y_a * pw + x_a, pb + (size_t)y_b * pw + x_b, pw,
                                         ROT_MOTION_BLOCK);
            } else {
                s = sum_block_masked(pa, a_mask, pb, b_mask, pw, x_a, y_a, x_b, y_b, ROT_MOTION_BLOCK, false, 0, 0, 0,
                                     0, 0, 0);
                if (s.cnt * 2u < ROT_MOTION_BLOCK * ROT_MOTION_BLOCK) {
                    continue;
                }
            }
            double c = 0.0;
            if (eval_block_stats(s, ROT_MOTION_VAR_FLOOR, &c) && c >= 0.45) {
                pool_bx[found] = (int32_t)x_b;
                pool_by[found] = (int32_t)y_b;
                found++;
            }
        }
    }
    return found;
}

static uint32_t collect_subpix_blocks(const rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask,
                                      const rot_plane *b, const uint8_t *b_mask, int32_t dx0, int32_t dy0,
                                      int32_t *out_bx, int32_t *out_by, uint32_t cap) {
    rot_grid g = {0};
    if (!compute_overlap_grid(w->width, w->height, ROT_MOTION_BLOCK, dx0, dy0, 0, 0, w->min_ov_w, w->min_ov_h, &g)) {
        return 0;
    }
    uint32_t pool_cap = cap * 4u;
    if (pool_cap > ROT_MOTION_SUBPIX_POOL) {
        pool_cap = ROT_MOTION_SUBPIX_POOL;
    }
    int32_t pool_bx[ROT_MOTION_SUBPIX_POOL];
    int32_t pool_by[ROT_MOTION_SUBPIX_POOL];
    uint32_t step = grid_stride_for_cap(g.nx, g.ny, pool_cap);
    uint32_t found =
        scan_subpix_pool(a->luma, a_mask, b->luma, b_mask, w->width, g, dx0, dy0, step, pool_bx, pool_by, pool_cap);
    if (found < 4u && step > 1u) {
        found =
            scan_subpix_pool(a->luma, a_mask, b->luma, b_mask, w->width, g, dx0, dy0, 1u, pool_bx, pool_by, pool_cap);
    }
    if (found <= cap) {
        for (uint32_t i = 0; i < found; i++) {
            out_bx[i] = pool_bx[i];
            out_by[i] = pool_by[i];
        }
        return found;
    }
    for (uint32_t i = 0; i < cap; i++) {
        uint32_t idx = (i * found) / cap;
        out_bx[i] = pool_bx[idx];
        out_by[i] = pool_by[idx];
    }
    return cap;
}

static void catmull_weights(double t, float w[4]) {
    double t2 = t * t;
    double t3 = t2 * t;
    w[0] = (float)(-0.5 * t + t2 - 0.5 * t3);
    w[1] = (float)(1.0 - 2.5 * t2 + 1.5 * t3);
    w[2] = (float)(0.5 * t + 2.0 * t2 - 1.5 * t3);
    w[3] = (float)(-0.5 * t2 + 0.5 * t3);
}

static bool mask_stencil_clear(const uint8_t *mask, uint32_t pw, int32_t x, int32_t y, int32_t r0, int32_t r1) {
    if (mask == NULL) {
        return true;
    }
    for (int32_t dy = r0; dy <= r1; dy++) {
        const uint8_t *row = mask + (size_t)(y + dy) * pw;
        for (int32_t dx = r0; dx <= r1; dx++) {
            if (row[x + dx] != 0u) {
                return false;
            }
        }
    }
    return true;
}

ROT_MOTION_HOT static void lk_step_cubic_nomask(const uint8_t *restrict a_luma, const uint8_t *restrict b_luma,
                                                uint32_t pw, uint32_t ph, const int32_t *restrict bx_list,
                                                const int32_t *restrict by_list, uint32_t nblk, int32_t ix, int32_t iy,
                                                const float wx[4], const float wy[4], rot_lk_acc *acc) {
    float pw_buf[ROT_MOTION_BLOCK * ROT_MOTION_BLOCK];
    for (uint32_t k = 0; k < nblk; k++) {
        int32_t bx0 = bx_list[k];
        int32_t by0 = by_list[k];
        if (bx0 < 1 || bx0 + ROT_MOTION_BLOCK + 1 > (int32_t)pw || by0 < 1 ||
            by0 + ROT_MOTION_BLOCK + 1 > (int32_t)ph || bx0 + ix < 1 || bx0 + ix + ROT_MOTION_BLOCK + 2 > (int32_t)pw ||
            by0 + iy < 1 || by0 + iy + ROT_MOTION_BLOCK + 2 > (int32_t)ph) {
            continue;
        }
        float sum_e = 0.0f;
        for (int32_t j = 0; j < ROT_MOTION_BLOCK; j++) {
            int32_t ya = by0 + j + iy;
            int32_t yb = by0 + j;
            const uint8_t *r0 = a_luma + (size_t)(ya - 1) * pw + (size_t)(bx0 + ix - 1);
            const uint8_t *r1 = r0 + pw;
            const uint8_t *r2 = r1 + pw;
            const uint8_t *r3 = r2 + pw;
            const uint8_t *rb = b_luma + (size_t)yb * pw + (size_t)bx0;
            float *out = pw_buf + (size_t)j * ROT_MOTION_BLOCK;
            for (int32_t i = 0; i < ROT_MOTION_BLOCK; i++) {
                float v0 = wx[0] * r0[i] + wx[1] * r0[i + 1] + wx[2] * r0[i + 2] + wx[3] * r0[i + 3];
                float v1 = wx[0] * r1[i] + wx[1] * r1[i + 1] + wx[2] * r1[i + 2] + wx[3] * r1[i + 3];
                float v2 = wx[0] * r2[i] + wx[1] * r2[i + 1] + wx[2] * r2[i + 2] + wx[3] * r2[i + 3];
                float v3 = wx[0] * r3[i] + wx[1] * r3[i + 1] + wx[2] * r3[i + 2] + wx[3] * r3[i + 3];
                float val = wy[0] * v0 + wy[1] * v1 + wy[2] * v2 + wy[3] * v3;
                out[i] = val;
                sum_e += (float)rb[i] - val;
            }
        }
        float mean_e = sum_e * (1.0f / (float)(ROT_MOTION_BLOCK * ROT_MOTION_BLOCK));
        float b_hxx = 0.0f;
        float b_hxy = 0.0f;
        float b_hyy = 0.0f;
        float b_rx = 0.0f;
        float b_ry = 0.0f;
        float b_loss = 0.0f;
        for (int32_t j = 1; j < ROT_MOTION_BLOCK - 1; j++) {
            int32_t yb = by0 + j;
            const uint8_t *bu = b_luma + (size_t)(yb - 1) * pw + (size_t)bx0;
            const uint8_t *bm = b_luma + (size_t)yb * pw + (size_t)bx0;
            const uint8_t *bd = b_luma + (size_t)(yb + 1) * pw + (size_t)bx0;
            const float *pu = pw_buf + (size_t)(j - 1) * ROT_MOTION_BLOCK;
            const float *pm = pw_buf + (size_t)j * ROT_MOTION_BLOCK;
            const float *pd = pw_buf + (size_t)(j + 1) * ROT_MOTION_BLOCK;
            for (int32_t i = 1; i < ROT_MOTION_BLOCK - 1; i++) {
                float gx = 0.25f * ((pm[i + 1] - pm[i - 1]) + ((float)bm[i + 1] - (float)bm[i - 1]));
                float gy = 0.25f * ((pd[i] - pu[i]) + ((float)bd[i] - (float)bu[i]));
                float err = ((float)bm[i] - pm[i]) - mean_e;
                float ae = fabsf(err);
                float wt = ae <= ROT_HUBER_DELTA ? 1.0f : ROT_HUBER_DELTA / ae;
                b_hxx += wt * gx * gx;
                b_hxy += wt * gx * gy;
                b_hyy += wt * gy * gy;
                b_rx += wt * gx * err;
                b_ry += wt * gy * err;
                b_loss += wt * err * err;
            }
        }
        acc->hxx += (double)b_hxx;
        acc->hxy += (double)b_hxy;
        acc->hyy += (double)b_hyy;
        acc->rx += (double)b_rx;
        acc->ry += (double)b_ry;
        acc->loss += (double)b_loss;
        acc->used += (ROT_MOTION_BLOCK - 2u) * (ROT_MOTION_BLOCK - 2u);
    }
}

static void lk_block_general(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b, const uint8_t *b_mask,
                             int32_t bx0, int32_t by0, int32_t ix, int32_t iy, double fx, double fy, const float wx[4],
                             const float wy[4], bool cubic, rot_lk_acc *acc) {
    uint32_t pw = a->width;
    uint32_t ph = a->height;
    float bw00 = (float)((1.0 - fx) * (1.0 - fy));
    float bw01 = (float)(fx * (1.0 - fy));
    float bw10 = (float)((1.0 - fx) * fy);
    float bw11 = (float)(fx * fy);
    float pw_buf[ROT_MOTION_BLOCK * ROT_MOTION_BLOCK];
    uint8_t valid[ROT_MOTION_BLOCK * ROT_MOTION_BLOCK];
    double sum_e = 0.0;
    uint32_t cnt = 0;

    for (int32_t j = 0; j < ROT_MOTION_BLOCK; j++) {
        int32_t yb = by0 + j;
        int32_t ya = yb + iy;
        for (int32_t i = 0; i < ROT_MOTION_BLOCK; i++) {
            int32_t xb = bx0 + i;
            int32_t xa = xb + ix;
            size_t idx = (size_t)j * ROT_MOTION_BLOCK + (size_t)i;
            valid[idx] = 0u;
            if (xb < 1 || xb + 1 >= (int32_t)pw || yb < 1 || yb + 1 >= (int32_t)ph) {
                continue;
            }
            if (cubic) {
                if (xa < 1 || xa + 2 >= (int32_t)pw || ya < 1 || ya + 2 >= (int32_t)ph ||
                    !mask_stencil_clear(a_mask, pw, xa, ya, -1, 2) || !mask_stencil_clear(b_mask, pw, xb, yb, -1, 1)) {
                    continue;
                }
                float val = 0.0f;
                for (int32_t cy = 0; cy < 4; cy++) {
                    const uint8_t *ar = a->luma + (size_t)(ya + cy - 1) * pw + (size_t)(xa - 1);
                    val += wy[cy] * (wx[0] * ar[0] + wx[1] * ar[1] + wx[2] * ar[2] + wx[3] * ar[3]);
                }
                pw_buf[idx] = val;
            } else {
                if (xa < 0 || xa + 1 >= (int32_t)pw || ya < 0 || ya + 1 >= (int32_t)ph ||
                    !mask_stencil_clear(a_mask, pw, xa, ya, 0, 1) || !mask_stencil_clear(b_mask, pw, xb, yb, -1, 1)) {
                    continue;
                }
                const uint8_t *ar0 = a->luma + (size_t)ya * pw + (size_t)xa;
                const uint8_t *ar1 = ar0 + pw;
                pw_buf[idx] = bw00 * ar0[0] + bw01 * ar0[1] + bw10 * ar1[0] + bw11 * ar1[1];
            }
            valid[idx] = 1u;
            sum_e += (double)b->luma[(size_t)yb * pw + (size_t)xb] - (double)pw_buf[idx];
            cnt++;
        }
    }
    if (cnt < 32u) {
        return;
    }

    float mean_e = (float)(sum_e / (double)cnt);
    for (int32_t j = 1; j < ROT_MOTION_BLOCK - 1; j++) {
        int32_t yb = by0 + j;
        const uint8_t *bu = b->luma + (size_t)(yb - 1) * pw;
        const uint8_t *bm = b->luma + (size_t)yb * pw;
        const uint8_t *bd = b->luma + (size_t)(yb + 1) * pw;
        for (int32_t i = 1; i < ROT_MOTION_BLOCK - 1; i++) {
            size_t idx = (size_t)j * ROT_MOTION_BLOCK + (size_t)i;
            if ((valid[idx] & valid[idx - 1u] & valid[idx + 1u] & valid[idx - ROT_MOTION_BLOCK] &
                 valid[idx + ROT_MOTION_BLOCK]) == 0u) {
                continue;
            }
            int32_t xb = bx0 + i;
            float gx = 0.25f * ((pw_buf[idx + 1u] - pw_buf[idx - 1u]) + ((float)bm[xb + 1] - (float)bm[xb - 1]));
            float gy = 0.25f * ((pw_buf[idx + ROT_MOTION_BLOCK] - pw_buf[idx - ROT_MOTION_BLOCK]) +
                                ((float)bd[xb] - (float)bu[xb]));
            float err = ((float)bm[xb] - pw_buf[idx]) - mean_e;
            float ae = fabsf(err);
            float wt = ae <= ROT_HUBER_DELTA ? 1.0f : ROT_HUBER_DELTA / ae;
            acc->hxx += (double)(wt * gx * gx);
            acc->hxy += (double)(wt * gx * gy);
            acc->hyy += (double)(wt * gy * gy);
            acc->rx += (double)(wt * gx * err);
            acc->ry += (double)(wt * gy * err);
            acc->loss += (double)(wt * err * err);
            acc->used++;
        }
    }
}

static bool subpixel_step(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b, const uint8_t *b_mask,
                          const int32_t *bx_list, const int32_t *by_list, uint32_t nblk, double x, double y, bool cubic,
                          double *out_dfx, double *out_dfy, double *out_loss) {
    int32_t ix = (int32_t)floor(x);
    int32_t iy = (int32_t)floor(y);
    double fx = x - (double)ix;
    double fy = y - (double)iy;
    float wx[4];
    float wy[4];
    catmull_weights(fx, wx);
    catmull_weights(fy, wy);
    rot_lk_acc acc = {0};

    if (cubic && a_mask == NULL && b_mask == NULL) {
        lk_step_cubic_nomask(a->luma, b->luma, a->width, a->height, bx_list, by_list, nblk, ix, iy, wx, wy, &acc);
    } else if (cubic) {
        int32_t clean_bx[ROT_MOTION_SUBPIX_BLOCKS];
        int32_t clean_by[ROT_MOTION_SUBPIX_BLOCKS];
        uint32_t nclean = 0;
        uint32_t pw = a->width;
        uint32_t ph = a->height;
        for (uint32_t k = 0; k < nblk; k++) {
            int32_t bx0 = bx_list[k];
            int32_t by0 = by_list[k];
            bool in_bounds = bx0 >= 1 && bx0 + ROT_MOTION_BLOCK + 1 <= (int32_t)pw && by0 >= 1 &&
                             by0 + ROT_MOTION_BLOCK + 1 <= (int32_t)ph && bx0 + ix >= 1 &&
                             bx0 + ix + ROT_MOTION_BLOCK + 2 <= (int32_t)pw && by0 + iy >= 1 &&
                             by0 + iy + ROT_MOTION_BLOCK + 2 <= (int32_t)ph;
            if (in_bounds && nclean < ROT_MOTION_SUBPIX_BLOCKS &&
                rot_motion_rect_mask_clear(a_mask, pw, (uint32_t)(bx0 + ix - 1), (uint32_t)(by0 + iy - 1),
                                           ROT_MOTION_BLOCK + 3u, ROT_MOTION_BLOCK + 3u) &&
                rot_motion_rect_mask_clear(b_mask, pw, (uint32_t)(bx0 - 1), (uint32_t)(by0 - 1), ROT_MOTION_BLOCK + 2u,
                                           ROT_MOTION_BLOCK + 2u)) {
                clean_bx[nclean] = bx0;
                clean_by[nclean] = by0;
                nclean++;
            } else {
                lk_block_general(a, a_mask, b, b_mask, bx0, by0, ix, iy, fx, fy, wx, wy, true, &acc);
            }
        }
        if (nclean > 0) {
            lk_step_cubic_nomask(a->luma, b->luma, pw, ph, clean_bx, clean_by, nclean, ix, iy, wx, wy, &acc);
        }
    } else {
        for (uint32_t k = 0; k < nblk; k++) {
            lk_block_general(a, a_mask, b, b_mask, bx_list[k], by_list[k], ix, iy, fx, fy, wx, wy, false, &acc);
        }
    }
    if (acc.used < 64u) {
        return false;
    }
    *out_loss = acc.loss / (double)acc.used;
    double trace = acc.hxx + acc.hyy;
    if (trace <= 0.0) {
        return false;
    }
    double damp = fmax(1e-3 * trace, 1.0);
    acc.hxx += damp;
    acc.hyy += damp;
    double det = acc.hxx * acc.hyy - acc.hxy * acc.hxy;
    if (det <= 1e-6 * acc.hxx * acc.hyy) {
        return false;
    }
    *out_dfx = (acc.hyy * acc.rx - acc.hxy * acc.ry) / det;
    *out_dfy = (acc.hxx * acc.ry - acc.hxy * acc.rx) / det;
    return true;
}

rot_motion_eval rot_motion_refine_subpix(const rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask,
                                         const rot_plane *b, const uint8_t *b_mask, int32_t dx0, int32_t dy0,
                                         uint32_t iters) {
    int32_t agree_bx[ROT_MOTION_SUBPIX_BLOCKS];
    int32_t agree_by[ROT_MOTION_SUBPIX_BLOCKS];
    uint32_t nblk =
        collect_subpix_blocks(w, a, a_mask, b, b_mask, dx0, dy0, agree_bx, agree_by, ROT_MOTION_SUBPIX_BLOCKS);
    if (nblk == 0) {
        return rot_motion_eval_at(w, a, a_mask, b, b_mask, (double)dx0, (double)dy0);
    }

    double x = (double)dx0;
    double y = (double)dy0;
    double best_x = x;
    double best_y = y;
    double best_loss = 1e30;
    bool cubic = true;
    bool converged = false;

    for (uint32_t it = 0; it < iters; it++) {
        double dfx = 0.0;
        double dfy = 0.0;
        double loss = 0.0;
        bool ok = subpixel_step(a, a_mask, b, b_mask, agree_bx, agree_by, nblk, x, y, cubic, &dfx, &dfy, &loss);
        if (!ok && cubic) {
            cubic = false;
            ok = subpixel_step(a, a_mask, b, b_mask, agree_bx, agree_by, nblk, x, y, false, &dfx, &dfy, &loss);
        }
        if (!ok) {
            break;
        }
        if (loss < best_loss) {
            best_loss = loss;
            best_x = x;
            best_y = y;
        }
        double nx = rot_motion_clamp_d(x + dfx, (double)dx0 - 1.25, (double)dx0 + 1.25);
        double ny = rot_motion_clamp_d(y + dfy, (double)dy0 - 1.25, (double)dy0 + 1.25);
        double step_len = fabs(nx - x) + fabs(ny - y);
        x = nx;
        y = ny;
        if (step_len < 3e-3) {
            best_x = x;
            best_y = y;
            converged = true;
            break;
        }
    }
    if (!converged) {
        double fx = 0.0;
        double fy = 0.0;
        double end_loss = 1e30;
        if (subpixel_step(a, a_mask, b, b_mask, agree_bx, agree_by, nblk, x, y, cubic, &fx, &fy, &end_loss) &&
            end_loss <= best_loss) {
            best_x = x;
            best_y = y;
        }
    }

    rot_motion_eval base = rot_motion_eval_at(w, a, a_mask, b, b_mask, (double)dx0, (double)dy0);
    if (fabs(best_x - (double)dx0) <= 1e-4 && fabs(best_y - (double)dy0) <= 1e-4) {
        return base;
    }
    rot_motion_eval refined = rot_motion_eval_at(w, a, a_mask, b, b_mask, best_x, best_y);
    if (refined.blocks > 0 && base.blocks > 0 && refined.rank_score < base.rank_score) {
        rot_motion_eval rev = rot_motion_eval_at(w, b, b_mask, a, a_mask, -best_x, -best_y);
        if (rev.blocks > 0 && rev.rank_score > refined.rank_score) {
            refined = rev;
            refined.x = best_x;
            refined.y = best_y;
        }
    }
    if (refined.blocks > 0 && (base.blocks == 0 || refined.rank_score >= base.rank_score)) {
        return refined;
    }
    return base;
}

/* The best score above -1, or that. */
static double best_place(const place_job *job, int32_t *out_x, int32_t *out_y) {
    double best = -1.0;
    for (uint32_t i = 0; i < job->count; i++) {
        if (job->score[i] > best) {
            best = job->score[i];
            *out_x = job->x[i];
            *out_y = job->y[i];
        }
    }
    return best;
}

static void scan_ring_candidates(const rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask,
                                 const rot_plane *b, const uint8_t *b_mask, const rot_motion_eval *winner,
                                 int32_t *out_nx, int32_t *out_ny, double *out_ns, int32_t *out_fx, int32_t *out_fy,
                                 double *out_fs) {
    static const int32_t near_off[][2] = {
        {4, 0}, {-4, 0}, {0, 4}, {0, -4}, {6, 0}, {-6, 0}, {0, 6}, {0, -6}, {8, 0}, {-8, 0}, {0, 8}, {0, -8},
    };
    static const int32_t far_off[][2] = {
        {12, 0}, {-12, 0}, {0, 12}, {0, -12}, {16, 0}, {-16, 0}, {0, 16}, {0, -16},
        {20, 0}, {-20, 0}, {0, 20}, {0, -20}, {24, 0}, {-24, 0}, {0, 24}, {0, -24},
        {28, 0}, {-28, 0}, {0, 28}, {0, -28}, {32, 0}, {-32, 0}, {0, 32}, {0, -32},
    };
    int32_t wx = (int32_t)llround(winner->x);
    int32_t wy = (int32_t)llround(winner->y);
    int32_t max_dx = (int32_t)w->width - (int32_t)w->min_ov_w;
    int32_t max_dy = (int32_t)w->height - (int32_t)w->min_ov_h;

    place_job near = {.a = a, .a_mask = a_mask, .b = b, .b_mask = b_mask, .box = 1u, .blocks = 12u};
    for (size_t i = 0; i < sizeof near_off / sizeof *near_off; i++) {
        int32_t nx = wx + near_off[i][0];
        int32_t ny = wy + near_off[i][1];
        if (nx >= -max_dx && nx <= max_dx && ny >= -max_dy && ny <= max_dy &&
            rot_motion_dist_sq((double)nx, (double)ny, winner->x, winner->y) >= ROT_RIVAL_DIST_SQ) {
            add_place(&near, nx, ny);
        }
    }
    place_job far = near;
    far.count = 0;
    for (size_t i = 0; i < sizeof far_off / sizeof *far_off; i++) {
        int32_t nx = wx + far_off[i][0];
        int32_t ny = wy + far_off[i][1];
        if (nx >= -max_dx && nx <= max_dx && ny >= -max_dy && ny <= max_dy) {
            add_place(&far, nx, ny);
        }
    }

    rot_crew_run(near.count, score_place, &near);
    if (w->scale == 1u) {
        rot_crew_run(far.count, score_place, &far);
    } else {
        const uint8_t *rma = a_mask != NULL ? w->rmask_a : NULL;
        const uint8_t *rmb = b_mask != NULL ? w->rmask_b : NULL;
        uint32_t rblk = ROT_MOTION_BLOCK / w->scale;
        if (rblk < 6u) {
            rblk = 6u;
        }
        for (uint32_t i = 0; i < far.count; i++) {
            far.score[i] = rot_motion_score_coarse(w->red_a, rma, w->red_b, rmb, w->rw, w->rh, rblk,
                                                   (int32_t)llround((double)far.x[i] / (double)w->scale),
                                                   (int32_t)llround((double)far.y[i] / (double)w->scale), 20u);
        }
    }
    *out_ns = best_place(&near, out_nx, out_ny);
    *out_fs = best_place(&far, out_fx, out_fy);
}

double rot_motion_ring_rival(const rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                             const uint8_t *b_mask, const rot_motion_eval *winner) {
    int32_t nx = 0;
    int32_t ny = 0;
    int32_t fx = 0;
    int32_t fy = 0;
    double ns = -1.0;
    double fs = -1.0;
    scan_ring_candidates(w, a, a_mask, b, b_mask, winner, &nx, &ny, &ns, &fx, &fy, &fs);

    double best_rival = 0.0;
    int32_t rx = 0;
    int32_t ry = 0;
    double rs = -1.0;
    bool use_far = false;
    if (ns >= fs && ns >= 0.0) {
        rx = nx;
        ry = ny;
        rs = ns;
    } else if (fs >= 0.0) {
        rx = fx;
        ry = fy;
        rs = fs;
        use_far = true;
    }
    if (rs >= 0.0) {
        if (use_far && w->scale > 1u && rs > 0.25) {
            rot_motion_refine_int(w, a, a_mask, b, b_mask, rx, ry, w->scale >> 1u, &rx, &ry);
        }
        rot_motion_eval ev = rot_motion_eval_at(w, a, a_mask, b, b_mask, (double)rx, (double)ry);
        if (ev.blocks > 0 && ev.agreement >= 0.45) {
            ev = rot_motion_refine_subpix(w, a, a_mask, b, b_mask, rx, ry, 2u);
        }
        if (ev.blocks > 0 && rot_motion_dist_sq(ev.x, ev.y, winner->x, winner->y) >= ROT_RIVAL_DIST_SQ) {
            best_rival = ev.agreement;
        }
    }
    return best_rival;
}
