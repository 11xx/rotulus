#include "engine/plane.h"

#include "engine/crew.h"

#include <assert.h>
#include <stdatomic.h>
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

enum {
    HASH_ROWS = 1024, /* that are hashed before their hashes are put together */
};

typedef struct hash_job {
    const rot_frame *frame;
    rot_plane *dst;
    row_hash (*hash_row)(const uint8_t *restrict, uint8_t *restrict, uint32_t, bool);
    uint32_t y0;
    uint32_t rows;
    uint32_t parts;
    row_hash hashes[HASH_ROWS];
} hash_job;

static void hash_rows(void *context, uint32_t part) {
    hash_job *job = context;
    const rot_frame *frame = job->frame;
    uint32_t end = rot_crew_share(job->rows, job->parts, part + 1U);
    for (uint32_t r = rot_crew_share(job->rows, job->parts, part); r < end; ++r) {
        size_t y = (size_t)job->y0 + r;
        job->hashes[r] = job->hash_row(frame->pixels + y * frame->stride, job->dst->luma + y * frame->width,
                                       frame->width, frame->bgr);
    }
}

rot_status rot_plane_from_frame_hashed(const rot_frame *frame, rot_plane *dst, uint64_t *out_hash_a,
                                       uint64_t *out_hash_b) {
    if (frame == NULL || dst == NULL || out_hash_a == NULL || out_hash_b == NULL || frame->pixels == NULL ||
        dst->luma == NULL || frame->width == 0 || frame->height == 0 || frame->width != dst->width ||
        frame->height != dst->height || (uint64_t)frame->stride < (uint64_t)frame->width * 4U) {
        return ROT_ERR_INVALID_ARG;
    }

    hash_job job = {.frame = frame, .dst = dst, .hash_row = luma_hash_row};
#if ROT_HAVE_X86_AVX2
    if (__builtin_cpu_supports("avx2") != 0) {
        job.hash_row = luma_hash_row_avx2;
    }
#endif
    uint64_t ha = UINT64_C(0xcbf29ce484222325);
    uint64_t hb = UINT64_C(0x9e3779b97f4a7c15);
    for (job.y0 = 0U; job.y0 < frame->height; job.y0 += job.rows) {
        uint32_t left = frame->height - job.y0;
        job.rows = left < HASH_ROWS ? left : HASH_ROWS;
        job.parts = rot_crew_parts((uint64_t)job.rows * frame->width, job.rows);
        rot_crew_run(job.parts, hash_rows, &job);
        for (uint32_t r = 0U; r < job.rows; ++r) {
            row_hash h = job.hashes[r];
            ha = (ha ^ h.sum) * UINT64_C(0x100000001b3);
            hb = (hb ^ h.mix ^ ((uint64_t)(job.y0 + r) << 32)) * UINT64_C(0xbf58476d1ce4e5b9);
        }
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

/* Two blocks that lie on each other. The masks may be NULL. */
typedef struct block_pair {
    const uint8_t *a;
    const uint8_t *a_mask;
    const uint8_t *b;
    const uint8_t *b_mask;
    uint32_t a_stride;
    uint32_t b_stride;
    uint32_t width;
    uint32_t height;
} block_pair;

/* What is always needed. */
static inline void sum_first(const block_pair *p, block_stats *s) {
    for (uint32_t r = 0; r < p->height; ++r) {
        size_t oa = (size_t)r * p->a_stride;
        size_t ob = (size_t)r * p->b_stride;
        for (uint32_t c = 0; c < p->width; ++c) {
            uint32_t masked = (p->a_mask != NULL ? (uint32_t)p->a_mask[oa + c] : 0U) |
                              (p->b_mask != NULL ? (uint32_t)p->b_mask[ob + c] : 0U);
            uint32_t keep = (uint32_t)(masked == 0U);
            uint32_t va = keep != 0U ? (uint32_t)p->a[oa + c] : 0U;
            s->usable += keep;
            s->sum_a += va;
            s->sum_aa += va * va;
            s->equal += keep & (uint32_t)(p->a[oa + c] == p->b[ob + c]);
        }
    }
}

/* What is only needed where the blocks differ. */
static inline void sum_second(const block_pair *p, block_stats *s) {
    for (uint32_t r = 0; r < p->height; ++r) {
        size_t oa = (size_t)r * p->a_stride;
        size_t ob = (size_t)r * p->b_stride;
        for (uint32_t c = 0; c < p->width; ++c) {
            uint32_t masked = (p->a_mask != NULL ? (uint32_t)p->a_mask[oa + c] : 0U) |
                              (p->b_mask != NULL ? (uint32_t)p->b_mask[ob + c] : 0U);
            uint32_t va = masked == 0U ? (uint32_t)p->a[oa + c] : 0U;
            uint32_t vb = masked == 0U ? (uint32_t)p->b[ob + c] : 0U;
            s->sum_b += vb;
            s->sum_bb += vb * vb;
            s->sum_ab += va * vb;
        }
    }
}

#if ROT_HAVE_X86_AVX2
#define ROT_AVX2 __attribute__((target("avx2")))

ROT_AVX2 static inline uint32_t add_lanes(__m256i v) {
    __m128i half = _mm_add_epi32(_mm256_castsi256_si128(v), _mm256_extracti128_si256(v, 1));
    half = _mm_add_epi32(half, _mm_shuffle_epi32(half, _MM_SHUFFLE(1, 0, 3, 2)));
    return (uint32_t)_mm_cvtsi128_si32(_mm_add_epi32(half, _mm_shuffle_epi32(half, _MM_SHUFFLE(2, 3, 0, 1))));
}

/* Sixteen pixels of a row and of the next one, which is all zero where there is none. */
ROT_AVX2 static inline __m256i load_rows(const uint8_t *p, uint32_t stride, bool both) {
    __m256i rows = _mm256_zextsi128_si256(_mm_loadu_si128((const __m128i *)(const void *)p));
    return both ? _mm256_inserti128_si256(rows, _mm_loadu_si128((const __m128i *)(const void *)(p + stride)), 1) : rows;
}

/* All ones where neither mask drops the pixel. */
ROT_AVX2 static inline __m256i load_keep(const block_pair *p, size_t oa, size_t ob, bool both) {
    __m256i mask = both ? _mm256_setzero_si256() : _mm256_inserti128_si256(_mm256_setzero_si256(), _mm_set1_epi8(1), 1);
    if (p->a_mask != NULL) {
        mask = _mm256_or_si256(mask, load_rows(p->a_mask + oa, p->a_stride, both));
    }
    if (p->b_mask != NULL) {
        mask = _mm256_or_si256(mask, load_rows(p->b_mask + ob, p->b_stride, both));
    }
    return _mm256_cmpeq_epi8(mask, _mm256_setzero_si256());
}

/* The sum of every product of two bytes, in eight parts. */
ROT_AVX2 static inline __m256i multiply_bytes(__m256i a, __m256i b) {
    const __m256i zero = _mm256_setzero_si256();
    return _mm256_add_epi32(_mm256_madd_epi16(_mm256_unpacklo_epi8(a, zero), _mm256_unpacklo_epi8(b, zero)),
                            _mm256_madd_epi16(_mm256_unpackhi_epi8(a, zero), _mm256_unpackhi_epi8(b, zero)));
}

/* The same as sum_first and sum_second for blocks of sixteen columns. */
ROT_AVX2 static inline void sum_first_avx2(const block_pair *p, block_stats *s) {
    const __m256i zero = _mm256_setzero_si256();
    __m256i kept = zero;
    __m256i equal = zero;
    __m256i sum_a = zero;
    __m256i sum_aa = zero;
    for (uint32_t r = 0; r < p->height; r += 2U) {
        bool both = r + 1U < p->height;
        size_t oa = (size_t)r * p->a_stride;
        size_t ob = (size_t)r * p->b_stride;
        __m256i keep = load_keep(p, oa, ob, both);
        __m256i va = _mm256_and_si256(load_rows(p->a + oa, p->a_stride, both), keep);
        __m256i vb = _mm256_and_si256(load_rows(p->b + ob, p->b_stride, both), keep);
        kept = _mm256_sub_epi8(kept, keep);
        equal = _mm256_sub_epi8(equal, _mm256_and_si256(_mm256_cmpeq_epi8(va, vb), keep));
        sum_a = _mm256_add_epi32(sum_a, _mm256_sad_epu8(va, zero));
        sum_aa = _mm256_add_epi32(sum_aa, multiply_bytes(va, va));
    }
    s->usable = add_lanes(_mm256_sad_epu8(kept, zero));
    s->equal = add_lanes(_mm256_sad_epu8(equal, zero));
    s->sum_a = add_lanes(sum_a);
    s->sum_aa = add_lanes(sum_aa);
}

ROT_AVX2 static inline void sum_second_avx2(const block_pair *p, block_stats *s) {
    const __m256i zero = _mm256_setzero_si256();
    __m256i sum_b = zero;
    __m256i sum_bb = zero;
    __m256i sum_ab = zero;
    for (uint32_t r = 0; r < p->height; r += 2U) {
        bool both = r + 1U < p->height;
        size_t oa = (size_t)r * p->a_stride;
        size_t ob = (size_t)r * p->b_stride;
        __m256i keep = load_keep(p, oa, ob, both);
        __m256i va = load_rows(p->a + oa, p->a_stride, both);
        __m256i vb = _mm256_and_si256(load_rows(p->b + ob, p->b_stride, both), keep);
        sum_b = _mm256_add_epi32(sum_b, _mm256_sad_epu8(vb, zero));
        sum_bb = _mm256_add_epi32(sum_bb, multiply_bytes(vb, vb));
        sum_ab = _mm256_add_epi32(sum_ab, multiply_bytes(va, vb));
    }
    s->sum_b = add_lanes(sum_b);
    s->sum_bb = add_lanes(sum_bb);
    s->sum_ab = add_lanes(sum_ab);
}
#endif

typedef void (*block_sum)(const block_pair *p, block_stats *s);

/* Counts one block. Whether blocks that differ are alike is only found out if with_alike is set. */
ROT_ALWAYS_INLINE void compare_block(rot_agreement *agg, const block_pair *p, bool with_alike, block_sum first,
                                     block_sum second) {
    block_stats s = {0};
    first(p, &s);
    agg->overlap += s.usable;
    if (s.usable < ROT_BLOCK_MIN_USABLE) {
        return;
    }
    uint64_t n = s.usable;
    uint64_t threshold = (uint64_t)ROT_DETAIL_VAR_THRESHOLD * n * n;
    uint64_t va = n * (uint64_t)s.sum_aa - (uint64_t)s.sum_a * (uint64_t)s.sum_a;
    bool detail_a = va > threshold;
    if (s.equal == s.usable) {
        if (detail_a) {
            agg->textured++;
            agg->equal++;
            agg->alike++;
        }
        return;
    }
    bool equal = s.equal * 16U >= s.usable * 15U;
    if (detail_a && !equal && !with_alike) {
        agg->textured++;
        return;
    }
    second(p, &s);
    uint64_t vb = n * (uint64_t)s.sum_bb - (uint64_t)s.sum_b * (uint64_t)s.sum_b;
    bool detail_b = vb > threshold;
    if (!detail_a && !detail_b) {
        return;
    }
    agg->textured++;
    if (!detail_a || !detail_b) {
        return;
    }
    if (equal) {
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

/* Two placed planes, what of the first one lies on the second, and the share of equal blocks to give up below. */
typedef struct compare_job {
    const rot_plane *a;
    const uint8_t *a_mask;
    const rot_plane *b;
    const uint8_t *b_mask;
    uint32_t ax0;
    uint32_t ay0;
    uint32_t ax1;
    uint32_t ay1;
    int32_t dx;
    int32_t dy;
    double min_ratio;
    bool with_alike;
    uint32_t rows; /* of blocks */
    uint32_t across; /* blocks in a row */
    uint32_t parts;
    /* Over the rows that are done, the blocks that are not equal in the high half and those not textured in the low. */
    _Atomic uint64_t missed;
    _Atomic bool hopeless;
    _Atomic uint32_t textured;
    _Atomic uint32_t equal;
    _Atomic uint32_t alike;
    _Atomic uint64_t overlap;
} compare_job;

ROT_ALWAYS_INLINE void compare_block_row(const compare_job *job, uint32_t y0, uint32_t y1, bool avx2,
                                         rot_agreement *agg) {
    const rot_plane *a = job->a;
    const rot_plane *b = job->b;
    size_t a_row = (size_t)y0 * a->width;
    size_t b_row = (size_t)((int64_t)y0 - (int64_t)job->dy) * b->width;
    uint32_t bx = (job->ax0 / ROT_BLOCK_SIZE) * ROT_BLOCK_SIZE;
    uint32_t x0 = 0;
    uint32_t x1 = 0;
    while (rot_plane_step_block(&bx, job->ax0, job->ax1, &x0, &x1)) {
        size_t a_off = a_row + x0;
        size_t b_off = b_row + (size_t)((int64_t)x0 - (int64_t)job->dx);
        const block_pair pair = {
            .a = a->luma + a_off,
            .a_mask = job->a_mask != NULL ? job->a_mask + a_off : NULL,
            .b = b->luma + b_off,
            .b_mask = job->b_mask != NULL ? job->b_mask + b_off : NULL,
            .a_stride = a->width,
            .b_stride = b->width,
            .width = x1 - x0,
            .height = y1 - y0,
        };
#if ROT_HAVE_X86_AVX2
        if (avx2 && x1 - x0 == ROT_BLOCK_SIZE) {
            compare_block(agg, &pair, job->with_alike, sum_first_avx2, sum_second_avx2);
            continue;
        }
#endif
        (void)avx2;
        compare_block(agg, &pair, job->with_alike, sum_first, sum_second);
    }
}

/* Whether the share stays below the least one even if every block to come is equal. Each row only brings it closer, so
 * once it is true, in whatever order the rows come, it stays true. */
static bool share_is_hopeless(compare_job *job, uint32_t equal, uint32_t textured) {
    uint64_t row = ((uint64_t)(job->across - equal) << 32U) | (job->across - textured);
    uint64_t missed = atomic_fetch_add_explicit(&job->missed, row, memory_order_relaxed) + row;
    double blocks = (double)((uint64_t)job->rows * job->across);
    double most = blocks - (double)(missed >> 32U);
    double of = blocks - (double)(uint32_t)missed;
    return most + 1e-6 < (job->min_ratio - 1e-9) * of;
}

ROT_ALWAYS_INLINE void compare_block_rows(compare_job *job, uint32_t part, bool avx2) {
    rot_agreement sum = {0};
    uint32_t first = rot_crew_share(job->rows, job->parts, part);
    uint32_t end = rot_crew_share(job->rows, job->parts, part + 1U);
    uint32_t top = job->ay0 / ROT_BLOCK_SIZE;
    for (uint32_t r = first; r < end; ++r) {
        if (atomic_load_explicit(&job->hopeless, memory_order_relaxed)) {
            return;
        }
        uint32_t by = (top + r) * ROT_BLOCK_SIZE;
        uint32_t y0 = 0;
        uint32_t y1 = 0;
        rot_plane_step_block(&by, job->ay0, job->ay1, &y0, &y1);
        rot_agreement row = {0};
        compare_block_row(job, y0, y1, avx2, &row);
        if (job->min_ratio > 0.0 && share_is_hopeless(job, row.equal, row.textured)) {
            atomic_store_explicit(&job->hopeless, true, memory_order_relaxed);
            return;
        }
        sum.textured += row.textured;
        sum.equal += row.equal;
        sum.alike += row.alike;
        sum.overlap += row.overlap;
    }
    atomic_fetch_add_explicit(&job->textured, sum.textured, memory_order_relaxed);
    atomic_fetch_add_explicit(&job->equal, sum.equal, memory_order_relaxed);
    atomic_fetch_add_explicit(&job->alike, sum.alike, memory_order_relaxed);
    atomic_fetch_add_explicit(&job->overlap, sum.overlap, memory_order_relaxed);
}

static void compare_part(void *context, uint32_t part) {
    compare_block_rows(context, part, false);
}

#if ROT_HAVE_X86_AVX2
ROT_AVX2 static void compare_part_avx2(void *context, uint32_t part) {
    compare_block_rows(context, part, true);
}
#endif

static rot_agreement compare_planes(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                                    const uint8_t *b_mask, int32_t dx, int32_t dy, double min_ratio, bool with_alike) {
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

    compare_job job = {
        .a = a,
        .a_mask = a_mask,
        .b = b,
        .b_mask = b_mask,
        .ax0 = (uint32_t)ax0,
        .ay0 = (uint32_t)ay0,
        .ax1 = (uint32_t)ax1,
        .ay1 = (uint32_t)ay1,
        .dx = dx,
        .dy = dy,
        .min_ratio = min_ratio,
        .with_alike = with_alike,
        .rows = (uint32_t)((ay1 - 1) / ROT_BLOCK_SIZE - ay0 / ROT_BLOCK_SIZE + 1),
        .across = (uint32_t)((ax1 - 1) / ROT_BLOCK_SIZE - ax0 / ROT_BLOCK_SIZE + 1),
    };
    job.parts = rot_crew_parts((uint64_t)(ax1 - ax0) * (uint64_t)(ay1 - ay0), job.rows);
    rot_crew_part work = compare_part;
#if ROT_HAVE_X86_AVX2
    if (__builtin_cpu_supports("avx2") != 0) {
        work = compare_part_avx2;
    }
#endif
    rot_crew_run(job.parts, work, &job);
    rot_agreement all = {
        .textured = atomic_load(&job.textured),
        .equal = atomic_load(&job.equal),
        .alike = atomic_load(&job.alike),
        .overlap = atomic_load(&job.overlap),
    };
    if (atomic_load(&job.hopeless) || (double)all.equal < (min_ratio - 1e-9) * (double)all.textured) {
        return (rot_agreement){0};
    }
    return all;
}

rot_agreement rot_plane_compare(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b, const uint8_t *b_mask,
                                int32_t dx, int32_t dy) {
    return compare_planes(a, a_mask, b, b_mask, dx, dy, 0.0, true);
}

rot_agreement rot_plane_compare_above(const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                                      const uint8_t *b_mask, int32_t dx, int32_t dy, double min_ratio) {
    return compare_planes(a, a_mask, b, b_mask, dx, dy, min_ratio, false);
}
