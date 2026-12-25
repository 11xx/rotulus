#include "engine/motion_internal.h"

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const double ROT_MOTION_PI = 3.14159265358979323846;
static const float ROT_MOTION_GRAD_FLOOR = 2.0f;

static uint32_t bit_reverse(uint32_t v, uint32_t bits) {
    uint32_t r = 0;
    for (uint32_t i = 0; i < bits; i++) {
        r = (r << 1u) | (v & 1u);
        v >>= 1u;
    }
    return r;
}

static uint32_t log2_u32(uint32_t v) {
    uint32_t b = 0;
    while (v > 1u) {
        v >>= 1u;
        b++;
    }
    return b;
}

static void fft_plan_deinit(rot_motion_fft_plan *plan) {
    free(plan->bitrev);
    free(plan->bitrev_half);
    free(plan->stage_cos);
    free(plan->stage_sin);
    free(plan->hstage_cos);
    free(plan->hstage_sin);
    free(plan->unpack_cos);
    free(plan->unpack_sin);
    *plan = (rot_motion_fft_plan){0};
}

static void fill_stage_twiddles(uint32_t n, float *cs, float *sn) {
    size_t pos = 0;
    for (uint32_t len = 2; len <= n; len <<= 1u) {
        uint32_t half = len >> 1u;
        double ang = (2.0 * ROT_MOTION_PI) / (double)len;
        for (uint32_t j = 0; j < half; j++) {
            cs[pos] = (float)cos(ang * (double)j);
            sn[pos] = (float)sin(ang * (double)j);
            pos++;
        }
    }
}

static rot_status fft_plan_init(uint32_t n, bool need_real, rot_motion_fft_plan *plan) {
    assert(n >= ROT_MOTION_MIN_FFT && (n & (n - 1u)) == 0);
    *plan = (rot_motion_fft_plan){.n = n, .m = n >> 1u};

    plan->bitrev = calloc(n, sizeof *plan->bitrev);
    plan->stage_cos = rot_motion_alloc_aligned(n * sizeof *plan->stage_cos);
    plan->stage_sin = rot_motion_alloc_aligned(n * sizeof *plan->stage_sin);
    if (plan->bitrev == NULL || plan->stage_cos == NULL || plan->stage_sin == NULL) {
        fft_plan_deinit(plan);
        return ROT_ERR_NO_MEMORY;
    }
    uint32_t bits = log2_u32(n);
    for (uint32_t i = 0; i < n; i++) {
        plan->bitrev[i] = bit_reverse(i, bits);
    }
    fill_stage_twiddles(n, plan->stage_cos, plan->stage_sin);
    if (!need_real) {
        return ROT_OK;
    }

    uint32_t m = plan->m;
    plan->bitrev_half = calloc(m, sizeof *plan->bitrev_half);
    plan->hstage_cos = rot_motion_alloc_aligned(m * sizeof *plan->hstage_cos);
    plan->hstage_sin = rot_motion_alloc_aligned(m * sizeof *plan->hstage_sin);
    plan->unpack_cos = rot_motion_alloc_aligned((m / 2u + 1u) * sizeof *plan->unpack_cos);
    plan->unpack_sin = rot_motion_alloc_aligned((m / 2u + 1u) * sizeof *plan->unpack_sin);
    if (plan->bitrev_half == NULL || plan->hstage_cos == NULL || plan->hstage_sin == NULL || plan->unpack_cos == NULL ||
        plan->unpack_sin == NULL) {
        fft_plan_deinit(plan);
        return ROT_ERR_NO_MEMORY;
    }
    uint32_t hbits = log2_u32(m);
    for (uint32_t i = 0; i < m; i++) {
        plan->bitrev_half[i] = bit_reverse(i, hbits);
    }
    fill_stage_twiddles(m, plan->hstage_cos, plan->hstage_sin);
    double ang = (2.0 * ROT_MOTION_PI) / (double)n;
    for (uint32_t k = 0; k <= m / 2u; k++) {
        plan->unpack_cos[k] = (float)cos(ang * (double)k);
        plan->unpack_sin[k] = (float)sin(ang * (double)k);
    }
    return ROT_OK;
}

void rot_motion_fft2d_deinit(rot_motion_fft2d *f) {
    fft_plan_deinit(&f->x_plan);
    fft_plan_deinit(&f->y_plan);
    *f = (rot_motion_fft2d){0};
}

rot_status rot_motion_fft2d_init(uint32_t fw, uint32_t fh, rot_motion_fft2d *out) {
    *out = (rot_motion_fft2d){
        .fw = fw,
        .fh = fh,
        .col_stride = ((fw / 2u + 1u) + 7u) & ~7u,
    };
    rot_status st = fft_plan_init(fw, true, &out->x_plan);
    if (st == ROT_OK) {
        st = fft_plan_init(fh, false, &out->y_plan);
    }
    if (st != ROT_OK) {
        rot_motion_fft2d_deinit(out);
    }
    return st;
}

/* Eight independent complex FFTs interleaved by 8 lanes for shuffle-free SIMD. */
ROT_MOTION_HOT static void fft_batch8(float *restrict re, float *restrict im, uint32_t n, const float *restrict cs,
                                      const float *restrict sn, float sign) {
    size_t tw_base = 0;
    for (uint32_t len = 2; len <= n; len <<= 1u) {
        uint32_t half = len >> 1u;
        for (uint32_t i = 0; i < n; i += len) {
            for (uint32_t j = 0; j < half; j++) {
                float c = cs[tw_base + j];
                float s = sign * sn[tw_base + j];
                size_t a = (size_t)(i + j) * 8u;
                size_t b = (size_t)(i + j + half) * 8u;
                for (size_t k = 0; k < 8u; k++) {
                    float ur = re[a + k];
                    float ui = im[a + k];
                    float vr = re[b + k];
                    float vi = im[b + k];
                    float tr = c * vr - s * vi;
                    float ti = c * vi + s * vr;
                    re[a + k] = ur + tr;
                    im[a + k] = ui + ti;
                    re[b + k] = ur - tr;
                    im[b + k] = ui - ti;
                }
            }
        }
        tw_base += half;
    }
}

ROT_MOTION_HOT static void rfft2d_rows(const rot_motion_fft2d *f, const float *restrict spatial, uint32_t active_rows,
                                       float *restrict spec_re, float *restrict spec_im, float *restrict bre,
                                       float *restrict bim) {
    uint32_t fw = f->fw;
    uint32_t fh = f->fh;
    uint32_t m = f->x_plan.m;
    uint32_t stride = f->col_stride;
    const uint32_t *brev = f->x_plan.bitrev_half;
    const float *ucs = f->x_plan.unpack_cos;
    const float *usn = f->x_plan.unpack_sin;
    uint32_t y_end = (active_rows + 7u) & ~7u;
    if (y_end > fh) {
        y_end = fh;
    }

    for (uint32_t y0 = 0; y0 < y_end; y0 += 8u) {
        for (uint32_t i = 0; i < m; i++) {
            uint32_t src = brev[i] * 2u;
            size_t dst = (size_t)i * 8u;
            for (uint32_t r = 0; r < 8u; r++) {
                const float *row = spatial + (size_t)(y0 + r) * fw;
                bre[dst + r] = row[src];
                bim[dst + r] = row[src + 1u];
            }
        }
        fft_batch8(bre, bim, m, f->x_plan.hstage_cos, f->x_plan.hstage_sin, -1.0f);

        for (uint32_t r = 0; r < 8u; r++) {
            float *ore = spec_re + (size_t)(y0 + r) * stride;
            float *oim = spec_im + (size_t)(y0 + r) * stride;
            ore[0] = bre[r] + bim[r];
            oim[0] = 0.0f;
            ore[m] = bre[r] - bim[r];
            oim[m] = 0.0f;
            ore[m / 2u] = bre[(size_t)(m / 2u) * 8u + r];
            oim[m / 2u] = -bim[(size_t)(m / 2u) * 8u + r];
            for (uint32_t k = 1; k < m / 2u; k++) {
                float ar = bre[(size_t)k * 8u + r];
                float ai = bim[(size_t)k * 8u + r];
                float br = bre[(size_t)(m - k) * 8u + r];
                float bi = bim[(size_t)(m - k) * 8u + r];
                float er = 0.5f * (ar + br);
                float ei = 0.5f * (ai - bi);
                float or_ = 0.5f * (ai + bi);
                float oi = 0.5f * (br - ar);
                float tr = ucs[k] * or_ + usn[k] * oi;
                float ti = ucs[k] * oi - usn[k] * or_;
                ore[k] = er + tr;
                oim[k] = ei + ti;
                ore[m - k] = er - tr;
                oim[m - k] = ti - ei;
            }
            for (uint32_t k = m + 1u; k < stride; k++) {
                ore[k] = 0.0f;
                oim[k] = 0.0f;
            }
        }
    }
    if (y_end < fh) {
        size_t tail = (size_t)(fh - y_end) * stride;
        memset(spec_re + (size_t)y_end * stride, 0, tail * sizeof *spec_re);
        memset(spec_im + (size_t)y_end * stride, 0, tail * sizeof *spec_im);
    }
}

ROT_MOTION_HOT static void fft2d_cols(const rot_motion_fft2d *f, float *restrict spec_re, float *restrict spec_im,
                                      float *restrict bre, float *restrict bim, bool inverse) {
    uint32_t fh = f->fh;
    uint32_t stride = f->col_stride;
    const uint32_t *brev = f->y_plan.bitrev;
    float sign = inverse ? 1.0f : -1.0f;

    for (uint32_t bx = 0; bx < stride; bx += 8u) {
        for (uint32_t i = 0; i < fh; i++) {
            size_t src = (size_t)brev[i] * stride + bx;
            size_t dst = (size_t)i * 8u;
            memcpy(bre + dst, spec_re + src, 8u * sizeof *bre);
            memcpy(bim + dst, spec_im + src, 8u * sizeof *bim);
        }
        fft_batch8(bre, bim, fh, f->y_plan.stage_cos, f->y_plan.stage_sin, sign);
        for (uint32_t i = 0; i < fh; i++) {
            size_t dst = (size_t)i * stride + bx;
            size_t src = (size_t)i * 8u;
            memcpy(spec_re + dst, bre + src, 8u * sizeof *bre);
            memcpy(spec_im + dst, bim + src, 8u * sizeof *bim);
        }
    }
}

ROT_MOTION_HOT static void irfft2d_rows(const rot_motion_fft2d *f, const float *restrict spec_re,
                                        const float *restrict spec_im, float *restrict spatial, float *restrict bre,
                                        float *restrict bim) {
    uint32_t fw = f->fw;
    uint32_t fh = f->fh;
    uint32_t m = f->x_plan.m;
    uint32_t stride = f->col_stride;
    const uint32_t *brev = f->x_plan.bitrev_half;
    const float *ucs = f->x_plan.unpack_cos;
    const float *usn = f->x_plan.unpack_sin;

    for (uint32_t y0 = 0; y0 < fh; y0 += 8u) {
        for (uint32_t r = 0; r < 8u; r++) {
            const float *ire = spec_re + (size_t)(y0 + r) * stride;
            const float *iim = spec_im + (size_t)(y0 + r) * stride;
            size_t i0 = (size_t)brev[0] * 8u + r;
            bre[i0] = 0.5f * (ire[0] + ire[m]);
            bim[i0] = 0.5f * (ire[0] - ire[m]);
            size_t ih = (size_t)brev[m / 2u] * 8u + r;
            bre[ih] = ire[m / 2u];
            bim[ih] = -iim[m / 2u];
            for (uint32_t k = 1; k < m / 2u; k++) {
                float ar = ire[k];
                float ai = iim[k];
                float br = ire[m - k];
                float bi = iim[m - k];
                float er = 0.5f * (ar + br);
                float ei = 0.5f * (ai - bi);
                float dr = 0.5f * (ar - br);
                float di = 0.5f * (ai + bi);
                float or_ = ucs[k] * dr - usn[k] * di;
                float oi = ucs[k] * di + usn[k] * dr;
                size_t p1 = (size_t)brev[k] * 8u + r;
                size_t p2 = (size_t)brev[m - k] * 8u + r;
                bre[p1] = er - oi;
                bim[p1] = ei + or_;
                bre[p2] = er + oi;
                bim[p2] = or_ - ei;
            }
        }
        fft_batch8(bre, bim, m, f->x_plan.hstage_cos, f->x_plan.hstage_sin, 1.0f);
        for (uint32_t r = 0; r < 8u; r++) {
            float *row = spatial + (size_t)(y0 + r) * fw;
            for (uint32_t i = 0; i < m; i++) {
                row[i * 2u] = bre[(size_t)i * 8u + r];
                row[i * 2u + 1u] = bim[(size_t)i * 8u + r];
            }
        }
    }
}

ROT_MOTION_HOT static void cross_power_whiten(float *restrict a_re, float *restrict a_im, const float *restrict b_re,
                                              const float *restrict b_im, float *restrict d_buf, uint32_t fh,
                                              uint32_t fw, uint32_t stride) {
    assert(stride <= fw);
    uint32_t cols = fw / 2u + 1u;
    double sum_d = 0.0;
    for (uint32_t y = 0; y < fh; y++) {
        size_t base = (size_t)y * stride;
        for (uint32_t x = 0; x < cols; x++) {
            size_t i = base + x;
            float cr = a_re[i] * b_re[i] + a_im[i] * b_im[i];
            float ci = a_im[i] * b_re[i] - a_re[i] * b_im[i];
            float d = sqrtf(sqrtf(cr * cr + ci * ci));
            a_re[i] = cr;
            a_im[i] = ci;
            d_buf[i] = d;
            sum_d += (double)d;
        }
        for (uint32_t x = cols; x < stride; x++) {
            a_re[base + x] = 0.0f;
            a_im[base + x] = 0.0f;
            d_buf[base + x] = 0.0f;
        }
    }
    float eps = 0.05f * (float)(sum_d / (double)((size_t)fh * cols)) + 1e-12f;
    for (uint32_t y = 0; y < fh; y++) {
        size_t base = (size_t)y * stride;
        for (uint32_t x = 0; x < cols; x++) {
            size_t i = base + x;
            float inv = 1.0f / (d_buf[i] + eps);
            a_re[i] *= inv;
            a_im[i] *= inv;
        }
    }
    a_re[0] = 0.0f;
    a_im[0] = 0.0f;
}

ROT_MOTION_HOT static void build_gradient_nomask(const uint8_t *restrict src, uint32_t rw, uint32_t rh, uint32_t fw,
                                                 float *restrict dst) {
    double sum = 0.0;
    for (uint32_t y = 1; y + 1u < rh; y++) {
        const uint8_t *up = src + (size_t)(y - 1u) * rw;
        const uint8_t *mid = src + (size_t)y * rw;
        const uint8_t *dn = src + (size_t)(y + 1u) * rw;
        float *out = dst + (size_t)y * fw;
        for (uint32_t x = 1; x + 1u < rw; x++) {
            float g = fabsf((float)((int)mid[x + 1u] - (int)mid[x - 1u])) + fabsf((float)((int)dn[x] - (int)up[x])) -
                      ROT_MOTION_GRAD_FLOOR;
            g = g > 0.0f ? sqrtf(g) : 0.0f;
            out[x] = g;
            sum += (double)g;
        }
    }
    float mean = (float)(sum / (double)((size_t)(rw - 2u) * (rh - 2u)));
    for (uint32_t y = 1; y + 1u < rh; y++) {
        float *out = dst + (size_t)y * fw;
        for (uint32_t x = 1; x + 1u < rw; x++) {
            out[x] -= mean;
        }
    }
}

ROT_MOTION_HOT static void build_gradient_masked(const uint8_t *restrict src, const uint8_t *restrict mask, uint32_t rw,
                                                 uint32_t rh, uint32_t fw, float *restrict dst) {
    double sum = 0.0;
    size_t count = 0;
    for (uint32_t y = 1; y + 1u < rh; y++) {
        const uint8_t *up = src + (size_t)(y - 1u) * rw;
        const uint8_t *mid = src + (size_t)y * rw;
        const uint8_t *dn = src + (size_t)(y + 1u) * rw;
        const uint8_t *mu = mask + (size_t)(y - 1u) * rw;
        const uint8_t *mm = mask + (size_t)y * rw;
        const uint8_t *md = mask + (size_t)(y + 1u) * rw;
        float *out = dst + (size_t)y * fw;
        for (uint32_t x = 1; x + 1u < rw; x++) {
            if ((mm[x] | mm[x - 1u] | mm[x + 1u] | mu[x] | md[x]) != 0u) {
                continue;
            }
            float g = fabsf((float)((int)mid[x + 1u] - (int)mid[x - 1u])) + fabsf((float)((int)dn[x] - (int)up[x])) -
                      ROT_MOTION_GRAD_FLOOR;
            g = g > 0.0f ? sqrtf(g) : 0.0f;
            out[x] = g;
            sum += (double)g;
            count++;
        }
    }
    if (count == 0) {
        return;
    }
    float mean = (float)(sum / (double)count);
    for (uint32_t y = 1; y + 1u < rh; y++) {
        const uint8_t *mu = mask + (size_t)(y - 1u) * rw;
        const uint8_t *mm = mask + (size_t)y * rw;
        const uint8_t *md = mask + (size_t)(y + 1u) * rw;
        float *out = dst + (size_t)y * fw;
        for (uint32_t x = 1; x + 1u < rw; x++) {
            if ((mm[x] | mm[x - 1u] | mm[x + 1u] | mu[x] | md[x]) == 0u) {
                out[x] -= mean;
            }
        }
    }
}

static void build_gradient_buf(const uint8_t *src, const uint8_t *mask, uint32_t rw, uint32_t rh, uint32_t fw,
                               uint32_t fh, float *dst) {
    memset(dst, 0, (size_t)fw * fh * sizeof *dst);
    if (rw < 3u || rh < 3u) {
        return;
    }
    if (mask == NULL) {
        build_gradient_nomask(src, rw, rh, fw, dst);
        return;
    }
    build_gradient_masked(src, mask, rw, rh, fw, dst);
}

void rot_motion_fft_plane(rot_motion_work *w, const rot_motion_fft2d *f, const uint8_t *p, const uint8_t *m,
                          uint32_t rw, uint32_t rh, float *spec_re, float *spec_im) {
    build_gradient_buf(p, m, rw, rh, f->fw, f->fh, w->spatial);
    rfft2d_rows(f, w->spatial, rh, spec_re, spec_im, w->batch_re, w->batch_im);
    fft2d_cols(f, spec_re, spec_im, w->batch_re, w->batch_im, false);
}

void rot_motion_phase_corr(rot_motion_work *w, const rot_motion_fft2d *f, const uint8_t *pa, const uint8_t *ma,
                           const uint8_t *pb, const uint8_t *mb, uint32_t rw, uint32_t rh, bool reuse_b_spec) {
    rot_motion_fft_plane(w, f, pa, ma, rw, rh, w->spec_a_re, w->spec_a_im);
    if (!reuse_b_spec) {
        rot_motion_fft_plane(w, f, pb, mb, rw, rh, w->spec_b_re, w->spec_b_im);
    }
    cross_power_whiten(w->spec_a_re, w->spec_a_im, w->spec_b_re, w->spec_b_im, w->spatial, f->fh, f->fw, f->col_stride);
    fft2d_cols(f, w->spec_a_re, w->spec_a_im, w->batch_re, w->batch_im, true);
    irfft2d_rows(f, w->spec_a_re, w->spec_a_im, w->spatial, w->batch_re, w->batch_im);
}

ROT_MOTION_HOT static uint32_t scan_tile_maxima(const float *corr, uint32_t fw, uint32_t fh, rot_motion_peak *tiles) {
    uint32_t nt = 0;
    float min_v = -1e30f;
    uint32_t min_idx = 0;
    for (uint32_t y = 0; y < fh; y += 2u) {
        const float *r0 = corr + (size_t)y * fw;
        const float *r1 = corr + (size_t)(y + 1u) * fw;
        for (uint32_t x = 0; x < fw; x += 2u) {
            float v = r0[x];
            uint32_t bx = x;
            uint32_t by = y;
            if (r0[x + 1u] > v) {
                v = r0[x + 1u];
                bx = x + 1u;
            }
            if (r1[x] > v) {
                v = r1[x];
                bx = x;
                by = y + 1u;
            }
            if (r1[x + 1u] > v) {
                v = r1[x + 1u];
                bx = x + 1u;
                by = y + 1u;
            }
            if (nt < ROT_MOTION_TILE_KEEP) {
                tiles[nt] = (rot_motion_peak){.x = bx, .y = by, .val = v};
                if (nt == 0 || v < min_v) {
                    min_v = v;
                    min_idx = nt;
                }
                nt++;
            } else if (v > min_v) {
                tiles[min_idx] = (rot_motion_peak){.x = bx, .y = by, .val = v};
                min_v = tiles[0].val;
                min_idx = 0;
                for (uint32_t k = 1; k < nt; k++) {
                    if (tiles[k].val < min_v) {
                        min_v = tiles[k].val;
                        min_idx = k;
                    }
                }
            }
        }
    }
    return nt;
}

uint32_t rot_motion_extract_peaks(const float *corr, uint32_t fw, uint32_t fh, rot_motion_peak *out,
                                  uint32_t max_peaks) {
    rot_motion_peak tiles[ROT_MOTION_TILE_KEEP];
    uint32_t nt = scan_tile_maxima(corr, fw, fh, tiles);
    for (uint32_t i = 1; i < nt; i++) {
        rot_motion_peak cur = tiles[i];
        uint32_t j = i;
        while (j > 0 && tiles[j - 1u].val < cur.val) {
            tiles[j] = tiles[j - 1u];
            j--;
        }
        tiles[j] = cur;
    }

    uint32_t count = 0;
    for (uint32_t i = 0; i < nt && count < max_peaks; i++) {
        bool near = false;
        for (uint32_t j = 0; j < count; j++) {
            uint32_t dx = tiles[i].x > out[j].x ? tiles[i].x - out[j].x : out[j].x - tiles[i].x;
            uint32_t dy = tiles[i].y > out[j].y ? tiles[i].y - out[j].y : out[j].y - tiles[i].y;
            if (dx > fw - dx) {
                dx = fw - dx;
            }
            if (dy > fh - dy) {
                dy = fh - dy;
            }
            if (dx <= 2u && dy <= 2u) {
                near = true;
                break;
            }
        }
        if (!near) {
            out[count++] = tiles[i];
        }
    }
    return count;
}
