#include "engine/motion.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "engine/motion_internal.h"

static const double ROT_HINT_ACCEPT_THR = 0.55;

static inline uint64_t fp_mix64(uint64_t x) {
    x ^= x >> 30u;
    x *= UINT64_C(0xbf58476d1ce4e5b9);
    x ^= x >> 27u;
    x *= UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31u);
}

ROT_MOTION_HOT static bool fingerprint_piece(const uint8_t *buf, size_t len, uint64_t *out_h0, uint64_t *out_h1) {
    uint64_t a0 = UINT64_C(0x9e3779b97f4a7c15) ^ (uint64_t)len;
    uint64_t a1 = UINT64_C(0xd1b54a32d192ed03) ^ ((uint64_t)len << 1u);
    uint64_t a2 = UINT64_C(0x94d049bb133111eb);
    uint64_t a3 = UINT64_C(0xbf58476d1ce4e5b9);
    uint64_t nz = 0u;
    size_t i = 0;
    while (i + 32u <= len) {
        uint64_t v0 = 0;
        uint64_t v1 = 0;
        uint64_t v2 = 0;
        uint64_t v3 = 0;
        memcpy(&v0, buf + i, sizeof v0);
        memcpy(&v1, buf + i + 8u, sizeof v1);
        memcpy(&v2, buf + i + 16u, sizeof v2);
        memcpy(&v3, buf + i + 24u, sizeof v3);
        nz |= v0 | v1 | v2 | v3;
        a0 = (a0 ^ v0) * UINT64_C(0x100000001b3);
        a1 = (a1 ^ v1) * UINT64_C(0x100000001b3);
        a2 = (a2 ^ v2) * UINT64_C(0x100000001b3);
        a3 = (a3 ^ v3) * UINT64_C(0x100000001b3);
        i += 32u;
    }
    while (i < len) {
        uint64_t v = buf[i];
        nz |= v;
        a0 = (a0 ^ v) * UINT64_C(0x100000001b3);
        i++;
    }
    *out_h0 = fp_mix64(a0 ^ fp_mix64(a2));
    *out_h1 = fp_mix64(a1 ^ fp_mix64(a3));
    return nz == 0u;
}

enum {
    FINGERPRINT_PIECES = 16,
};

typedef struct fingerprint_job {
    const uint8_t *buf;
    size_t len;
    uint64_t h0[FINGERPRINT_PIECES];
    uint64_t h1[FINGERPRINT_PIECES];
    bool empty[FINGERPRINT_PIECES];
} fingerprint_job;

static void fingerprint_part(void *context, uint32_t part) {
    fingerprint_job *job = context;
    size_t piece = job->len / FINGERPRINT_PIECES;
    size_t from = piece * part;
    size_t len = part + 1u < FINGERPRINT_PIECES ? piece : job->len - from;
    job->empty[part] = fingerprint_piece(job->buf + from, len, &job->h0[part], &job->h1[part]);
}

/* Returns whether every byte is zero. */
static bool fingerprint_bytes(const uint8_t *buf, size_t len, uint64_t *out_h0, uint64_t *out_h1) {
    fingerprint_job job = {.buf = buf, .len = len};
    rot_crew_run(FINGERPRINT_PIECES, fingerprint_part, &job);
    uint64_t h0 = 0u;
    uint64_t h1 = 0u;
    bool empty = true;
    for (uint32_t i = 0; i < FINGERPRINT_PIECES; i++) {
        h0 = fp_mix64(h0 ^ job.h0[i]);
        h1 = fp_mix64(h1 ^ job.h1[i]);
        empty = empty && job.empty[i];
    }
    *out_h0 = h0;
    *out_h1 = h1;
    return empty;
}

ROT_MOTION_HOT static bool mask_is_empty(const uint8_t *mask, size_t len) {
    if (mask == NULL) {
        return true;
    }
    size_t i = 0;
    while (i + 32u <= len) {
        uint64_t v0 = 0;
        uint64_t v1 = 0;
        uint64_t v2 = 0;
        uint64_t v3 = 0;
        memcpy(&v0, mask + i, sizeof v0);
        memcpy(&v1, mask + i + 8u, sizeof v1);
        memcpy(&v2, mask + i + 16u, sizeof v2);
        memcpy(&v3, mask + i + 24u, sizeof v3);
        if ((v0 | v1 | v2 | v3) != 0u) {
            return false;
        }
        i += 32u;
    }
    while (i < len) {
        if (mask[i] != 0u) {
            return false;
        }
        i++;
    }
    return true;
}

static uint32_t next_pow2(uint32_t v) {
    uint32_t p = ROT_MOTION_MIN_FFT;
    while (p < v) {
        p <<= 1u;
    }
    return p;
}

void *rot_motion_alloc_aligned(size_t bytes) {
    size_t padded = (bytes + 31u) & ~(size_t)31u;
    if (padded == 0) {
        padded = 32;
    }
    void *p = aligned_alloc(32, padded);
    if (p != NULL) {
        memset(p, 0, padded);
    }
    return p;
}

ROT_MOTION_HOT static void downsample_nomask_4(const uint8_t *restrict src, uint32_t sw, uint32_t rw, uint32_t rh,
                                               uint8_t *restrict dst) {
    uint16_t vsum[256];
    for (uint32_t y = 0; y < rh; y++) {
        const uint8_t *r0 = src + (size_t)(y * 4u) * sw;
        const uint8_t *r1 = r0 + sw;
        const uint8_t *r2 = r1 + sw;
        const uint8_t *r3 = r2 + sw;
        uint8_t *out = dst + (size_t)y * rw;
        for (uint32_t x0 = 0; x0 < rw; x0 += 64u) {
            uint32_t chunk = rw - x0 < 64u ? rw - x0 : 64u;
            uint32_t cols = chunk * 4u;
            size_t bx = (size_t)x0 * 4u;
            for (uint32_t i = 0; i < cols; i++) {
                vsum[i] = (uint16_t)((uint32_t)r0[bx + i] + r1[bx + i] + r2[bx + i] + r3[bx + i]);
            }
            for (uint32_t i = 0; i < chunk; i++) {
                uint32_t s = (uint32_t)vsum[i * 4u] + vsum[i * 4u + 1u] + vsum[i * 4u + 2u] + vsum[i * 4u + 3u];
                out[x0 + i] = (uint8_t)((s + 8u) >> 4u);
            }
        }
    }
}

ROT_MOTION_HOT static void downsample_nomask_8(const uint8_t *restrict src, uint32_t sw, uint32_t rw, uint32_t rh,
                                               uint8_t *restrict dst) {
    uint16_t vsum[256];
    for (uint32_t y = 0; y < rh; y++) {
        const uint8_t *r0 = src + (size_t)(y * 8u) * sw;
        const uint8_t *r1 = r0 + sw;
        const uint8_t *r2 = r1 + sw;
        const uint8_t *r3 = r2 + sw;
        const uint8_t *r4 = r3 + sw;
        const uint8_t *r5 = r4 + sw;
        const uint8_t *r6 = r5 + sw;
        const uint8_t *r7 = r6 + sw;
        uint8_t *out = dst + (size_t)y * rw;
        for (uint32_t x0 = 0; x0 < rw; x0 += 32u) {
            uint32_t chunk = rw - x0 < 32u ? rw - x0 : 32u;
            uint32_t cols = chunk * 8u;
            size_t bx = (size_t)x0 * 8u;
            for (uint32_t i = 0; i < cols; i++) {
                vsum[i] = (uint16_t)((uint32_t)r0[bx + i] + r1[bx + i] + r2[bx + i] + r3[bx + i] + r4[bx + i] +
                                     r5[bx + i] + r6[bx + i] + r7[bx + i]);
            }
            for (uint32_t i = 0; i < chunk; i++) {
                size_t k = (size_t)i * 8u;
                uint32_t s = (uint32_t)vsum[k] + vsum[k + 1u] + vsum[k + 2u] + vsum[k + 3u] + vsum[k + 4u] +
                             vsum[k + 5u] + vsum[k + 6u] + vsum[k + 7u];
                out[x0 + i] = (uint8_t)((s + 32u) >> 6u);
            }
        }
    }
}

ROT_MOTION_HOT static void downsample_nomask(const uint8_t *restrict src, uint32_t sw, uint32_t scale, uint32_t rw,
                                             uint32_t rh, uint8_t *restrict dst) {
    if (scale == 1u) {
        memcpy(dst, src, (size_t)rw * rh);
        return;
    }
    if (scale == 2u) {
        for (uint32_t y = 0; y < rh; y++) {
            const uint8_t *r0 = src + (size_t)(y * 2u) * sw;
            const uint8_t *r1 = r0 + sw;
            uint8_t *out = dst + (size_t)y * rw;
            for (uint32_t x = 0; x < rw; x++) {
                uint32_t s = (uint32_t)r0[x * 2u] + r0[x * 2u + 1u] + r1[x * 2u] + r1[x * 2u + 1u];
                out[x] = (uint8_t)((s + 2u) >> 2u);
            }
        }
        return;
    }
    if (scale == 4u) {
        downsample_nomask_4(src, sw, rw, rh, dst);
        return;
    }
    if (scale == 8u) {
        downsample_nomask_8(src, sw, rw, rh, dst);
        return;
    }
    uint32_t area = scale * scale;
    uint32_t half = area >> 1u;
    uint32_t shift = 0;
    for (uint32_t t = area; t > 1u; t >>= 1u) {
        shift++;
    }
    bool is_pow2 = (area & (area - 1u)) == 0u;
    for (uint32_t y = 0; y < rh; y++) {
        uint8_t *out = dst + (size_t)y * rw;
        for (uint32_t x = 0; x < rw; x++) {
            uint32_t s = 0;
            for (uint32_t dy = 0; dy < scale; dy++) {
                const uint8_t *row = src + (size_t)(y * scale + dy) * sw + (size_t)x * scale;
                for (uint32_t dx = 0; dx < scale; dx++) {
                    s += row[dx];
                }
            }
            uint32_t avg = is_pow2 ? ((s + half) >> shift) : ((s + half) / area);
            out[x] = (uint8_t)avg;
        }
    }
}

static void downsample_masked(const uint8_t *src, const uint8_t *mask, uint32_t sw, uint32_t scale, uint32_t rw,
                              uint32_t rh, uint8_t *dst, uint8_t *dmask) {
    if (scale == 1u) {
        memcpy(dst, src, (size_t)rw * rh);
        memcpy(dmask, mask, (size_t)rw * rh);
        return;
    }
    uint32_t area = scale * scale;
    size_t strip_bytes = (size_t)scale * sw;
    for (uint32_t y = 0; y < rh; y++) {
        size_t y_off = (size_t)(y * scale) * sw;
        uint8_t *out = dst + (size_t)y * rw;
        uint8_t *om = dmask + (size_t)y * rw;
        if (mask_is_empty(mask + y_off, strip_bytes)) {
            downsample_nomask(src + y_off, sw, scale, rw, 1u, out);
            memset(om, 0, rw);
            continue;
        }
        for (uint32_t x = 0; x < rw; x++) {
            uint32_t sum = 0;
            uint32_t cnt = 0;
            for (uint32_t dy = 0; dy < scale; dy++) {
                size_t off = (size_t)(y * scale + dy) * sw + (size_t)x * scale;
                for (uint32_t dx = 0; dx < scale; dx++) {
                    if (mask[off + dx] == 0u) {
                        sum += src[off + dx];
                        cnt++;
                    }
                }
            }
            if (cnt * 2u >= area) {
                out[x] = (uint8_t)((sum + cnt / 2u) / cnt);
                om[x] = 0u;
            } else {
                out[x] = 0u;
                om[x] = 1u;
            }
        }
    }
}

typedef struct reduce_job {
    const rot_motion_work *work;
    const uint8_t *luma;
    const uint8_t *mask;
    uint8_t *dst;
    uint8_t *dmask;
    uint32_t parts;
} reduce_job;

static void reduce_rows(void *context, uint32_t part) {
    const reduce_job *job = context;
    const rot_motion_work *w = job->work;
    uint32_t y0 = rot_crew_share(w->rh, job->parts, part);
    uint32_t rows = rot_crew_share(w->rh, job->parts, part + 1u) - y0;
    size_t from = (size_t)y0 * w->scale * w->width;
    size_t to = (size_t)y0 * w->rw;
    if (job->mask == NULL) {
        downsample_nomask(job->luma + from, w->width, w->scale, w->rw, rows, job->dst + to);
    } else {
        downsample_masked(job->luma + from, job->mask + from, w->width, w->scale, w->rw, rows, job->dst + to,
                          job->dmask + to);
    }
}

static void prepare_reduced_one(const rot_motion_work *w, const uint8_t *luma, const uint8_t *mask, uint8_t *dst,
                                uint8_t *dmask) {
    reduce_job job = {.work = w, .luma = luma, .mask = mask, .dst = dst, .dmask = dmask};
    job.parts = rot_crew_parts((uint64_t)w->width * w->height, w->rh);
    rot_crew_run(job.parts, reduce_rows, &job);
}

static void prepare_coarse_hint(rot_motion_work *w, const uint8_t *a_mask, const uint8_t *b_mask, bool target_hit) {
    if (w->crw < 16u || w->crh < 16u) {
        return;
    }
    if (a_mask == NULL) {
        downsample_nomask(w->red_a, w->rw, 2u, w->crw, w->crh, w->cred_a);
    } else {
        downsample_masked(w->red_a, w->rmask_a, w->rw, 2u, w->crw, w->crh, w->cred_a, w->cmask_a);
    }
    if (target_hit && w->target_coarse_ready) {
        return;
    }
    if (b_mask == NULL) {
        downsample_nomask(w->red_b, w->rw, 2u, w->crw, w->crh, w->cred_b);
    } else {
        downsample_masked(w->red_b, w->rmask_b, w->rw, 2u, w->crw, w->crh, w->cred_b, w->cmask_b);
    }
    if (target_hit) {
        w->target_coarse_ready = true;
    }
}

static bool view_has_detail(const rot_plane *p, const uint8_t *mask) {
    if (p->width < ROT_MOTION_BLOCK || p->height < ROT_MOTION_BLOCK) {
        return false;
    }
    uint32_t nx = p->width / ROT_MOTION_BLOCK;
    uint32_t ny = p->height / ROT_MOTION_BLOCK;
    uint32_t sx = (p->width - nx * ROT_MOTION_BLOCK) / 2u;
    uint32_t sy = (p->height - ny * ROT_MOTION_BLOCK) / 2u;
    uint32_t textured = 0;

    for (uint32_t by = 0; by < ny; by++) {
        uint32_t y0 = sy + by * ROT_MOTION_BLOCK;
        for (uint32_t bx = 0; bx < nx; bx++) {
            uint32_t x0 = sx + bx * ROT_MOTION_BLOCK;
            uint32_t sum = 0;
            uint32_t sum2 = 0;
            uint32_t cnt = 0;
            bool clean = rot_motion_block24_mask_clear(mask, p->width, x0, y0);
            for (uint32_t j = 0; j < ROT_MOTION_BLOCK; j++) {
                size_t off = (size_t)(y0 + j) * p->width + x0;
                const uint8_t *row = p->luma + off;
                if (clean) {
                    for (uint32_t i = 0; i < ROT_MOTION_BLOCK; i++) {
                        uint32_t v = row[i];
                        sum += v;
                        sum2 += v * v;
                    }
                    cnt += ROT_MOTION_BLOCK;
                } else {
                    const uint8_t *mrow = mask + off;
                    for (uint32_t i = 0; i < ROT_MOTION_BLOCK; i++) {
                        if (mrow[i] == 0u) {
                            uint32_t v = row[i];
                            sum += v;
                            sum2 += v * v;
                            cnt++;
                        }
                    }
                }
            }
            if (cnt * 2u < ROT_MOTION_BLOCK * ROT_MOTION_BLOCK) {
                continue;
            }
            int64_t var = (int64_t)cnt * (int64_t)sum2 - (int64_t)sum * (int64_t)sum;
            if (var > (int64_t)ROT_MOTION_VAR_FLOOR * (int64_t)cnt * (int64_t)cnt) {
                textured++;
                if (textured >= ROT_MOTION_MIN_VIEW_BLOCKS) {
                    return true;
                }
            }
        }
    }
    return false;
}

static bool cand_near_any(const rot_motion_cand *list, uint32_t count, int32_t dx, int32_t dy, int32_t tol) {
    for (uint32_t i = 0; i < count; i++) {
        int32_t ex = list[i].dx - dx;
        int32_t ey = list[i].dy - dy;
        if (ex >= -tol && ex <= tol && ey >= -tol && ey <= tol) {
            return true;
        }
    }
    return false;
}

static void sort_cands_desc(rot_motion_cand *list, uint32_t count) {
    for (uint32_t i = 1; i < count; i++) {
        rot_motion_cand cur = list[i];
        uint32_t j = i;
        while (j > 0 && list[j - 1u].score < cur.score) {
            list[j] = list[j - 1u];
            j--;
        }
        list[j] = cur;
    }
}

static uint32_t collect_fft_cands(const rot_motion_work *w, const rot_motion_fft2d *f, const uint8_t *pa,
                                  const uint8_t *ma, const uint8_t *pb, const uint8_t *mb, uint32_t rw, uint32_t rh,
                                  uint32_t scale, uint32_t max_peaks, uint32_t max_blocks, rot_motion_cand *out,
                                  uint32_t cap) {
    rot_motion_peak peaks[ROT_MOTION_TOP_PEAKS];
    uint32_t np = rot_motion_extract_peaks(w->spatial, f->fw, f->fh, peaks, max_peaks);
    uint32_t min_rw = w->min_ov_w / scale;
    uint32_t min_rh = w->min_ov_h / scale;
    if (min_rw > 1u) {
        min_rw--;
    }
    if (min_rh > 1u) {
        min_rh--;
    }
    int32_t max_dx = (int32_t)rw - (int32_t)min_rw;
    int32_t max_dy = (int32_t)rh - (int32_t)min_rh;
    uint32_t rblk = ROT_MOTION_BLOCK / scale;
    if (rblk < 6u) {
        rblk = 6u;
    }

    rot_motion_cand raw[ROT_MOTION_MAX_CANDS];
    uint32_t nraw = 0;
    raw[nraw++] = (rot_motion_cand){
        .dx = 0,
        .dy = 0,
        .score = rot_motion_score_coarse(pa, ma, pb, mb, rw, rh, rblk, 0, 0, max_blocks),
    };

    for (uint32_t i = 0; i < np; i++) {
        int32_t dxs[2] = {(int32_t)peaks[i].x, (int32_t)peaks[i].x - (int32_t)f->fw};
        int32_t dys[2] = {(int32_t)peaks[i].y, (int32_t)peaks[i].y - (int32_t)f->fh};
        for (uint32_t iy = 0; iy < 2u; iy++) {
            int32_t dy = dys[iy];
            if (dy < -max_dy || dy > max_dy) {
                continue;
            }
            for (uint32_t ix = 0; ix < 2u; ix++) {
                int32_t dx = dxs[ix];
                if (dx < -max_dx || dx > max_dx || cand_near_any(raw, nraw, dx, dy, 0) ||
                    nraw >= ROT_MOTION_MAX_CANDS) {
                    continue;
                }
                double s = rot_motion_score_coarse(pa, ma, pb, mb, rw, rh, rblk, dx, dy, max_blocks);
                raw[nraw++] = (rot_motion_cand){.dx = dx, .dy = dy, .score = s};
            }
        }
    }

    sort_cands_desc(raw, nraw);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < nraw && kept < cap; i++) {
        if (raw[i].score < 0.0) {
            break;
        }
        if (!cand_near_any(out, kept, raw[i].dx, raw[i].dy, 2)) {
            out[kept++] = raw[i];
        }
    }
    return kept;
}

static bool check_coarse_global_rivals(rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask,
                                       const rot_plane *b, const uint8_t *b_mask, const rot_motion_eval *best,
                                       double *io_rival) {
    if (!w->has_coarse_fft) {
        return true;
    }
    uint32_t cs = w->scale * 2u;
    const uint8_t *cma = a_mask != NULL ? w->cmask_a : NULL;
    const uint8_t *cmb = b_mask != NULL ? w->cmask_b : NULL;
    w->target_spec_ready = false;
    rot_motion_phase_corr(w, &w->fft_coarse, w->cred_a, cma, w->cred_b, cmb, w->crw, w->crh, false);

    rot_motion_peak peaks[8];
    uint32_t np = rot_motion_extract_peaks(w->spatial, w->fft_coarse.fw, w->fft_coarse.fh, peaks, 8u);
    uint32_t min_rw = w->min_ov_w / cs;
    uint32_t min_rh = w->min_ov_h / cs;
    int32_t max_dx = (int32_t)w->crw - (int32_t)(min_rw > 1u ? min_rw - 1u : 1u);
    int32_t max_dy = (int32_t)w->crh - (int32_t)(min_rh > 1u ? min_rh - 1u : 1u);
    double skip_r2 = (double)(cs * cs * 4u);

    rot_motion_cand top = {.score = -1.0};
    for (uint32_t i = 0; i < np; i++) {
        int32_t dxs[2] = {(int32_t)peaks[i].x, (int32_t)peaks[i].x - (int32_t)w->fft_coarse.fw};
        int32_t dys[2] = {(int32_t)peaks[i].y, (int32_t)peaks[i].y - (int32_t)w->fft_coarse.fh};
        for (uint32_t iy = 0; iy < 2u; iy++) {
            int32_t dy = dys[iy];
            if (dy < -max_dy || dy > max_dy) {
                continue;
            }
            for (uint32_t ix = 0; ix < 2u; ix++) {
                int32_t dx = dxs[ix];
                if (dx < -max_dx || dx > max_dx || (dx == 0 && dy == 0)) {
                    continue;
                }
                if (rot_motion_dist_sq((double)(dx * (int32_t)cs), (double)(dy * (int32_t)cs), best->x, best->y) <
                    skip_r2) {
                    continue;
                }
                double s = rot_motion_score_coarse(w->cred_a, cma, w->cred_b, cmb, w->crw, w->crh, 6u, dx, dy, 18u);
                if (s > top.score) {
                    top = (rot_motion_cand){.dx = dx, .dy = dy, .score = s};
                }
            }
        }
    }
    if (top.score < 0.0) {
        return true;
    }

    int32_t ix = top.dx * (int32_t)cs;
    int32_t iy = top.dy * (int32_t)cs;
    if (top.score > 0.25) {
        rot_motion_refine_int(w, a, a_mask, b, b_mask, ix, iy, cs / 2u, &ix, &iy);
    }
    rot_motion_eval ev = rot_motion_eval_at(w, a, a_mask, b, b_mask, (double)ix, (double)iy);
    if (ev.blocks > 0 && ev.agreement >= 0.45) {
        ev = rot_motion_refine_subpix(w, a, a_mask, b, b_mask, ix, iy, 2u);
    }
    if (ev.blocks > 0 && rot_motion_dist_sq(ev.x, ev.y, best->x, best->y) >= ROT_RIVAL_DIST_SQ) {
        if (ev.rank_score > best->rank_score) {
            return false;
        }
        if (ev.agreement > *io_rival) {
            *io_rival = ev.agreement;
        }
    }
    return true;
}

static bool scan_hint_peak(const rot_motion_work *w, const uint8_t *a_mask, const uint8_t *b_mask,
                           const rot_motion_hint *hint, double fx0, double fx1, double fy0, double fy1,
                           uint32_t *out_scale, rot_motion_cand *out_best) {
    uint32_t s_use = w->scale;
    const uint8_t *pa = w->red_a;
    const uint8_t *pb = w->red_b;
    const uint8_t *ma = a_mask != NULL ? w->rmask_a : NULL;
    const uint8_t *mb = b_mask != NULL ? w->rmask_b : NULL;
    uint32_t rw = w->rw;
    uint32_t rh = w->rh;
    if (hint->radius > (double)(w->scale * 6u) && w->crw >= 16u && w->crh >= 16u) {
        s_use = w->scale * 2u;
        pa = w->cred_a;
        pb = w->cred_b;
        ma = a_mask != NULL ? w->cmask_a : NULL;
        mb = b_mask != NULL ? w->cmask_b : NULL;
        rw = w->crw;
        rh = w->crh;
    }

    uint32_t rblk = ROT_MOTION_BLOCK / s_use;
    if (rblk < 6u) {
        rblk = 6u;
    }
    int32_t rx0 = (int32_t)floor(fx0 / (double)s_use);
    int32_t rx1 = (int32_t)ceil(fx1 / (double)s_use);
    int32_t ry0 = (int32_t)floor(fy0 / (double)s_use);
    int32_t ry1 = (int32_t)ceil(fy1 / (double)s_use);
    int32_t step = (rx1 - rx0 > 16 || ry1 - ry0 > 16) ? 2 : 1;

    rot_motion_cand best = {.score = -1.0};
    for (int32_t ry = ry0; ry <= ry1; ry += step) {
        for (int32_t rx = rx0; rx <= rx1; rx += step) {
            double sc = rot_motion_score_coarse(pa, ma, pb, mb, rw, rh, rblk, rx, ry, 18u);
            if (sc > best.score) {
                best = (rot_motion_cand){.dx = rx, .dy = ry, .score = sc};
            }
        }
    }
    if (step == 2 && best.score >= 0.0) {
        int32_t cx = best.dx;
        int32_t cy = best.dy;
        for (int32_t ey = -1; ey <= 1; ey++) {
            for (int32_t ex = -1; ex <= 1; ex++) {
                int32_t nx = cx + ex;
                int32_t ny = cy + ey;
                if (nx < rx0 || nx > rx1 || ny < ry0 || ny > ry1) {
                    continue;
                }
                double sc = rot_motion_score_coarse(pa, ma, pb, mb, rw, rh, rblk, nx, ny, 32u);
                if (sc > best.score) {
                    best = (rot_motion_cand){.dx = nx, .dy = ny, .score = sc};
                }
            }
        }
    }
    *out_scale = s_use;
    *out_best = best;
    return best.score >= 0.0;
}

static bool search_near_hint(rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                             const uint8_t *b_mask, const rot_motion_hint *hint, bool target_hit,
                             rot_motion_eval *out_win, double *out_rival) {
    uint32_t max_side = w->width > w->height ? w->width : w->height;
    if (hint->radius > (double)max_side / 3.0) {
        return false;
    }
    double dmax_x = (double)w->width - (double)w->min_ov_w;
    double dmax_y = (double)w->height - (double)w->min_ov_h;
    if (hint->x + hint->radius < -dmax_x || hint->x - hint->radius > dmax_x || hint->y + hint->radius < -dmax_y ||
        hint->y - hint->radius > dmax_y) {
        return false;
    }

    prepare_coarse_hint(w, a_mask, b_mask, target_hit);

    double fx0 = rot_motion_clamp_d(floor(hint->x - hint->radius), -dmax_x, dmax_x);
    double fx1 = rot_motion_clamp_d(ceil(hint->x + hint->radius), -dmax_x, dmax_x);
    double fy0 = rot_motion_clamp_d(floor(hint->y - hint->radius), -dmax_y, dmax_y);
    double fy1 = rot_motion_clamp_d(ceil(hint->y + hint->radius), -dmax_y, dmax_y);

    uint32_t s_use = w->scale;
    rot_motion_cand peak = {0};
    if (!scan_hint_peak(w, a_mask, b_mask, hint, fx0, fx1, fy0, fy1, &s_use, &peak)) {
        peak.dx = (int32_t)llround(rot_motion_clamp_d(hint->x, -dmax_x, dmax_x)) / (int32_t)s_use;
        peak.dy = (int32_t)llround(rot_motion_clamp_d(hint->y, -dmax_y, dmax_y)) / (int32_t)s_use;
    }

    int32_t ix = 0;
    int32_t iy = 0;
    uint32_t refine_start = s_use > 1u ? s_use >> 1u : 1u;
    rot_motion_refine_int(w, a, a_mask, b, b_mask, peak.dx * (int32_t)s_use, peak.dy * (int32_t)s_use, refine_start,
                          &ix, &iy);
    rot_motion_eval best = rot_motion_refine_subpix(w, a, a_mask, b, b_mask, ix, iy, ROT_MOTION_SUBPIX_ITERS);
    if (best.blocks == 0 || best.agreement < ROT_HINT_ACCEPT_THR) {
        return false;
    }

    double rival = rot_motion_ring_rival(w, a, a_mask, b, b_mask, &best);
    if (rot_motion_dist_sq(0.0, 0.0, best.x, best.y) >= ROT_RIVAL_DIST_SQ) {
        rot_motion_eval z = rot_motion_eval_at(w, a, a_mask, b, b_mask, 0.0, 0.0);
        if (z.blocks > 0 && z.agreement > rival) {
            rival = z.agreement;
        }
    }
    if (!check_coarse_global_rivals(w, a, a_mask, b, b_mask, &best, &rival)) {
        return false;
    }
    *out_win = best;
    *out_rival = rival;
    return true;
}

static uint32_t refine_full_candidates(rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask,
                                       const rot_plane *b, const uint8_t *b_mask, const rot_motion_cand *cands,
                                       uint32_t nc, rot_motion_eval *evals) {
    uint32_t ne = 0;
    uint32_t start_step = w->scale > 1u ? w->scale >> 1u : 1u;

    for (uint32_t i = 0; i < nc; i++) {
        int32_t ix = 0;
        int32_t iy = 0;
        rot_motion_refine_int(w, a, a_mask, b, b_mask, cands[i].dx * (int32_t)w->scale, cands[i].dy * (int32_t)w->scale,
                              start_step, &ix, &iy);
        bool dup = false;
        for (uint32_t j = 0; j < ne; j++) {
            if (rot_motion_dist_sq((double)ix, (double)iy, evals[j].x, evals[j].y) < 9.0) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        rot_motion_eval ev = rot_motion_eval_at(w, a, a_mask, b, b_mask, (double)ix, (double)iy);
        if (ev.blocks > 0) {
            evals[ne++] = ev;
        }
    }

    rot_motion_eval z = rot_motion_eval_at(w, a, a_mask, b, b_mask, 0.0, 0.0);
    if (z.blocks > 0) {
        bool dup = false;
        for (uint32_t j = 0; j < ne; j++) {
            if (rot_motion_dist_sq(0.0, 0.0, evals[j].x, evals[j].y) < 9.0) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            evals[ne++] = z;
        }
    }

    for (uint32_t i = 1; i < ne; i++) {
        rot_motion_eval cur = evals[i];
        uint32_t j = i;
        while (j > 0 && evals[j - 1u].rank_score < cur.rank_score) {
            evals[j] = evals[j - 1u];
            j--;
        }
        evals[j] = cur;
    }
    return ne;
}

static void search_full(rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                        const uint8_t *b_mask, bool target_hit, rot_motion_eval *out_win, double *out_rival) {
    const uint8_t *rma = a_mask != NULL ? w->rmask_a : NULL;
    const uint8_t *rmb = b_mask != NULL ? w->rmask_b : NULL;
    bool reuse_b_spec = target_hit && w->target_spec_ready;
    rot_motion_phase_corr(w, &w->fft_full, w->red_a, rma, w->red_b, rmb, w->rw, w->rh, reuse_b_spec);
    if (target_hit) {
        w->target_spec_ready = true;
    }

    rot_motion_cand cands[ROT_MOTION_MAX_REFINE];
    uint32_t nc = collect_fft_cands(w, &w->fft_full, w->red_a, rma, w->red_b, rmb, w->rw, w->rh, w->scale,
                                    ROT_MOTION_TOP_PEAKS, 72u, cands, ROT_MOTION_MAX_REFINE);
    rot_motion_eval evals[ROT_MOTION_MAX_REFINE + 1u];
    uint32_t ne = refine_full_candidates(w, a, a_mask, b, b_mask, cands, nc, evals);
    if (ne == 0) {
        *out_win = (rot_motion_eval){0};
        *out_rival = 0.0;
        return;
    }

    rot_motion_eval refined[3];
    uint32_t nref = ne < 3u ? ne : 3u;
    for (uint32_t i = 0; i < nref; i++) {
        if (i > 0 && evals[i].agreement < 0.45 && evals[i].rank_score + 0.12 < evals[0].rank_score) {
            refined[i] = evals[i];
            continue;
        }
        uint32_t iters = i == 0 ? ROT_MOTION_SUBPIX_ITERS : 3u;
        rot_motion_eval r = rot_motion_refine_subpix(w, a, a_mask, b, b_mask, (int32_t)llround(evals[i].x),
                                                     (int32_t)llround(evals[i].y), iters);
        refined[i] = (r.blocks > 0 && r.rank_score >= evals[i].rank_score) ? r : evals[i];
    }

    uint32_t win_idx = 0;
    for (uint32_t i = 1; i < nref; i++) {
        if (refined[i].blocks > 0 &&
            (refined[win_idx].blocks == 0 || refined[i].rank_score > refined[win_idx].rank_score)) {
            win_idx = i;
        }
    }
    rot_motion_eval win = refined[win_idx];
    if (win_idx > 0 && win.blocks > 0) {
        rot_motion_eval re = rot_motion_refine_subpix(w, a, a_mask, b, b_mask, (int32_t)llround(win.x),
                                                      (int32_t)llround(win.y), ROT_MOTION_SUBPIX_ITERS);
        if (re.blocks > 0 && re.rank_score > win.rank_score) {
            win = re;
        }
    }

    double rival = rot_motion_ring_rival(w, a, a_mask, b, b_mask, &win);
    for (uint32_t i = 0; i < nref; i++) {
        if (refined[i].blocks > 0 &&
            rot_motion_dist_sq(refined[i].x, refined[i].y, win.x, win.y) >= ROT_RIVAL_DIST_SQ &&
            refined[i].agreement > rival) {
            rival = refined[i].agreement;
        }
    }
    for (uint32_t i = nref; i < ne; i++) {
        if (rot_motion_dist_sq(evals[i].x, evals[i].y, win.x, win.y) >= ROT_RIVAL_DIST_SQ &&
            evals[i].agreement > rival) {
            rival = evals[i].agreement;
        }
    }
    *out_win = win;
    *out_rival = rival;
}

static rot_status alloc_work_buffers(rot_motion_work *w) {
    uint32_t fw = w->fft_full.fw;
    uint32_t fh = w->fft_full.fh;
    size_t red_sz = (size_t)w->rw * w->rh;
    size_t cred_sz = (size_t)w->crw * w->crh;
    size_t spec_sz = (size_t)fh * w->fft_full.col_stride;
    size_t spat_sz = (size_t)fh * fw;
    uint32_t max_b = (fw / 2u) > fh ? (fw / 2u) : fh;
    size_t batch_sz = (size_t)max_b * 8u;

    w->red_a = calloc(red_sz > 0 ? red_sz : 1u, 1);
    w->red_b = calloc(red_sz > 0 ? red_sz : 1u, 1);
    w->rmask_a = calloc(red_sz > 0 ? red_sz : 1u, 1);
    w->rmask_b = calloc(red_sz > 0 ? red_sz : 1u, 1);
    w->cred_a = calloc(cred_sz > 0 ? cred_sz : 1u, 1);
    w->cred_b = calloc(cred_sz > 0 ? cred_sz : 1u, 1);
    w->cmask_a = calloc(cred_sz > 0 ? cred_sz : 1u, 1);
    w->cmask_b = calloc(cred_sz > 0 ? cred_sz : 1u, 1);
    w->spec_a_re = rot_motion_alloc_aligned(spec_sz * sizeof *w->spec_a_re);
    w->spec_a_im = rot_motion_alloc_aligned(spec_sz * sizeof *w->spec_a_im);
    w->spec_b_re = rot_motion_alloc_aligned(spec_sz * sizeof *w->spec_b_re);
    w->spec_b_im = rot_motion_alloc_aligned(spec_sz * sizeof *w->spec_b_im);
    w->spatial = rot_motion_alloc_aligned(spat_sz * sizeof *w->spatial);
    w->batch_re = rot_motion_alloc_aligned(batch_sz * sizeof *w->batch_re);
    w->batch_im = rot_motion_alloc_aligned(batch_sz * sizeof *w->batch_im);
    if (w->red_a == NULL || w->red_b == NULL || w->rmask_a == NULL || w->rmask_b == NULL || w->cred_a == NULL ||
        w->cred_b == NULL || w->cmask_a == NULL || w->cmask_b == NULL || w->spec_a_re == NULL || w->spec_a_im == NULL ||
        w->spec_b_re == NULL || w->spec_b_im == NULL || w->spatial == NULL || w->batch_re == NULL ||
        w->batch_im == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    return ROT_OK;
}

rot_status rot_motion_open(uint32_t width, uint32_t height, rot_motion_work **out) {
    if (out == NULL || width == 0 || height == 0) {
        return ROT_ERR_INVALID_ARG;
    }
    if (width > ROT_MOTION_MAX_DIM || height > ROT_MOTION_MAX_DIM) {
        return ROT_ERR_OVERFLOW;
    }

    uint32_t scale = 1u;
    uint32_t rw = 1u;
    uint32_t rh = 1u;
    if (width >= ROT_MOTION_BLOCK && height >= ROT_MOTION_BLOCK) {
        while (true) {
            rw = width / scale;
            rh = height / scale;
            uint32_t fw_try = next_pow2(rw);
            uint32_t fh_try = next_pow2(rh);
            bool fits_budget = (uint64_t)fw_try * fh_try <= 256u * 1024u;
            if (fits_budget && ((rw <= 640u && rh <= 640u) || rw <= 64u || rh <= 64u)) {
                break;
            }
            if (rw < 8u || rh < 8u) {
                break;
            }
            scale <<= 1u;
        }
    }

    rot_motion_work *w = calloc(1, sizeof *w);
    if (w == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    w->width = width;
    w->height = height;
    w->scale = scale;
    w->rw = rw;
    w->rh = rh;
    w->crw = w->rw / 2u;
    w->crh = w->rh / 2u;
    uint32_t ov_w = (uint32_t)((double)width * 0.14);
    uint32_t ov_h = (uint32_t)((double)height * 0.14);
    w->min_ov_w = ov_w > ROT_MOTION_BLOCK ? ov_w : ROT_MOTION_BLOCK;
    w->min_ov_h = ov_h > ROT_MOTION_BLOCK ? ov_h : ROT_MOTION_BLOCK;
    if (w->min_ov_w > width) {
        w->min_ov_w = width;
    }
    if (w->min_ov_h > height) {
        w->min_ov_h = height;
    }

    uint32_t fw = next_pow2(w->rw);
    uint32_t fh = next_pow2(w->rh);
    rot_status st = rot_motion_fft2d_init(fw, fh, &w->fft_full);
    if (st == ROT_OK && w->crw >= 16u && w->crh >= 16u && (uint64_t)fw * fh >= 256u * 256u) {
        st = rot_motion_fft2d_init(next_pow2(w->crw), next_pow2(w->crh), &w->fft_coarse);
        if (st == ROT_OK) {
            w->has_coarse_fft = true;
        }
    }
    if (st == ROT_OK) {
        st = alloc_work_buffers(w);
    }
    if (st != ROT_OK) {
        rot_motion_close(w);
        return st;
    }
    *out = w;
    return ROT_OK;
}

void rot_motion_close(rot_motion_work *work) {
    if (work == NULL) {
        return;
    }
    rot_motion_fft2d_deinit(&work->fft_full);
    rot_motion_fft2d_deinit(&work->fft_coarse);
    free(work->red_a);
    free(work->red_b);
    free(work->rmask_a);
    free(work->rmask_b);
    free(work->cred_a);
    free(work->cred_b);
    free(work->cmask_a);
    free(work->cmask_b);
    free(work->spec_a_re);
    free(work->spec_a_im);
    free(work->spec_b_re);
    free(work->spec_b_im);
    free(work->spatial);
    free(work->batch_re);
    free(work->batch_im);
    free(work);
}

void rot_motion_clear_target(rot_motion_work *work) {
    if (work == NULL) {
        return;
    }
    work->target_active = false;
    work->target_has_detail = false;
    work->target_spec_ready = false;
    work->target_coarse_ready = false;
    work->target_mask_empty = true;
    work->target_luma_h0 = 0u;
    work->target_luma_h1 = 0u;
    work->target_mask_h0 = 0u;
    work->target_mask_h1 = 0u;
}

void rot_motion_prepare_target(rot_motion_work *work, const rot_plane *b, const uint8_t *b_mask) {
    if (work == NULL) {
        return;
    }
    rot_motion_clear_target(work);
    if (b == NULL || b->luma == NULL || b->width != work->width || b->height != work->height) {
        return;
    }
    size_t plane_n = (size_t)work->width * work->height;
    (void)fingerprint_bytes(b->luma, plane_n, &work->target_luma_h0, &work->target_luma_h1);
    bool m_empty = true;
    if (b_mask != NULL) {
        m_empty = fingerprint_bytes(b_mask, plane_n, &work->target_mask_h0, &work->target_mask_h1);
    }
    work->target_mask_empty = m_empty;
    const uint8_t *eff_mask = m_empty ? NULL : b_mask;
    bool detail = view_has_detail(b, eff_mask);
    work->target_active = true;
    work->target_has_detail = detail;
    if (!detail) {
        return;
    }
    prepare_reduced_one(work, b->luma, eff_mask, work->red_b, work->rmask_b);
    rot_motion_fft_plane(work, &work->fft_full, work->red_b, eff_mask != NULL ? work->rmask_b : NULL, work->rw,
                         work->rh, work->spec_b_re, work->spec_b_im);
    work->target_spec_ready = true;
}

static bool probe_cached_target(const rot_motion_work *work, const rot_plane *b, const uint8_t **b_mask_io,
                                size_t plane_n) {
    const uint8_t *b_mask = *b_mask_io;
    if (!work->target_active) {
        if (b_mask != NULL && mask_is_empty(b_mask, plane_n)) {
            *b_mask_io = NULL;
        }
        return false;
    }
    uint64_t lh0 = 0u;
    uint64_t lh1 = 0u;
    (void)fingerprint_bytes(b->luma, plane_n, &lh0, &lh1);
    bool luma_match = lh0 == work->target_luma_h0 && lh1 == work->target_luma_h1;
    bool mask_match = false;
    if (b_mask == NULL) {
        mask_match = work->target_mask_empty;
    } else {
        uint64_t mh0 = 0u;
        uint64_t mh1 = 0u;
        bool m_empty = fingerprint_bytes(b_mask, plane_n, &mh0, &mh1);
        if (m_empty) {
            *b_mask_io = NULL;
            mask_match = work->target_mask_empty;
        } else {
            mask_match = !work->target_mask_empty && mh0 == work->target_mask_h0 && mh1 == work->target_mask_h1;
        }
    }
    return luma_match && mask_match;
}

rot_status rot_motion_estimate(rot_motion_work *work, const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                               const uint8_t *b_mask, const rot_motion_hint *hint, rot_motion *out) {
    if (work == NULL || a == NULL || b == NULL || out == NULL || a->luma == NULL || b->luma == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (a->width != work->width || a->height != work->height || b->width != work->width || b->height != work->height) {
        rot_motion_clear_target(work);
        return ROT_ERR_INVALID_ARG;
    }
    if (hint != NULL && (!isfinite(hint->x) || !isfinite(hint->y) || !isfinite(hint->radius) || hint->radius < 0.0)) {
        return ROT_ERR_INVALID_ARG;
    }

    size_t plane_n = (size_t)work->width * work->height;
    if (a_mask != NULL && mask_is_empty(a_mask, plane_n)) {
        a_mask = NULL;
    }

    bool target_hit = probe_cached_target(work, b, &b_mask, plane_n);

    if (!view_has_detail(a, a_mask)) {
        return ROT_ERR_EMPTY;
    }
    if (target_hit) {
        if (!work->target_has_detail) {
            return ROT_ERR_EMPTY;
        }
    } else if (!view_has_detail(b, b_mask)) {
        return ROT_ERR_EMPTY;
    }

    prepare_reduced_one(work, a->luma, a_mask, work->red_a, work->rmask_a);
    if (!target_hit) {
        rot_motion_clear_target(work);
        prepare_reduced_one(work, b->luma, b_mask, work->red_b, work->rmask_b);
    }

    rot_motion_eval win = {0};
    double rival = 0.0;
    bool used_hint = false;
    if (hint != NULL) {
        used_hint = search_near_hint(work, a, a_mask, b, b_mask, hint, target_hit, &win, &rival);
    }
    if (!used_hint) {
        search_full(work, a, a_mask, b, b_mask, target_hit, &win, &rival);
    }

    *out = (rot_motion){
        .x = win.x,
        .y = win.y,
        .agreement = rot_motion_clamp_d(win.agreement, 0.0, 1.0),
        .rival = rot_motion_clamp_d(rival, 0.0, 1.0),
        .blocks = win.blocks,
    };
    return ROT_OK;
}
