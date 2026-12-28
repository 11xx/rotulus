#include "engine/plane.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__)
#include <immintrin.h>
#endif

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

/* Inside a ROT_AVX2_CLONES function only inlined code is compiled for AVX2. */
#define ROT_ALWAYS_INLINE static inline __attribute__((always_inline))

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

typedef struct row_hash {
    uint64_t sum; /* of every pixel times (x & 255) + 1 */
    uint64_t mix; /* exclusive or of every pixel shifted left by (x & 7) * 5 */
} row_hash;

static void luma_hash_pixels(const uint8_t *restrict row, uint8_t *restrict out, uint32_t x0, uint32_t width, bool bgr,
                             row_hash *restrict h) {
    for (uint32_t x = x0; x < width; ++x) {
        uint32_t px;
        memcpy(&px, row + (size_t)x * 4U, sizeof px);
        uint32_t rgb = bgr ? rot_pixel_swap(px) : px & 0x00FFFFFFU;
        out[x] = (uint8_t)rot_pixel_luma(px, bgr);
        h->sum += (uint64_t)rgb * ((x & 255U) + 1U);
        h->mix ^= (uint64_t)rgb << ((x & 7U) * 5U);
    }
}

static row_hash luma_hash_row(const uint8_t *restrict row, uint8_t *restrict out, uint32_t width, bool bgr) {
    row_hash h = {0};
    luma_hash_pixels(row, out, 0U, width, bgr, &h);
    return h;
}

#if ROT_HAVE_X86_AVX2
/* Eight pixels a step, so lane k sees every pixel whose x & 7 is k and the shifts wait until the row ends. */
__attribute__((target("avx2"))) static row_hash luma_hash_row_avx2(const uint8_t *restrict row, uint8_t *restrict out,
                                                                   uint32_t width, bool bgr) {
    const __m256i outer_weight = _mm256_set1_epi32(bgr ? (77 * 65536) + 29 : (29 * 65536) + 77);
    const __m256i order =
        _mm256_broadcastsi128_si256(bgr ? _mm_setr_epi8(2, 1, 0, -1, 6, 5, 4, -1, 10, 9, 8, -1, 14, 13, 12, -1)
                                        : _mm_setr_epi8(0, 1, 2, -1, 4, 5, 6, -1, 8, 9, 10, -1, 12, 13, 14, -1));
    const __m256i second_bytes = _mm256_set1_epi32(0x0D090501);
    const __m256i lane = _mm256_setr_epi32(1, 2, 3, 4, 5, 6, 7, 8);
    __m256i sums = _mm256_setzero_si256();
    __m256i mixes = _mm256_setzero_si256();
    uint32_t x = 0U;
    for (; x + 8U <= width; x += 8U) {
        __m256i px = _mm256_loadu_si256((const __m256i *)(const void *)(row + (size_t)x * 4U));
        __m256i outer = _mm256_madd_epi16(_mm256_and_si256(px, _mm256_set1_epi32(0x00FF00FF)), outer_weight);
        __m256i green = _mm256_and_si256(_mm256_srli_epi32(px, 8), _mm256_set1_epi32(0xFF));
        __m256i luma = _mm256_add_epi32(outer, _mm256_mullo_epi16(green, _mm256_set1_epi32(150)));
        luma = _mm256_shuffle_epi8(luma, second_bytes);
        _mm_storel_epi64((__m128i *)(void *)(out + x),
                         _mm_unpacklo_epi32(_mm256_castsi256_si128(luma), _mm256_extracti128_si256(luma, 1)));
        __m256i rgb = _mm256_shuffle_epi8(px, order);
        __m256i weight = _mm256_add_epi32(lane, _mm256_set1_epi32((int)(x & 255U)));
        sums = _mm256_add_epi64(sums, _mm256_mul_epu32(rgb, weight));
        sums = _mm256_add_epi64(sums, _mm256_mul_epu32(_mm256_srli_epi64(rgb, 32), _mm256_srli_epi64(weight, 32)));
        mixes = _mm256_xor_si256(mixes, rgb);
    }
    uint64_t sum[4];
    uint32_t mix[8];
    memcpy(sum, &sums, sizeof sum);
    memcpy(mix, &mixes, sizeof mix);
    row_hash h = {.sum = sum[0] + sum[1] + sum[2] + sum[3]};
    for (uint32_t k = 0U; k < 8U; ++k) {
        h.mix ^= (uint64_t)mix[k] << (k * 5U);
    }
    luma_hash_pixels(row, out, x, width, bgr, &h);
    return h;
}
#endif

ROT_ALWAYS_INLINE void luma_rows(const rot_frame *frame, uint8_t *restrict dst, bool bgr) {
    for (uint32_t y = 0; y < frame->height; ++y) {
        const uint8_t *row = frame->pixels + (size_t)y * frame->stride;
        uint8_t *restrict out = dst + (size_t)y * frame->width;
        for (uint32_t x = 0; x < frame->width; ++x) {
            uint32_t px;
            memcpy(&px, row + (size_t)x * 4U, sizeof px);
            out[x] = (uint8_t)rot_pixel_luma(px, bgr);
        }
    }
}

ROT_AVX2_CLONES
static void luma_frame(const rot_frame *frame, uint8_t *restrict dst) {
    if (frame->bgr) {
        luma_rows(frame, dst, true);
    } else {
        luma_rows(frame, dst, false);
    }
}

void rot_plane_from_frame(const rot_frame *frame, rot_plane *dst) {
    assert(frame != NULL);
    assert(dst != NULL);
    assert(frame->pixels != NULL);
    assert(dst->luma != NULL);
    assert(frame->width == dst->width);
    assert(frame->height == dst->height);
    assert((uint64_t)frame->stride >= (uint64_t)frame->width * 4U);

    luma_frame(frame, dst->luma);
}

rot_status rot_plane_from_frame_hashed(const rot_frame *frame, rot_plane *dst, uint64_t *out_hash_a,
                                       uint64_t *out_hash_b) {
    if (frame == NULL || dst == NULL || out_hash_a == NULL || out_hash_b == NULL || frame->pixels == NULL ||
        dst->luma == NULL || frame->width == 0 || frame->height == 0 || frame->width != dst->width ||
        frame->height != dst->height || (uint64_t)frame->stride < (uint64_t)frame->width * 4U) {
        return ROT_ERR_INVALID_ARG;
    }

    row_hash (*hash_row)(const uint8_t *restrict, uint8_t *restrict, uint32_t, bool) = luma_hash_row;
#if ROT_HAVE_X86_AVX2
    if (__builtin_cpu_supports("avx2") != 0) {
        hash_row = luma_hash_row_avx2;
    }
#endif
    uint64_t ha = UINT64_C(0xcbf29ce484222325);
    uint64_t hb = UINT64_C(0x9e3779b97f4a7c15);
    for (uint32_t y = 0; y < frame->height; ++y) {
        row_hash h = hash_row(frame->pixels + (size_t)y * frame->stride, dst->luma + (size_t)y * frame->width,
                              frame->width, frame->bgr);
        ha = (ha ^ h.sum) * UINT64_C(0x100000001b3);
        hb = (hb ^ h.mix ^ ((uint64_t)y << 32)) * UINT64_C(0xbf58476d1ce4e5b9);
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

ROT_ALWAYS_INLINE void score_block(rot_agreement *agg, block_stats s) {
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

#if defined(__SSE2__)
static inline uint32_t add_lanes(__m128i v) {
    v = _mm_add_epi32(v, _mm_shuffle_epi32(v, _MM_SHUFFLE(1, 0, 3, 2)));
    return (uint32_t)_mm_cvtsi128_si32(_mm_add_epi32(v, _mm_shuffle_epi32(v, _MM_SHUFFLE(2, 3, 0, 1))));
}

static inline __m128i load_row(const uint8_t *p, size_t offset) {
    return _mm_loadu_si128((const __m128i *)(const void *)(p + offset));
}
#endif

ROT_ALWAYS_INLINE block_mask_state mask_block_any(const uint8_t *mask, uint32_t stride, uint32_t bw, uint32_t bh) {
    if (mask == NULL) {
        return MASK_NONE;
    }
#if defined(__SSE2__)
    if (bw == ROT_BLOCK_SIZE) {
        const __m128i zero = _mm_setzero_si128();
        __m128i any = zero;
        __m128i usable = zero;
        for (uint32_t r = 0; r < bh; ++r) {
            __m128i row = load_row(mask, (size_t)r * stride);
            any = _mm_or_si128(any, row);
            usable = _mm_or_si128(usable, _mm_cmpeq_epi8(row, zero));
        }
        if (_mm_movemask_epi8(usable) == 0) {
            return MASK_ALL;
        }
        return _mm_movemask_epi8(_mm_cmpeq_epi8(any, zero)) == 0xFFFF ? MASK_NONE : MASK_PARTIAL;
    }
#endif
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

ROT_ALWAYS_INLINE block_stats sum_block_masked(const uint8_t *pa, const uint8_t *ma, uint32_t a_stride,
                                               const uint8_t *pb, const uint8_t *mb, uint32_t b_stride, uint32_t bw,
                                               uint32_t bh) {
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

#if defined(__SSE2__)
/* What sum_block_masked returns for a block sixteen pixels wide. */
ROT_ALWAYS_INLINE block_stats sum_block_wide(const uint8_t *pa, const uint8_t *ma, uint32_t a_stride, const uint8_t *pb,
                                             const uint8_t *mb, uint32_t b_stride, uint32_t bh) {
    const __m128i zero = _mm_setzero_si128();
    __m128i dropped = zero;
    __m128i equal = zero;
    __m128i sa = zero;
    __m128i sb = zero;
    __m128i saa = zero;
    __m128i sbb = zero;
    __m128i sab = zero;
    for (uint32_t r = 0; r < bh; ++r) {
        size_t oa = (size_t)r * a_stride;
        size_t ob = (size_t)r * b_stride;
        __m128i va = load_row(pa, oa);
        __m128i vb = load_row(pb, ob);
        __m128i same = _mm_cmpeq_epi8(va, vb);
        if (ma != NULL || mb != NULL) {
            __m128i mask = _mm_or_si128(ma != NULL ? load_row(ma, oa) : zero, mb != NULL ? load_row(mb, ob) : zero);
            __m128i keep = _mm_cmpeq_epi8(mask, zero);
            va = _mm_and_si128(va, keep);
            vb = _mm_and_si128(vb, keep);
            same = _mm_and_si128(same, keep);
            dropped = _mm_add_epi8(dropped, _mm_andnot_si128(keep, _mm_set1_epi8(1)));
        }
        equal = _mm_sub_epi8(equal, same);
        sa = _mm_add_epi32(sa, _mm_sad_epu8(va, zero));
        sb = _mm_add_epi32(sb, _mm_sad_epu8(vb, zero));
        __m128i al = _mm_unpacklo_epi8(va, zero);
        __m128i ah = _mm_unpackhi_epi8(va, zero);
        __m128i bl = _mm_unpacklo_epi8(vb, zero);
        __m128i bh16 = _mm_unpackhi_epi8(vb, zero);
        saa = _mm_add_epi32(saa, _mm_add_epi32(_mm_madd_epi16(al, al), _mm_madd_epi16(ah, ah)));
        sbb = _mm_add_epi32(sbb, _mm_add_epi32(_mm_madd_epi16(bl, bl), _mm_madd_epi16(bh16, bh16)));
        sab = _mm_add_epi32(sab, _mm_add_epi32(_mm_madd_epi16(al, bl), _mm_madd_epi16(ah, bh16)));
    }
    return (block_stats){
        .usable = ROT_BLOCK_SIZE * bh - add_lanes(_mm_sad_epu8(dropped, zero)),
        .equal = add_lanes(_mm_sad_epu8(equal, zero)),
        .sum_a = add_lanes(sa),
        .sum_b = add_lanes(sb),
        .sum_aa = add_lanes(saa),
        .sum_bb = add_lanes(sbb),
        .sum_ab = add_lanes(sab),
    };
}
#endif

ROT_ALWAYS_INLINE void compare_block(rot_agreement *agg, const uint8_t *pa, const uint8_t *ma, uint32_t a_stride,
                                     const uint8_t *pb, const uint8_t *mb, uint32_t b_stride, uint32_t bw,
                                     uint32_t bh) {
#if defined(__SSE2__)
    if (bw == ROT_BLOCK_SIZE) {
        score_block(agg, sum_block_wide(pa, ma, a_stride, pb, mb, b_stride, bh));
        return;
    }
#endif
    score_block(agg, sum_block_masked(pa, ma, a_stride, pb, mb, b_stride, bw, bh));
}

ROT_ALWAYS_INLINE rot_agreement compare_blocks(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                                               const uint8_t *b_mask, uint32_t ax0, uint32_t ay0, uint32_t ax1,
                                               uint32_t ay1, int32_t dx, int32_t dy, double min_ratio, bool has_mask) {
    rot_agreement agg = {0};
    const uint32_t blocks_across = (ax1 - 1U) / ROT_BLOCK_SIZE - ax0 / ROT_BLOCK_SIZE + 1U;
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
                compare_block(&agg, pa, NULL, a->width, pb, NULL, b->width, bw, bh);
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
                compare_block(&agg, pa, NULL, a->width, pb, NULL, b->width, bw, bh);
            } else {
                const uint8_t *eff_ma = sa == MASK_NONE ? NULL : ma;
                const uint8_t *eff_mb = sb == MASK_NONE ? NULL : mb;
                compare_block(&agg, pa, eff_ma, a->width, pb, eff_mb, b->width, bw, bh);
            }
        }
        /* Even if every block to come were equal, the share could not reach min_ratio. */
        double left = (double)((ay1 - y1 + ROT_BLOCK_SIZE - 1U) / ROT_BLOCK_SIZE) * blocks_across;
        if ((double)agg.equal + left < (min_ratio - 1e-9) * ((double)agg.textured + left)) {
            return (rot_agreement){0};
        }
    }
    return agg;
}

ROT_AVX2_CLONES
static rot_agreement compare_unmasked(const rot_plane *a, const rot_plane *b, uint32_t ax0, uint32_t ay0, uint32_t ax1,
                                      uint32_t ay1, int32_t dx, int32_t dy, double min_ratio) {
    return compare_blocks(a, NULL, b, NULL, ax0, ay0, ax1, ay1, dx, dy, min_ratio, false);
}

ROT_AVX2_CLONES
static rot_agreement compare_masked(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                                    const uint8_t *b_mask, uint32_t ax0, uint32_t ay0, uint32_t ax1, uint32_t ay1,
                                    int32_t dx, int32_t dy, double min_ratio) {
    return compare_blocks(a, a_mask, b, b_mask, ax0, ay0, ax1, ay1, dx, dy, min_ratio, true);
}

rot_agreement rot_plane_compare(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b, const uint8_t *b_mask,
                                int32_t dx, int32_t dy) {
    return rot_plane_compare_above(a, a_mask, b, b_mask, dx, dy, 0.0);
}

rot_agreement rot_plane_compare_above(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                                      const uint8_t *b_mask, int32_t dx, int32_t dy, double min_ratio) {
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
        return compare_unmasked(a, b, (uint32_t)ax0, (uint32_t)ay0, (uint32_t)ax1, (uint32_t)ay1, dx, dy, min_ratio);
    }
    return compare_masked(a, a_mask, b, b_mask, (uint32_t)ax0, (uint32_t)ay0, (uint32_t)ax1, (uint32_t)ay1, dx, dy,
                          min_ratio);
}
