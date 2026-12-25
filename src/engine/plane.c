#include "engine/plane.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) && defined(__GNUC__) && !defined(__clang__)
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

ROT_AVX2_CLONES
static void luma_rows_rgb(const uint8_t *src, size_t stride, uint8_t *dst, uint32_t width, uint32_t height) {
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *row = src + (size_t)y * stride;
        uint8_t *out = dst + (size_t)y * width;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t *p = row + (size_t)x * 4U;
            uint32_t luma = (77U * p[0] + 150U * p[1] + 29U * p[2]) >> 8;
            out[x] = (uint8_t)luma;
        }
    }
}

ROT_AVX2_CLONES
static void luma_rows_bgr(const uint8_t *src, size_t stride, uint8_t *dst, uint32_t width, uint32_t height) {
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *row = src + (size_t)y * stride;
        uint8_t *out = dst + (size_t)y * width;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t *p = row + (size_t)x * 4U;
            uint32_t luma = (29U * p[0] + 150U * p[1] + 77U * p[2]) >> 8;
            out[x] = (uint8_t)luma;
        }
    }
}

void rot_plane_from_frame(const rot_frame *frame, rot_plane *dst) {
    assert(frame != NULL);
    assert(dst != NULL);
    assert(frame->pixels != NULL);
    assert(dst->luma != NULL);
    assert(frame->width == dst->width);
    assert(frame->height == dst->height);
    assert(frame->stride >= (size_t)frame->width * 4U);

    if (frame->bgr) {
        luma_rows_bgr(frame->pixels, frame->stride, dst->luma, frame->width, frame->height);
    } else {
        luma_rows_rgb(frame->pixels, frame->stride, dst->luma, frame->width, frame->height);
    }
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

static inline bool mask_block_any(const uint8_t *mask, uint32_t stride, uint32_t bw, uint32_t bh) {
    if (mask == NULL) {
        return false;
    }
    if (bw == ROT_BLOCK_SIZE) {
        uint64_t acc = 0;
        for (uint32_t r = 0; r < bh; ++r) {
            uint64_t lo = 0;
            uint64_t hi = 0;
            memcpy(&lo, mask + (size_t)r * stride, sizeof lo);
            memcpy(&hi, mask + (size_t)r * stride + 8U, sizeof hi);
            acc |= lo | hi;
        }
        return acc != 0;
    }
    for (uint32_t r = 0; r < bh; ++r) {
        const uint8_t *row = mask + (size_t)r * stride;
        for (uint32_t c = 0; c < bw; ++c) {
            if (row[c] != 0) {
                return true;
            }
        }
    }
    return false;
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

ROT_AVX2_CLONES
static rot_agreement compare_unmasked(const rot_plane *a, const rot_plane *b, uint32_t ax0, uint32_t ay0, uint32_t ax1,
                                      uint32_t ay1, int32_t dx, int32_t dy) {
    rot_agreement agg = {0};
    uint32_t by_first = (ay0 / ROT_BLOCK_SIZE) * ROT_BLOCK_SIZE;
    uint32_t bx_first = (ax0 / ROT_BLOCK_SIZE) * ROT_BLOCK_SIZE;

    for (uint32_t by = by_first; by < ay1; by += ROT_BLOCK_SIZE) {
        uint32_t y0 = by < ay0 ? ay0 : by;
        uint32_t y1 = by + ROT_BLOCK_SIZE < ay1 ? by + ROT_BLOCK_SIZE : ay1;
        uint32_t bh = y1 - y0;
        uint32_t by_off = (uint32_t)((int64_t)y0 - (int64_t)dy);

        for (uint32_t bx = bx_first; bx < ax1; bx += ROT_BLOCK_SIZE) {
            uint32_t x0 = bx < ax0 ? ax0 : bx;
            uint32_t x1 = bx + ROT_BLOCK_SIZE < ax1 ? bx + ROT_BLOCK_SIZE : ax1;
            uint32_t bw = x1 - x0;
            uint32_t bx_off = (uint32_t)((int64_t)x0 - (int64_t)dx);

            const uint8_t *pa = a->luma + (size_t)y0 * a->width + x0;
            const uint8_t *pb = b->luma + (size_t)by_off * b->width + bx_off;

            if (bw == ROT_BLOCK_SIZE && bh == ROT_BLOCK_SIZE) {
                score_block(&agg, sum_block_full(pa, a->width, pb, b->width));
            } else if (bw * bh < ROT_BLOCK_MIN_USABLE) {
                agg.overlap += (uint64_t)bw * bh;
            } else {
                score_block(&agg, sum_block_rect(pa, a->width, pb, b->width, bw, bh));
            }
        }
    }
    return agg;
}

ROT_AVX2_CLONES
static rot_agreement compare_masked(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                                    const uint8_t *b_mask, uint32_t ax0, uint32_t ay0, uint32_t ax1, uint32_t ay1,
                                    int32_t dx, int32_t dy) {
    rot_agreement agg = {0};
    uint32_t by_first = (ay0 / ROT_BLOCK_SIZE) * ROT_BLOCK_SIZE;
    uint32_t bx_first = (ax0 / ROT_BLOCK_SIZE) * ROT_BLOCK_SIZE;

    for (uint32_t by = by_first; by < ay1; by += ROT_BLOCK_SIZE) {
        uint32_t y0 = by < ay0 ? ay0 : by;
        uint32_t y1 = by + ROT_BLOCK_SIZE < ay1 ? by + ROT_BLOCK_SIZE : ay1;
        uint32_t bh = y1 - y0;
        uint32_t by_off = (uint32_t)((int64_t)y0 - (int64_t)dy);

        for (uint32_t bx = bx_first; bx < ax1; bx += ROT_BLOCK_SIZE) {
            uint32_t x0 = bx < ax0 ? ax0 : bx;
            uint32_t x1 = bx + ROT_BLOCK_SIZE < ax1 ? bx + ROT_BLOCK_SIZE : ax1;
            uint32_t bw = x1 - x0;
            uint32_t bx_off = (uint32_t)((int64_t)x0 - (int64_t)dx);

            size_t a_off = (size_t)y0 * a->width + x0;
            size_t b_off = (size_t)by_off * b->width + bx_off;
            const uint8_t *pa = a->luma + a_off;
            const uint8_t *pb = b->luma + b_off;
            const uint8_t *ma = a_mask != NULL ? a_mask + a_off : NULL;
            const uint8_t *mb = b_mask != NULL ? b_mask + b_off : NULL;

            if (!mask_block_any(ma, a->width, bw, bh) && !mask_block_any(mb, b->width, bw, bh)) {
                if (bw == ROT_BLOCK_SIZE && bh == ROT_BLOCK_SIZE) {
                    score_block(&agg, sum_block_full(pa, a->width, pb, b->width));
                } else if (bw * bh < ROT_BLOCK_MIN_USABLE) {
                    agg.overlap += (uint64_t)bw * bh;
                } else {
                    score_block(&agg, sum_block_rect(pa, a->width, pb, b->width, bw, bh));
                }
            } else {
                score_block(&agg, sum_block_masked(pa, ma, a->width, pb, mb, b->width, bw, bh));
            }
        }
    }
    return agg;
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
