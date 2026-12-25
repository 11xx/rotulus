#include "engine/plane.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#ifndef ROT_HAVE_X86_AVX2
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define ROT_HAVE_X86_AVX2 1
#else
#define ROT_HAVE_X86_AVX2 0
#endif
#endif

#if defined(__has_attribute)
#define ROT_HAS_TARGET_CLONES __has_attribute(target_clones)
#else
#define ROT_HAS_TARGET_CLONES 0
#endif

#if ROT_HAVE_X86_AVX2 && defined(__x86_64__) && defined(__GLIBC__) && !defined(__EMSCRIPTEN__) &&                      \
    (ROT_HAS_TARGET_CLONES || (defined(__GNUC__) && !defined(__clang__)))
#define ROT_AVX2_CLONES __attribute__((target_clones("avx2", "default")))
#else
#define ROT_AVX2_CLONES
#endif

enum {
    ROT_BLOCK_SIZE = 16,
    ROT_BLOCK_MIN_USABLE = 128,
    /* Standard deviation strictly above 3 brightness steps (variance > 9). */
    ROT_DETAIL_VAR_THRESHOLD = 9,
};

typedef enum block_mask_state {
    MASK_NONE = 0,
    MASK_PARTIAL,
    MASK_ALL,
} block_mask_state;

typedef struct block_stats {
    uint32_t usable;
    uint32_t equal;
    uint32_t sum_a;
    uint32_t sum_b;
    uint32_t sum_aa;
    uint32_t sum_bb;
    uint32_t sum_ab;
} block_stats;

rot_status rot_plane_alloc(uint32_t width, uint32_t height, rot_plane *out) {
    if (out == NULL || width == 0 || height == 0) {
        return ROT_ERR_INVALID_ARG;
    }
    if ((size_t)width > SIZE_MAX / (size_t)height) {
        return ROT_ERR_OVERFLOW;
    }
    size_t total = (size_t)width * (size_t)height;
    uint8_t *buf = calloc(1, total);
    if (buf == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    *out = (rot_plane){
        .width = width,
        .height = height,
        .luma = buf,
    };
    return ROT_OK;
}

void rot_plane_free(rot_plane *plane) {
    if (plane == NULL) {
        return;
    }
    free(plane->luma);
    *plane = (rot_plane){0};
}

static inline void luma_rows_core(const uint8_t *restrict src, size_t stride, uint8_t *restrict dst, uint32_t width,
                                  uint32_t height, uint32_t r_idx, uint32_t b_idx, bool do_hash,
                                  uint64_t *restrict out_a, uint64_t *restrict out_b) {
    uint64_t ha = UINT64_C(0xcbf29ce484222325);
    uint64_t hb = UINT64_C(0x9e3779b97f4a7c15);
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *restrict row = src + (size_t)y * stride;
        uint8_t *restrict out = dst + (size_t)y * width;
        uint64_t rsum = 0U;
        uint64_t rxor = 0U;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t *p = row + (size_t)x * 4U;
            uint32_t r = p[r_idx];
            uint32_t g = p[1];
            uint32_t b = p[b_idx];
            out[x] = (uint8_t)((77U * r + 150U * g + 29U * b) >> 8);
            if (do_hash) {
                uint32_t rgb = r | (g << 8) | (b << 16);
                rsum += (uint64_t)rgb * ((uint64_t)(x & 255U) + 1U);
                rxor ^= (uint64_t)rgb << ((x & 7U) * 5U);
            }
        }
        if (do_hash) {
            ha = (ha ^ rsum) * UINT64_C(0x100000001b3);
            hb = (hb ^ rxor ^ ((uint64_t)y << 32)) * UINT64_C(0xbf58476d1ce4e5b9);
        }
    }
    if (do_hash) {
        *out_a = ha;
        *out_b = hb;
    }
}

ROT_AVX2_CLONES
static void luma_rows_rgb(const uint8_t *restrict src, size_t stride, uint8_t *restrict dst, uint32_t width,
                          uint32_t height) {
    luma_rows_core(src, stride, dst, width, height, 0U, 2U, false, NULL, NULL);
}

ROT_AVX2_CLONES
static void luma_rows_bgr(const uint8_t *restrict src, size_t stride, uint8_t *restrict dst, uint32_t width,
                          uint32_t height) {
    luma_rows_core(src, stride, dst, width, height, 2U, 0U, false, NULL, NULL);
}

ROT_AVX2_CLONES
static void luma_hash_rows_rgb(const uint8_t *restrict src, size_t stride, uint8_t *restrict dst, uint32_t width,
                               uint32_t height, uint64_t *restrict out_a, uint64_t *restrict out_b) {
    luma_rows_core(src, stride, dst, width, height, 0U, 2U, true, out_a, out_b);
}

ROT_AVX2_CLONES
static void luma_hash_rows_bgr(const uint8_t *restrict src, size_t stride, uint8_t *restrict dst, uint32_t width,
                               uint32_t height, uint64_t *restrict out_a, uint64_t *restrict out_b) {
    luma_rows_core(src, stride, dst, width, height, 2U, 0U, true, out_a, out_b);
}

void rot_plane_from_frame(const rot_frame *frame, rot_plane *dst) {
    assert(frame != NULL);
    assert(dst != NULL);
    assert(frame->pixels != NULL);
    assert(dst->luma != NULL);
    assert(frame->width == dst->width);
    assert(frame->height == dst->height);
    assert((uint64_t)frame->stride >= (uint64_t)frame->width * 4U);

    if (frame->bgr) {
        luma_rows_bgr(frame->pixels, frame->stride, dst->luma, frame->width, frame->height);
    } else {
        luma_rows_rgb(frame->pixels, frame->stride, dst->luma, frame->width, frame->height);
    }
}

rot_status rot_plane_from_frame_hashed(const rot_frame *frame, rot_plane *dst, uint64_t *out_hash_a,
                                       uint64_t *out_hash_b) {
    if (frame == NULL || dst == NULL || out_hash_a == NULL || out_hash_b == NULL || frame->pixels == NULL ||
        dst->luma == NULL || frame->width == 0 || frame->height == 0 || frame->width != dst->width ||
        frame->height != dst->height || (uint64_t)frame->stride < (uint64_t)frame->width * 4U) {
        return ROT_ERR_INVALID_ARG;
    }

    uint64_t ha = 0U;
    uint64_t hb = 0U;
    if (frame->bgr) {
        luma_hash_rows_bgr(frame->pixels, frame->stride, dst->luma, frame->width, frame->height, &ha, &hb);
    } else {
        luma_hash_rows_rgb(frame->pixels, frame->stride, dst->luma, frame->width, frame->height, &ha, &hb);
    }
    *out_hash_a = ha;
    *out_hash_b = hb;
    return ROT_OK;
}

bool rot_plane_equal(const rot_plane *a, const rot_plane *b) {
    if (a == NULL || b == NULL) {
        return false;
    }
    if (a->width != b->width || a->height != b->height) {
        return false;
    }
    if (a->width == 0 || a->height == 0) {
        return true;
    }
    if (a->luma == NULL || b->luma == NULL) {
        return false;
    }
    if (a->luma == b->luma) {
        return true;
    }
    if ((size_t)a->width > SIZE_MAX / (size_t)a->height) {
        return false;
    }
    return memcmp(a->luma, b->luma, (size_t)a->width * (size_t)a->height) == 0;
}

static inline void score_block(rot_agreement *agg, block_stats s) {
    agg->overlap += s.usable;
    if (s.usable < ROT_BLOCK_MIN_USABLE) {
        return;
    }
    uint64_t n = s.usable;
    uint64_t threshold = (uint64_t)ROT_DETAIL_VAR_THRESHOLD * n * n;
    uint64_t va = n * (uint64_t)s.sum_aa - (uint64_t)s.sum_a * (uint64_t)s.sum_a;
    if (s.equal == s.usable) {
        if (va > threshold) {
            agg->textured++;
            agg->equal++;
            agg->alike++;
        }
        return;
    }
    uint64_t vb = n * (uint64_t)s.sum_bb - (uint64_t)s.sum_b * (uint64_t)s.sum_b;
    bool detail_a = va > threshold;
    bool detail_b = vb > threshold;
    if (!detail_a && !detail_b) {
        return;
    }
    agg->textured++;
    if (!detail_a || !detail_b) {
        return;
    }
    if (s.equal * 16U >= s.usable * 15U) {
        agg->equal++;
    }
    int64_t cab = (int64_t)(n * (uint64_t)s.sum_ab) - (int64_t)((uint64_t)s.sum_a * (uint64_t)s.sum_b);
    if (cab > 0) {
        double dc = (double)cab;
        double dva = (double)va;
        double dvb = (double)vb;
        if (25.0 * dc * dc >= 9.0 * dva * dvb) {
            agg->alike++;
        }
    }
}

static inline block_stats sum_block_full(const uint8_t *pa, uint32_t a_stride, const uint8_t *pb, uint32_t b_stride) {
    uint16_t lane_a[ROT_BLOCK_SIZE] = {0};
    uint16_t lane_b[ROT_BLOCK_SIZE] = {0};
    uint16_t lane_eq[ROT_BLOCK_SIZE] = {0};
    uint32_t lane_aa[ROT_BLOCK_SIZE] = {0};
    uint32_t lane_bb[ROT_BLOCK_SIZE] = {0};
    uint32_t lane_ab[ROT_BLOCK_SIZE] = {0};

    for (uint32_t r = 0; r < ROT_BLOCK_SIZE; ++r) {
        const uint8_t *ra = pa + (size_t)r * a_stride;
        const uint8_t *rb = pb + (size_t)r * b_stride;
        for (uint32_t c = 0; c < ROT_BLOCK_SIZE; ++c) {
            uint16_t va = ra[c];
            uint16_t vb = rb[c];
            lane_a[c] = (uint16_t)(lane_a[c] + va);
            lane_b[c] = (uint16_t)(lane_b[c] + vb);
            lane_eq[c] = (uint16_t)(lane_eq[c] + (uint16_t)(va == vb));
            lane_aa[c] += (uint32_t)va * (uint32_t)va;
            lane_bb[c] += (uint32_t)vb * (uint32_t)vb;
            lane_ab[c] += (uint32_t)va * (uint32_t)vb;
        }
    }

    uint32_t sa = 0;
    uint32_t sb = 0;
    uint32_t saa = 0;
    uint32_t sbb = 0;
    uint32_t sab = 0;
    uint32_t eq = 0;
    for (uint32_t c = 0; c < ROT_BLOCK_SIZE; ++c) {
        sa += lane_a[c];
        sb += lane_b[c];
        eq += lane_eq[c];
        saa += lane_aa[c];
        sbb += lane_bb[c];
        sab += lane_ab[c];
    }
    return (block_stats){
        .usable = ROT_BLOCK_SIZE * ROT_BLOCK_SIZE,
        .equal = eq,
        .sum_a = sa,
        .sum_b = sb,
        .sum_aa = saa,
        .sum_bb = sbb,
        .sum_ab = sab,
    };
}

static inline block_stats sum_block_rect(const uint8_t *pa, uint32_t a_stride, const uint8_t *pb, uint32_t b_stride,
                                         uint32_t bw, uint32_t bh) {
    uint32_t sa = 0;
    uint32_t sb = 0;
    uint32_t saa = 0;
    uint32_t sbb = 0;
    uint32_t sab = 0;
    uint32_t eq = 0;
    for (uint32_t r = 0; r < bh; ++r) {
        const uint8_t *ra = pa + (size_t)r * a_stride;
        const uint8_t *rb = pb + (size_t)r * b_stride;
        for (uint32_t c = 0; c < bw; ++c) {
            uint32_t va = ra[c];
            uint32_t vb = rb[c];
            sa += va;
            sb += vb;
            saa += va * va;
            sbb += vb * vb;
            sab += va * vb;
            eq += (uint32_t)(va == vb);
        }
    }
    return (block_stats){
        .usable = bw * bh,
        .equal = eq,
        .sum_a = sa,
        .sum_b = sb,
        .sum_aa = saa,
        .sum_bb = sbb,
        .sum_ab = sab,
    };
}

static inline uint64_t has_zero_byte64(uint64_t w) {
    return (w - UINT64_C(0x0101010101010101)) & ~w & UINT64_C(0x8080808080808080);
}

static inline block_mask_state mask_block_any(const uint8_t *mask, uint32_t stride, uint32_t bw, uint32_t bh) {
    if (mask == NULL) {
        return MASK_NONE;
    }
    if (bw == ROT_BLOCK_SIZE) {
        uint64_t any_nz = 0;
        uint64_t any_z = 0;
        for (uint32_t r = 0; r < bh; ++r) {
            uint64_t lo = 0;
            uint64_t hi = 0;
            memcpy(&lo, mask + (size_t)r * stride, sizeof lo);
            memcpy(&hi, mask + (size_t)r * stride + 8U, sizeof hi);
            any_nz |= lo | hi;
            any_z |= has_zero_byte64(lo) | has_zero_byte64(hi);
            if (any_nz != 0 && any_z != 0) {
                return MASK_PARTIAL;
            }
        }
        return any_nz == 0 ? MASK_NONE : MASK_ALL;
    }
    bool any_nz = false;
    bool any_z = false;
    for (uint32_t r = 0; r < bh; ++r) {
        const uint8_t *row = mask + (size_t)r * stride;
        for (uint32_t c = 0; c < bw; ++c) {
            if (row[c] != 0) {
                any_nz = true;
            } else {
                any_z = true;
            }
            if (any_nz && any_z) {
                return MASK_PARTIAL;
            }
        }
    }
    return any_nz ? MASK_ALL : MASK_NONE;
}

static inline block_stats sum_block_masked(const uint8_t *pa, const uint8_t *ma, uint32_t a_stride, const uint8_t *pb,
                                           const uint8_t *mb, uint32_t b_stride, uint32_t bw, uint32_t bh) {
    uint32_t usable = 0;
    uint32_t sa = 0;
    uint32_t sb = 0;
    uint32_t saa = 0;
    uint32_t sbb = 0;
    uint32_t sab = 0;
    uint32_t eq = 0;
    for (uint32_t r = 0; r < bh; ++r) {
        const uint8_t *ra = pa + (size_t)r * a_stride;
        const uint8_t *rb = pb + (size_t)r * b_stride;
        const uint8_t *rma = ma != NULL ? ma + (size_t)r * a_stride : NULL;
        const uint8_t *rmb = mb != NULL ? mb + (size_t)r * b_stride : NULL;
        for (uint32_t c = 0; c < bw; ++c) {
            uint32_t masked = (rma != NULL ? (uint32_t)rma[c] : 0U) | (rmb != NULL ? (uint32_t)rmb[c] : 0U);
            uint32_t keep = (uint32_t)(masked == 0U);
            uint32_t va = keep ? (uint32_t)ra[c] : 0U;
            uint32_t vb = keep ? (uint32_t)rb[c] : 0U;
            usable += keep;
            sa += va;
            sb += vb;
            saa += va * va;
            sbb += vb * vb;
            sab += va * vb;
            eq += keep & (uint32_t)(ra[c] == rb[c]);
        }
    }
    return (block_stats){
        .usable = usable,
        .equal = eq,
        .sum_a = sa,
        .sum_b = sb,
        .sum_aa = saa,
        .sum_bb = sbb,
        .sum_ab = sab,
    };
}

static inline void score_unmasked_block(rot_agreement *agg, const uint8_t *pa, uint32_t a_stride, const uint8_t *pb,
                                        uint32_t b_stride, uint32_t bw, uint32_t bh) {
    if (bw == ROT_BLOCK_SIZE && bh == ROT_BLOCK_SIZE) {
        score_block(agg, sum_block_full(pa, a_stride, pb, b_stride));
    } else if (bw * bh < ROT_BLOCK_MIN_USABLE) {
        agg->overlap += (uint64_t)bw * bh;
    } else {
        score_block(agg, sum_block_rect(pa, a_stride, pb, b_stride, bw, bh));
    }
}

static inline rot_agreement compare_blocks(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                                           const uint8_t *b_mask, uint32_t ax0, uint32_t ay0, uint32_t ax1,
                                           uint32_t ay1, int32_t dx, int32_t dy, bool has_mask) {
    rot_agreement agg = {0};
    uint32_t by = (ay0 / ROT_BLOCK_SIZE) * ROT_BLOCK_SIZE;
    uint32_t y0 = 0;
    uint32_t y1 = 0;

    while (rot_plane_step_block(&by, ay0, ay1, &y0, &y1)) {
        uint32_t bh = y1 - y0;
        uint32_t by_off = (uint32_t)((int64_t)y0 - (int64_t)dy);
        uint32_t bx = (ax0 / ROT_BLOCK_SIZE) * ROT_BLOCK_SIZE;
        uint32_t x0 = 0;
        uint32_t x1 = 0;

        while (rot_plane_step_block(&bx, ax0, ax1, &x0, &x1)) {
            uint32_t bw = x1 - x0;
            uint32_t bx_off = (uint32_t)((int64_t)x0 - (int64_t)dx);
            size_t a_off = (size_t)y0 * a->width + x0;
            size_t b_off = (size_t)by_off * b->width + bx_off;
            const uint8_t *pa = a->luma + a_off;
            const uint8_t *pb = b->luma + b_off;

            if (!has_mask) {
                score_unmasked_block(&agg, pa, a->width, pb, b->width, bw, bh);
                continue;
            }
            const uint8_t *ma = a_mask != NULL ? a_mask + a_off : NULL;
            const uint8_t *mb = b_mask != NULL ? b_mask + b_off : NULL;
            block_mask_state sa = mask_block_any(ma, a->width, bw, bh);
            if (sa == MASK_ALL) {
                continue;
            }
            block_mask_state sb = mask_block_any(mb, b->width, bw, bh);
            if (sb == MASK_ALL) {
                continue;
            }
            if (sa == MASK_NONE && sb == MASK_NONE) {
                score_unmasked_block(&agg, pa, a->width, pb, b->width, bw, bh);
            } else {
                const uint8_t *eff_ma = sa == MASK_NONE ? NULL : ma;
                const uint8_t *eff_mb = sb == MASK_NONE ? NULL : mb;
                score_block(&agg, sum_block_masked(pa, eff_ma, a->width, pb, eff_mb, b->width, bw, bh));
            }
        }
    }
    return agg;
}

ROT_AVX2_CLONES
static rot_agreement compare_unmasked(const rot_plane *a, const rot_plane *b, uint32_t ax0, uint32_t ay0, uint32_t ax1,
                                      uint32_t ay1, int32_t dx, int32_t dy) {
    return compare_blocks(a, NULL, b, NULL, ax0, ay0, ax1, ay1, dx, dy, false);
}

ROT_AVX2_CLONES
static rot_agreement compare_masked(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                                    const uint8_t *b_mask, uint32_t ax0, uint32_t ay0, uint32_t ax1, uint32_t ay1,
                                    int32_t dx, int32_t dy) {
    return compare_blocks(a, a_mask, b, b_mask, ax0, ay0, ax1, ay1, dx, dy, true);
}

rot_agreement rot_plane_compare(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b, const uint8_t *b_mask,
                                int32_t dx, int32_t dy) {
    if (a == NULL || b == NULL || a->luma == NULL || b->luma == NULL || a->width == 0 || a->height == 0 ||
        b->width == 0 || b->height == 0) {
        return (rot_agreement){0};
    }

    int64_t ax0 = dx > 0 ? (int64_t)dx : 0;
    int64_t ay0 = dy > 0 ? (int64_t)dy : 0;
    int64_t b_right = (int64_t)b->width + (int64_t)dx;
    int64_t b_bottom = (int64_t)b->height + (int64_t)dy;
    int64_t ax1 = (int64_t)a->width < b_right ? (int64_t)a->width : b_right;
    int64_t ay1 = (int64_t)a->height < b_bottom ? (int64_t)a->height : b_bottom;

    if (ax0 >= ax1 || ay0 >= ay1) {
        return (rot_agreement){0};
    }

    if (a_mask == NULL && b_mask == NULL) {
        return compare_unmasked(a, b, (uint32_t)ax0, (uint32_t)ay0, (uint32_t)ax1, (uint32_t)ay1, dx, dy);
    }
    return compare_masked(a, a_mask, b, b_mask, (uint32_t)ax0, (uint32_t)ay0, (uint32_t)ax1, (uint32_t)ay1, dx, dy);
}
