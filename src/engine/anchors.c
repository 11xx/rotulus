#include "engine/anchors.h"

#include "engine/crew.h"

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

#if ROT_HAVE_X86_AVX2
#include <immintrin.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#define ROT_NOINLINE __attribute__((noinline))
#define ROT_PREFETCH_R(addr) __builtin_prefetch((addr), 0, 1)
#define ROT_PREFETCH_W(addr) __builtin_prefetch((addr), 1, 1)
#else
#define ROT_NOINLINE
#define ROT_PREFETCH_R(addr) ((void)(addr))
#define ROT_PREFETCH_W(addr) ((void)(addr))
#endif

enum {
    ROT_ANCHOR_W = 24,
    ROT_ANCHOR_H = 17,
    ROT_CORE_DX = 8,
    ROT_CORE_Y0 = 6,
    ROT_CORE_Y1 = 10,
    ROT_SELECT_SHIFT = 27,
    ROT_SPAN_PIXELS = 1024,
    ROT_MIN_CONTRAST = 8,
    ROT_MAX_KEY_PLACES = 4,
    ROT_RIVAL_DIST = 4,
    ROT_PART_EMPTY = 0,
    ROT_PART_SATURATED = 0xFFFF,
    ROT_MIN_INDEX_BYTES = 512,
    ROT_MAX_PARTS_CAP = 4096,
    ROT_VOTE_STACK_CAP = 1024,
    ROT_PROBE_BATCH = 16,
    ROT_MAX_HALVINGS = 48,
};

#define ROT_TAG_MASK ((UINT64_C(1) << 48) - 1U)
#define ROT_HASH_K1 UINT64_C(0xBF58476D1CE4E5B9)
#define ROT_HASH_K2 UINT64_C(0x94D049BB133111EB)
#define ROT_HASH_PHI UINT64_C(0x9E3779B97F4A7C15)
#define ROT_SEL_C0 UINT32_C(0x9E3779B1)
#define ROT_SEL_C1 UINT32_C(0x85EBCA77)
#define ROT_SEL_C2 UINT32_C(0xC2B2AE3D)
#define ROT_SEL_C3 UINT32_C(0x27D4EB2F)
#define ROT_SEL_M1 UINT32_C(0x85EBCA6B)

/* Bits 0..15 hold part_slot (0 empty, 65535 saturated); bits 16..63 hold the 48-bit mixed key tag. */
typedef struct anchor_slot {
    uint64_t key_and_part;
    int32_t x;
    int32_t y;
} anchor_slot;
static_assert(sizeof(anchor_slot) == 16, "anchor_slot must be 16 bytes");

typedef struct part_entry {
    uint32_t id;
    bool active;
} part_entry;

struct rot_anchor_index {
    anchor_slot *slots;
    size_t cap;
    size_t count;
    size_t max_load;
    part_entry *parts;
    uint32_t parts_cap;
    uint32_t level;
    uint64_t level_mask;
};

typedef struct vote_slot {
    uint64_t xy;
    uint16_t part_slot;
    uint16_t pad;
    uint32_t votes;
} vote_slot;

typedef struct vote_table {
    vote_slot *slots;
    size_t cap;
    size_t count;
    bool on_heap;
} vote_table;

static inline uint64_t mix64(uint64_t x) {
    x ^= x >> 30;
    x *= ROT_HASH_K1;
    x ^= x >> 27;
    x *= ROT_HASH_K2;
    x ^= x >> 31;
    return x;
}

static inline uint64_t key_to_tag(uint64_t key) {
    return mix64(key) & ROT_TAG_MASK;
}

static inline uint64_t pack_slot(uint64_t tag, uint16_t part_slot) {
    return (tag << 16) | (uint64_t)part_slot;
}

static inline uint64_t slot_tag(uint64_t key_and_part) {
    return key_and_part >> 16;
}

static inline uint16_t slot_part(uint64_t key_and_part) {
    return (uint16_t)(key_and_part & 0xFFFFU);
}

/* Uses the top 32 bits of the 48-bit tag, disjoint from low level_mask bits up to 16 halvings. */
static inline size_t slot_home(uint64_t tag, size_t cap) {
    return (size_t)(((tag >> 16) * (uint64_t)cap) >> 32);
}

static inline size_t probe_dist(size_t pos, size_t home, size_t cap) {
    return pos >= home ? pos - home : pos + cap - home;
}

static inline bool patch_is_masked(const uint8_t *mask, uint32_t stride) {
    uint64_t acc = 0;
    for (uint32_t r = 0; r < ROT_ANCHOR_H; ++r) {
        const uint8_t *row = mask + (size_t)r * stride;
        uint64_t w0 = 0;
        uint64_t w1 = 0;
        uint64_t w2 = 0;
        memcpy(&w0, row, sizeof w0);
        memcpy(&w1, row + 8U, sizeof w1);
        memcpy(&w2, row + 16U, sizeof w2);
        acc |= w0 | w1 | w2;
    }
    return acc != 0;
}

static inline bool row_repeats_h(const uint8_t *row) {
    uint64_t a0 = 0;
    uint64_t a1 = 0;
    uint64_t b0 = 0;
    uint64_t b1 = 0;
    uint64_t c0 = 0;
    uint64_t c1 = 0;
    memcpy(&a0, row, sizeof a0);
    memcpy(&a1, row + 1U, sizeof a1);
    memcpy(&b0, row + 8U, sizeof b0);
    memcpy(&b1, row + 9U, sizeof b1);
    memcpy(&c0, row + 15U, sizeof c0);
    memcpy(&c1, row + 16U, sizeof c1);
    if (((a0 ^ a1) | (b0 ^ b1) | (c0 ^ c1)) == 0) {
        return true;
    }
    uint64_t a2 = 0;
    uint64_t b2 = 0;
    uint64_t c2 = 0;
    memcpy(&a2, row + 2U, sizeof a2);
    memcpy(&b2, row + 10U, sizeof b2);
    memcpy(&c2, row + 14U, sizeof c2);
    return ((a0 ^ a2) | (b0 ^ b2) | (c2 ^ c1)) == 0;
}

static inline bool core_has_contrast_scalar(const uint8_t *r0, const uint8_t *r1) {
    uint8_t lo = 255;
    uint8_t hi = 0;
    for (uint32_t c = 0; c < 8U; ++c) {
        uint8_t v0 = r0[c];
        uint8_t v1 = r1[c];
        if (v0 < lo) {
            lo = v0;
        }
        if (v0 > hi) {
            hi = v0;
        }
        if (v1 < lo) {
            lo = v1;
        }
        if (v1 > hi) {
            hi = v1;
        }
    }
    return (uint32_t)(hi - lo) >= ROT_MIN_CONTRAST;
}

static inline bool patch_is_useful(const uint8_t *base, uint32_t stride) {
    /* Check hot core rows first; only inspect outer rows if both core rows repeat horizontally. */
    if (!row_repeats_h(base + (size_t)ROT_CORE_Y0 * stride) || !row_repeats_h(base + (size_t)ROT_CORE_Y1 * stride)) {
        return true;
    }
    static const uint32_t outer_rows[] = {0, 3, 13, 16};
    for (size_t i = 0; i < sizeof outer_rows / sizeof *outer_rows; ++i) {
        if (!row_repeats_h(base + (size_t)outer_rows[i] * stride)) {
            return true;
        }
    }
    return false;
}

static inline uint64_t hash_patch(const uint8_t *base, uint32_t stride) {
    static const uint32_t sample_rows[] = {0, 3, 6, 10, 13, 16};
    uint64_t h0 = ROT_HASH_PHI;
    uint64_t h1 = ROT_HASH_K2;
    for (size_t i = 0; i < sizeof sample_rows / sizeof *sample_rows; ++i) {
        const uint8_t *row = base + (size_t)sample_rows[i] * stride;
        uint64_t w0 = 0;
        uint64_t w1 = 0;
        uint64_t w2 = 0;
        memcpy(&w0, row, sizeof w0);
        memcpy(&w1, row + 8U, sizeof w1);
        memcpy(&w2, row + 16U, sizeof w2);
        h0 = (h0 ^ (w0 + ROT_HASH_PHI * (uint64_t)(i + 1U))) * ROT_HASH_K1;
        h1 = (h1 ^ w1) * ROT_HASH_K2;
        h0 ^= (w2 * ROT_HASH_K1) + (w2 >> 23);
    }
    return mix64(h0 ^ (h1 >> 23) ^ (h1 << 41));
}

static inline bool select_pixel_scalar(const uint8_t *r0, const uint8_t *r1, uint32_t x) {
    uint32_t a0 = 0;
    uint32_t a1 = 0;
    uint32_t b0 = 0;
    uint32_t b1 = 0;
    memcpy(&a0, r0 + x, sizeof a0);
    memcpy(&a1, r0 + x + 4U, sizeof a1);
    memcpy(&b0, r1 + x, sizeof b0);
    memcpy(&b1, r1 + x + 4U, sizeof b1);
    if (((a0 ^ b0) | (a1 ^ b1)) == 0) {
        return false;
    }
    uint32_t h = (a0 * ROT_SEL_C0) ^ (a1 * ROT_SEL_C1) ^ (b0 * ROT_SEL_C2) ^ (b1 * ROT_SEL_C3);
    h = (h ^ (h >> 16)) * ROT_SEL_M1;
    h ^= h >> 13;
    return (h >> ROT_SELECT_SHIFT) == 0U;
}

static rot_status anchor_list_reserve(rot_anchor_list *list, size_t need) {
    if (need <= list->capacity) {
        return ROT_OK;
    }
    size_t next_cap = list->capacity == 0 ? 512U : list->capacity;
    while (next_cap < need) {
        if (next_cap > SIZE_MAX / 2U) {
            next_cap = need;
            break;
        }
        next_cap *= 2U;
    }
    if (next_cap > SIZE_MAX / sizeof *list->items) {
        return ROT_ERR_OVERFLOW;
    }
    rot_anchor *next = realloc(list->items, next_cap * sizeof *next);
    if (next == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    list->items = next;
    list->capacity = next_cap;
    return ROT_OK;
}

static inline bool accept_anchor_patch(const uint8_t *base, const uint8_t *m0, uint32_t width, uint32_t x,
                                       uint32_t level_mask, uint64_t *out_key) {
    if (level_mask != 0U) {
        uint64_t key = hash_patch(base + x, width);
        if ((key_to_tag(key) & (uint64_t)level_mask) != 0U) {
            return false;
        }
        if (m0 != NULL && patch_is_masked(m0 + x, width)) {
            return false;
        }
        if (!patch_is_useful(base + x, width)) {
            return false;
        }
        *out_key = key;
        return true;
    }
    if (m0 != NULL && patch_is_masked(m0 + x, width)) {
        return false;
    }
    if (!patch_is_useful(base + x, width)) {
        return false;
    }
    *out_key = hash_patch(base + x, width);
    return true;
}

static inline rot_status anchor_list_push(rot_anchor_list *out, uint64_t key, uint32_t x, uint32_t y) {
    if (out->count == out->capacity) {
        if (out->count == SIZE_MAX) {
            return ROT_ERR_OVERFLOW;
        }
        rot_status st = anchor_list_reserve(out, out->count + 1U);
        if (st != ROT_OK) {
            return st;
        }
    }
    out->items[out->count++] = (rot_anchor){
        .key = key,
        .x = x,
        .y = y,
    };
    return ROT_OK;
}

ROT_NOINLINE
static rot_status emit_batch_scalar(const uint8_t *base, const uint8_t *m0, uint32_t width, uint32_t y,
                                    uint32_t level_mask, const uint32_t *xs, uint32_t count, rot_anchor_list *out) {
    const uint8_t *r0 = base + (size_t)ROT_CORE_Y0 * width + ROT_CORE_DX;
    const uint8_t *r1 = base + (size_t)ROT_CORE_Y1 * width + ROT_CORE_DX;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t x = xs[i];
        uint64_t key = 0;
        if (!core_has_contrast_scalar(r0 + x, r1 + x)) {
            continue;
        }
        if (accept_anchor_patch(base, m0, width, x, level_mask, &key)) {
            rot_status st = anchor_list_push(out, key, x, y);
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    return ROT_OK;
}

static uint32_t scan_span_scalar(const uint8_t *r0, const uint8_t *r1, uint32_t start, uint32_t end, uint32_t *xs) {
    uint32_t n = 0;
    uint32_t x = start;
    while (x + 8U <= end) {
        uint64_t p0 = 0;
        uint64_t q0 = 0;
        uint64_t p1 = 0;
        uint64_t q1 = 0;
        memcpy(&p0, r0 + x, sizeof p0);
        memcpy(&q0, r1 + x, sizeof q0);
        memcpy(&p1, r0 + x + 7U, sizeof p1);
        memcpy(&q1, r1 + x + 7U, sizeof q1);
        if (((p0 ^ q0) | (p1 ^ q1)) == 0) {
            x += 8U;
            continue;
        }
        for (uint32_t k = 0; k < 8U; ++k) {
            if (select_pixel_scalar(r0, r1, x + k)) {
                xs[n++] = x + k;
            }
        }
        x += 8U;
    }
    for (; x < end; ++x) {
        if (select_pixel_scalar(r0, r1, x)) {
            xs[n++] = x;
        }
    }
    return n;
}

static rot_status find_anchors_scalar(const rot_plane *plane, const uint8_t *mask, uint32_t level_mask, uint32_t y0,
                                      uint32_t y1, rot_anchor_list *out) {
    uint32_t width = plane->width;
    uint32_t max_x = width - (ROT_ANCHOR_W - 1U);
    const uint8_t *luma = plane->luma;
    uint32_t xs[ROT_SPAN_PIXELS];

    for (uint32_t y = y0; y < y1; ++y) {
        const uint8_t *base = luma + (size_t)y * width;
        const uint8_t *r0 = base + (size_t)ROT_CORE_Y0 * width + ROT_CORE_DX;
        const uint8_t *r1 = base + (size_t)ROT_CORE_Y1 * width + ROT_CORE_DX;
        const uint8_t *m0 = mask != NULL ? mask + (size_t)y * width : NULL;

        for (uint32_t x0 = 0; x0 < max_x; x0 += ROT_SPAN_PIXELS) {
            uint32_t x1 = x0 + ROT_SPAN_PIXELS < max_x ? x0 + ROT_SPAN_PIXELS : max_x;
            uint32_t n = scan_span_scalar(r0, r1, x0, x1, xs);
            if (n > 0) {
                rot_status st = emit_batch_scalar(base, m0, width, y, level_mask, xs, n, out);
                if (st != ROT_OK) {
                    return st;
                }
            }
        }
    }
    return ROT_OK;
}

#if ROT_HAVE_X86_AVX2
__attribute__((target("avx2"))) static inline bool core_has_contrast_avx2(const uint8_t *r0, const uint8_t *r1) {
    uint64_t v0 = 0;
    uint64_t v1 = 0;
    memcpy(&v0, r0, sizeof v0);
    memcpy(&v1, r1, sizeof v1);
    __m128i p = _mm_unpacklo_epi64(_mm_cvtsi64_si128((long long)v0), _mm_cvtsi64_si128((long long)v1));
    __m128i mn = _mm_min_epu8(p, _mm_srli_si128(p, 8));
    __m128i mx = _mm_max_epu8(p, _mm_srli_si128(p, 8));
    mn = _mm_min_epu8(mn, _mm_srli_si128(mn, 4));
    mx = _mm_max_epu8(mx, _mm_srli_si128(mx, 4));
    mn = _mm_min_epu8(mn, _mm_srli_si128(mn, 2));
    mx = _mm_max_epu8(mx, _mm_srli_si128(mx, 2));
    mn = _mm_min_epu8(mn, _mm_srli_si128(mn, 1));
    mx = _mm_max_epu8(mx, _mm_srli_si128(mx, 1));
    int lo = _mm_cvtsi128_si32(mn) & 0xFF;
    int hi = _mm_cvtsi128_si32(mx) & 0xFF;
    return (hi - lo) >= ROT_MIN_CONTRAST;
}

__attribute__((target("avx2"))) static rot_status emit_batch_avx2(const uint8_t *base, const uint8_t *m0,
                                                                  uint32_t width, uint32_t y, uint32_t level_mask,
                                                                  const uint32_t *xs, uint32_t count,
                                                                  rot_anchor_list *out) {
    const uint8_t *r0 = base + (size_t)ROT_CORE_Y0 * width + ROT_CORE_DX;
    const uint8_t *r1 = base + (size_t)ROT_CORE_Y1 * width + ROT_CORE_DX;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t x = xs[i];
        uint64_t key = 0;
        if (!core_has_contrast_avx2(r0 + x, r1 + x)) {
            continue;
        }
        if (accept_anchor_patch(base, m0, width, x, level_mask, &key)) {
            rot_status st = anchor_list_push(out, key, x, y);
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    return ROT_OK;
}

__attribute__((target("avx2"))) static uint32_t scan_span_avx2(const uint8_t *r0, const uint8_t *r1, uint32_t start,
                                                               uint32_t end, uint32_t *xs) {
    const __m256i shuf0 = _mm256_setr_epi8(0, 1, 2, 3, 1, 2, 3, 4, 2, 3, 4, 5, 3, 4, 5, 6, 4, 5, 6, 7, 5, 6, 7, 8, 6, 7,
                                           8, 9, 7, 8, 9, 10);
    const __m256i shuf4 = _mm256_setr_epi8(4, 5, 6, 7, 5, 6, 7, 8, 6, 7, 8, 9, 7, 8, 9, 10, 8, 9, 10, 11, 9, 10, 11, 12,
                                           10, 11, 12, 13, 11, 12, 13, 14);
    const __m256i c0 = _mm256_set1_epi32((int)ROT_SEL_C0);
    const __m256i c1 = _mm256_set1_epi32((int)ROT_SEL_C1);
    const __m256i c2 = _mm256_set1_epi32((int)ROT_SEL_C2);
    const __m256i c3 = _mm256_set1_epi32((int)ROT_SEL_C3);
    const __m256i m1 = _mm256_set1_epi32((int)ROT_SEL_M1);
    const __m256i zero = _mm256_setzero_si256();

    uint32_t n = 0;
    uint32_t x = start;
    while (x + 8U <= end) {
        __m128i s0 = _mm_loadu_si128((const __m128i *)(const void *)(r0 + x));
        __m128i s1 = _mm_loadu_si128((const __m128i *)(const void *)(r1 + x));
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(s0, s1)) == 0xFFFF) {
            x += 8U;
            while (x + 24U <= end) {
                __m256i w0 = _mm256_loadu_si256((const __m256i *)(const void *)(r0 + x));
                __m256i w1 = _mm256_loadu_si256((const __m256i *)(const void *)(r1 + x));
                if ((unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(w0, w1)) != 0xFFFFFFFFU) {
                    break;
                }
                x += 24U;
            }
            continue;
        }
        __m256i v0 = _mm256_broadcastsi128_si256(s0);
        __m256i v1 = _mm256_broadcastsi128_si256(s1);
        __m256i a0 = _mm256_shuffle_epi8(v0, shuf0);
        __m256i a1 = _mm256_shuffle_epi8(v0, shuf4);
        __m256i b0 = _mm256_shuffle_epi8(v1, shuf0);
        __m256i b1 = _mm256_shuffle_epi8(v1, shuf4);

        __m256i dv = _mm256_or_si256(_mm256_xor_si256(a0, b0), _mm256_xor_si256(a1, b1));
        __m256i h = _mm256_xor_si256(_mm256_xor_si256(_mm256_mullo_epi32(a0, c0), _mm256_mullo_epi32(a1, c1)),
                                     _mm256_xor_si256(_mm256_mullo_epi32(b0, c2), _mm256_mullo_epi32(b1, c3)));
        h = _mm256_mullo_epi32(_mm256_xor_si256(h, _mm256_srli_epi32(h, 16)), m1);
        h = _mm256_xor_si256(h, _mm256_srli_epi32(h, 13));

        __m256i ok_tag = _mm256_cmpeq_epi32(_mm256_srli_epi32(h, ROT_SELECT_SHIFT), zero);
        __m256i hit = _mm256_andnot_si256(_mm256_cmpeq_epi32(dv, zero), ok_tag);
        unsigned mask8 = (unsigned)_mm256_movemask_ps(_mm256_castsi256_ps(hit));
        while (mask8 != 0U) {
            unsigned bit = (unsigned)__builtin_ctz(mask8);
            xs[n++] = x + bit;
            mask8 &= mask8 - 1U;
        }
        x += 8U;
    }
    for (; x < end; ++x) {
        if (select_pixel_scalar(r0, r1, x)) {
            xs[n++] = x;
        }
    }
    return n;
}

static rot_status find_anchors_avx2(const rot_plane *plane, const uint8_t *mask, uint32_t level_mask, uint32_t y0,
                                    uint32_t y1, rot_anchor_list *out) {
    uint32_t width = plane->width;
    uint32_t max_x = width - (ROT_ANCHOR_W - 1U);
    const uint8_t *luma = plane->luma;
    uint32_t xs[ROT_SPAN_PIXELS];

    for (uint32_t y = y0; y < y1; ++y) {
        const uint8_t *base = luma + (size_t)y * width;
        const uint8_t *r0 = base + (size_t)ROT_CORE_Y0 * width + ROT_CORE_DX;
        const uint8_t *r1 = base + (size_t)ROT_CORE_Y1 * width + ROT_CORE_DX;
        const uint8_t *m0 = mask != NULL ? mask + (size_t)y * width : NULL;

        for (uint32_t x0 = 0; x0 < max_x; x0 += ROT_SPAN_PIXELS) {
            uint32_t x1 = x0 + ROT_SPAN_PIXELS < max_x ? x0 + ROT_SPAN_PIXELS : max_x;
            uint32_t n = scan_span_avx2(r0, r1, x0, x1, xs);
            if (n > 0) {
                rot_status st = emit_batch_avx2(base, m0, width, y, level_mask, xs, n, out);
                if (st != ROT_OK) {
                    return st;
                }
            }
        }
    }
    return ROT_OK;
}
#endif

rot_status rot_anchors_find_level_scalar(const rot_plane *plane, const uint8_t *mask, uint32_t level_mask,
                                         rot_anchor_list *out) {
    if (plane == NULL || plane->luma == NULL || out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    out->count = 0;
    if (plane->width < ROT_ANCHOR_W || plane->height < ROT_ANCHOR_H) {
        return ROT_OK;
    }
    return find_anchors_scalar(plane, mask, level_mask, 0U, plane->height - (ROT_ANCHOR_H - 1U), out);
}

enum {
    ANCHOR_PARTS_MAX = 32,
};

typedef struct anchor_job {
    const rot_plane *plane;
    const uint8_t *mask;
    uint32_t level_mask;
    uint32_t rows; /* where an anchor can begin */
    uint32_t parts;
    rot_status status[ANCHOR_PARTS_MAX];
    rot_anchor_list found[ANCHOR_PARTS_MAX];
} anchor_job;

static void find_anchor_part(void *context, uint32_t part) {
    anchor_job *job = context;
    uint32_t y0 = rot_crew_share(job->rows, job->parts, part);
    uint32_t y1 = rot_crew_share(job->rows, job->parts, part + 1U);
#if ROT_HAVE_X86_AVX2
    if (__builtin_cpu_supports("avx2") != 0) {
        job->status[part] = find_anchors_avx2(job->plane, job->mask, job->level_mask, y0, y1, &job->found[part]);
        return;
    }
#endif
    job->status[part] = find_anchors_scalar(job->plane, job->mask, job->level_mask, y0, y1, &job->found[part]);
}

/* Puts the anchors of every part behind each other, so the list is the one that a single pass gives. */
static rot_status join_anchor_parts(anchor_job *job, rot_anchor_list *out) {
    size_t total = 0U;
    rot_status st = ROT_OK;
    for (uint32_t i = 0U; i < job->parts && st == ROT_OK; ++i) {
        st = job->status[i];
        total += job->found[i].count;
    }
    if (st == ROT_OK) {
        st = anchor_list_reserve(out, total);
    }
    for (uint32_t i = 0U; i < job->parts; ++i) {
        if (st == ROT_OK && job->found[i].count > 0U) {
            memcpy(out->items + out->count, job->found[i].items, job->found[i].count * sizeof *out->items);
            out->count += job->found[i].count;
        }
        rot_anchors_free(&job->found[i]);
    }
    return st;
}

rot_status rot_anchors_find_level(const rot_plane *plane, const uint8_t *mask, uint32_t level_mask,
                                  rot_anchor_list *out) {
    if (plane == NULL || plane->luma == NULL || out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    out->count = 0;
    if (plane->width < ROT_ANCHOR_W || plane->height < ROT_ANCHOR_H) {
        return ROT_OK;
    }
    anchor_job job = {
        .plane = plane,
        .mask = mask,
        .level_mask = level_mask,
        .rows = plane->height - (ROT_ANCHOR_H - 1U),
    };
    job.parts = rot_crew_parts((uint64_t)plane->width * plane->height, ANCHOR_PARTS_MAX);
    job.parts = job.parts < job.rows ? job.parts : job.rows;
    if (job.parts == 1U) {
        job.found[0] = *out;
        find_anchor_part(&job, 0U);
        *out = job.found[0];
        return job.status[0];
    }
    rot_crew_run(job.parts, find_anchor_part, &job);
    return join_anchor_parts(&job, out);
}

rot_status rot_anchors_find(const rot_plane *plane, const uint8_t *mask, rot_anchor_list *out) {
    return rot_anchors_find_level(plane, mask, 0U, out);
}

void rot_anchors_free(rot_anchor_list *list) {
    if (list == NULL) {
        return;
    }
    free(list->items);
    *list = (rot_anchor_list){0};
}

static uint16_t part_find(const rot_anchor_index *index, uint32_t part) {
    for (uint32_t i = 0; i < index->parts_cap; ++i) {
        if (index->parts[i].active && index->parts[i].id == part) {
            return (uint16_t)(i + 1U);
        }
    }
    return ROT_PART_EMPTY;
}

static uint16_t part_intern(rot_anchor_index *index, uint32_t part) {
    uint32_t free_idx = index->parts_cap;
    for (uint32_t i = 0; i < index->parts_cap; ++i) {
        if (index->parts[i].active) {
            if (index->parts[i].id == part) {
                return (uint16_t)(i + 1U);
            }
        } else if (free_idx == index->parts_cap) {
            free_idx = i;
        }
    }
    if (free_idx == index->parts_cap) {
        return ROT_PART_EMPTY;
    }
    index->parts[free_idx] = (part_entry){
        .id = part,
        .active = true,
    };
    return (uint16_t)(free_idx + 1U);
}

static void delete_slot_at(rot_anchor_index *index, size_t pos) {
    anchor_slot *slots = index->slots;
    size_t cap = index->cap;
    size_t hole = pos;
    size_t cur = hole + 1U == cap ? 0 : hole + 1U;

    while (slots[cur].key_and_part != 0) {
        size_t home = slot_home(slot_tag(slots[cur].key_and_part), cap);
        if (probe_dist(hole, home, cap) < probe_dist(cur, home, cap)) {
            slots[hole] = slots[cur];
            hole = cur;
        }
        cur = cur + 1U == cap ? 0 : cur + 1U;
    }
    slots[hole] = (anchor_slot){0};
    index->count--;
}

static rot_status index_halve(rot_anchor_index *index) {
    while (index->count >= index->max_load) {
        if (index->level >= ROT_MAX_HALVINGS) {
            return ROT_ERR_OVERFLOW;
        }
        index->level++;
        index->level_mask = (UINT64_C(1) << index->level) - 1U;
        size_t i = 0;
        while (i < index->cap) {
            uint64_t kp = index->slots[i].key_and_part;
            if (kp != 0 && (slot_tag(kp) & index->level_mask) != 0) {
                delete_slot_at(index, i);
            } else {
                ++i;
            }
        }
    }
    return ROT_OK;
}

rot_status rot_anchor_index_open(size_t memory_bytes, rot_anchor_index **out) {
    if (out == NULL || memory_bytes < ROT_MIN_INDEX_BYTES) {
        return ROT_ERR_INVALID_ARG;
    }

    size_t parts_cap = memory_bytes / 128U;
    if (parts_cap < 16U) {
        parts_cap = 16U;
    }
    if (parts_cap > ROT_MAX_PARTS_CAP) {
        parts_cap = ROT_MAX_PARTS_CAP;
    }

    size_t overhead = sizeof(rot_anchor_index) + parts_cap * sizeof(part_entry);
    if (memory_bytes <= overhead + 16U * sizeof(anchor_slot)) {
        return ROT_ERR_INVALID_ARG;
    }
    size_t cap = (memory_bytes - overhead) / sizeof(anchor_slot);
    if (cap > UINT32_MAX) {
        cap = UINT32_MAX;
    }

    rot_anchor_index *index = calloc(1, sizeof *index);
    if (index == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    index->slots = calloc(cap, sizeof *index->slots);
    index->parts = calloc(parts_cap, sizeof *index->parts);
    if (index->slots == NULL || index->parts == NULL) {
        rot_anchor_index_close(index);
        return ROT_ERR_NO_MEMORY;
    }

    index->cap = cap;
    index->max_load = (cap * 3U) / 5U;
    if (index->max_load == 0) {
        index->max_load = 1U;
    }
    index->parts_cap = (uint32_t)parts_cap;
    *out = index;
    return ROT_OK;
}

void rot_anchor_index_close(rot_anchor_index *index) {
    if (index == NULL) {
        return;
    }
    free(index->slots);
    free(index->parts);
    free(index);
}

uint32_t rot_anchor_index_level(const rot_anchor_index *index) {
    return index != NULL ? index->level : 0U;
}

uint32_t rot_anchor_index_level_mask(const rot_anchor_index *index) {
    if (index == NULL) {
        return 0U;
    }
    return (uint32_t)(index->level_mask & UINT64_C(0xFFFFFFFF));
}

static rot_status index_insert_one(rot_anchor_index *index, uint64_t tag, uint16_t part_slot, int32_t px, int32_t py,
                                   bool *out_wrote_part) {
    if ((tag & index->level_mask) != 0) {
        return ROT_OK;
    }

    anchor_slot *slots = index->slots;
    size_t cap = index->cap;
    size_t pos = slot_home(tag, cap);
    size_t seen_pos[ROT_MAX_KEY_PLACES] = {0};
    size_t seen = 0;

    while (slots[pos].key_and_part != 0) {
        uint64_t kp = slots[pos].key_and_part;
        if (slot_tag(kp) == tag) {
            uint16_t p = slot_part(kp);
            if (p == ROT_PART_SATURATED) {
                return ROT_OK;
            }
            if (p == part_slot && slots[pos].x == px && slots[pos].y == py) {
                return ROT_OK;
            }
            if (seen < ROT_MAX_KEY_PLACES) {
                seen_pos[seen++] = pos;
            }
        }
        pos = pos + 1U == cap ? 0 : pos + 1U;
    }

    if (seen >= ROT_MAX_KEY_PLACES) {
        /* Saturate keys seen in more than ROT_MAX_KEY_PLACES positions to one marker slot. */
        slots[seen_pos[0]] = (anchor_slot){
            .key_and_part = pack_slot(tag, ROT_PART_SATURATED),
            .x = 0,
            .y = 0,
        };
        for (size_t i = seen; i-- > 1U;) {
            delete_slot_at(index, seen_pos[i]);
        }
        return ROT_OK;
    }

    if (index->count >= index->max_load) {
        rot_status st = index_halve(index);
        if (st != ROT_OK) {
            return st;
        }
        if ((tag & index->level_mask) != 0) {
            return ROT_OK;
        }
        pos = slot_home(tag, cap);
        while (slots[pos].key_and_part != 0) {
            pos = pos + 1U == cap ? 0 : pos + 1U;
        }
    }

    slots[pos] = (anchor_slot){
        .key_and_part = pack_slot(tag, part_slot),
        .x = px,
        .y = py,
    };
    index->count++;
    if (out_wrote_part != NULL) {
        *out_wrote_part = true;
    }
    return ROT_OK;
}

rot_status rot_anchor_index_add(rot_anchor_index *index, const rot_anchor_list *list, uint32_t part, int32_t x,
                                int32_t y) {
    if (index == NULL || list == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (list->count == 0) {
        return ROT_OK;
    }
    if (list->items == NULL) {
        return ROT_ERR_INVALID_ARG;
    }

    /* Validate all shifted coordinates before interning a part or mutating any slot. */
    for (size_t i = 0; i < list->count; ++i) {
        int64_t px = (int64_t)x + (int64_t)list->items[i].x;
        int64_t py = (int64_t)y + (int64_t)list->items[i].y;
        if (px < INT32_MIN || px > INT32_MAX || py < INT32_MIN || py > INT32_MAX) {
            return ROT_ERR_OVERFLOW;
        }
    }

    bool existed = part_find(index, part) != ROT_PART_EMPTY;
    uint16_t part_slot = part_intern(index, part);
    if (part_slot == ROT_PART_EMPTY) {
        return ROT_ERR_NO_MEMORY;
    }

    bool wrote_part = false;
    uint64_t batch_tags[ROT_PROBE_BATCH];
    int32_t batch_x[ROT_PROBE_BATCH];
    int32_t batch_y[ROT_PROBE_BATCH];
    size_t i = 0;

    while (i < list->count) {
        size_t bn = 0;
        while (i < list->count && bn < ROT_PROBE_BATCH) {
            uint64_t tag = key_to_tag(list->items[i].key);
            if ((tag & index->level_mask) == 0) {
                size_t home = slot_home(tag, index->cap);
                ROT_PREFETCH_W(&index->slots[home]);
                batch_tags[bn] = tag;
                batch_x[bn] = (int32_t)((int64_t)x + (int64_t)list->items[i].x);
                batch_y[bn] = (int32_t)((int64_t)y + (int64_t)list->items[i].y);
                bn++;
            }
            ++i;
        }
        for (size_t b = 0; b < bn; ++b) {
            rot_status st = index_insert_one(index, batch_tags[b], part_slot, batch_x[b], batch_y[b], &wrote_part);
            if (st != ROT_OK) {
                if (!existed && !wrote_part) {
                    index->parts[part_slot - 1U] = (part_entry){0};
                }
                return st;
            }
        }
    }

    if (!existed && !wrote_part) {
        index->parts[part_slot - 1U] = (part_entry){0};
    }
    return ROT_OK;
}

static inline uint64_t pack_xy(int32_t x, int32_t y) {
    return ((uint64_t)(uint32_t)x << 32) | (uint64_t)(uint32_t)y;
}

static inline int32_t unpack_x(uint64_t xy) {
    return (int32_t)(uint32_t)(xy >> 32);
}

static inline int32_t unpack_y(uint64_t xy) {
    return (int32_t)(uint32_t)xy;
}

static inline size_t vote_hash(uint64_t xy, uint16_t part_slot, size_t mask) {
    uint64_t h = (xy ^ ((uint64_t)part_slot * ROT_HASH_PHI)) * ROT_HASH_K1;
    return (size_t)((h ^ (h >> 32)) & (uint64_t)mask);
}

static rot_status vote_table_grow(vote_table *vt) {
    size_t next_cap = vt->cap * 2U;
    if (next_cap < vt->cap || next_cap > SIZE_MAX / sizeof *vt->slots) {
        return ROT_ERR_OVERFLOW;
    }
    vote_slot *next = calloc(next_cap, sizeof *next);
    if (next == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    size_t mask = next_cap - 1U;
    for (size_t i = 0; i < vt->cap; ++i) {
        if (vt->slots[i].part_slot == ROT_PART_EMPTY) {
            continue;
        }
        size_t pos = vote_hash(vt->slots[i].xy, vt->slots[i].part_slot, mask);
        while (next[pos].part_slot != ROT_PART_EMPTY) {
            pos = (pos + 1U) & mask;
        }
        next[pos] = vt->slots[i];
    }
    if (vt->on_heap) {
        free(vt->slots);
    }
    vt->slots = next;
    vt->cap = next_cap;
    vt->on_heap = true;
    return ROT_OK;
}

static rot_status vote_table_add(vote_table *vt, uint16_t part_slot, int32_t ox, int32_t oy) {
    uint64_t xy = pack_xy(ox, oy);
    size_t mask = vt->cap - 1U;
    size_t pos = vote_hash(xy, part_slot, mask);
    while (vt->slots[pos].part_slot != ROT_PART_EMPTY) {
        if (vt->slots[pos].part_slot == part_slot && vt->slots[pos].xy == xy) {
            if (vt->slots[pos].votes < UINT32_MAX) {
                vt->slots[pos].votes++;
            }
            return ROT_OK;
        }
        pos = (pos + 1U) & mask;
    }

    if (vt->count * 2U >= vt->cap) {
        rot_status st = vote_table_grow(vt);
        if (st != ROT_OK) {
            return st;
        }
        mask = vt->cap - 1U;
        pos = vote_hash(xy, part_slot, mask);
        while (vt->slots[pos].part_slot != ROT_PART_EMPTY) {
            pos = (pos + 1U) & mask;
        }
    }

    vt->slots[pos] = (vote_slot){
        .xy = xy,
        .part_slot = part_slot,
        .votes = 1U,
    };
    vt->count++;
    return ROT_OK;
}

static int compare_offset_desc(const void *lhs, const void *rhs) {
    const rot_offset *a = lhs;
    const rot_offset *b = rhs;
    if (a->votes != b->votes) {
        return a->votes > b->votes ? -1 : 1;
    }
    if (a->part != b->part) {
        return a->part < b->part ? -1 : 1;
    }
    if (a->y != b->y) {
        return a->y < b->y ? -1 : 1;
    }
    if (a->x != b->x) {
        return a->x < b->x ? -1 : 1;
    }
    return 0;
}

static bool offset_is_distinct(const rot_offset *chosen, size_t count, rot_offset cand) {
    for (size_t i = 0; i < count; ++i) {
        if (chosen[i].part != cand.part) {
            continue;
        }
        int64_t dx = (int64_t)chosen[i].x - (int64_t)cand.x;
        int64_t dy = (int64_t)chosen[i].y - (int64_t)cand.y;
        if (dx < 0) {
            dx = -dx;
        }
        if (dy < 0) {
            dy = -dy;
        }
        if (dx < ROT_RIVAL_DIST && dy < ROT_RIVAL_DIST) {
            return false;
        }
    }
    return true;
}

static rot_status collect_ranked_offsets(const rot_anchor_index *index, const vote_table *vt, uint32_t min_votes,
                                         bool exact_votes, rot_offset *out, size_t found, size_t capacity,
                                         size_t *out_found) {
    size_t n = 0;
    for (size_t i = 0; i < vt->cap; ++i) {
        uint32_t v = vt->slots[i].votes;
        if (vt->slots[i].part_slot != ROT_PART_EMPTY && (exact_votes ? v == min_votes : v >= min_votes)) {
            n++;
        }
    }
    if (n == 0) {
        *out_found = found;
        return ROT_OK;
    }

    rot_offset stack_buf[256];
    rot_offset *cands = stack_buf;
    if (n > 256U) {
        if (n > SIZE_MAX / sizeof *cands) {
            return ROT_ERR_OVERFLOW;
        }
        cands = malloc(n * sizeof *cands);
        if (cands == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
    }

    size_t k = 0;
    for (size_t i = 0; i < vt->cap; ++i) {
        uint32_t v = vt->slots[i].votes;
        uint16_t ps = vt->slots[i].part_slot;
        if (ps != ROT_PART_EMPTY && (exact_votes ? v == min_votes : v >= min_votes)) {
            cands[k++] = (rot_offset){
                .part = index->parts[ps - 1U].id,
                .x = unpack_x(vt->slots[i].xy),
                .y = unpack_y(vt->slots[i].xy),
                .votes = v,
            };
        }
    }
    qsort(cands, k, sizeof *cands, compare_offset_desc);

    for (size_t i = 0; i < k && found < capacity; ++i) {
        if (offset_is_distinct(out, found, cands[i])) {
            out[found++] = cands[i];
        }
    }
    if (cands != stack_buf) {
        free(cands);
    }
    *out_found = found;
    return ROT_OK;
}

static rot_status locate_probe_batch(const rot_anchor_index *index, const rot_anchor_list *list, vote_table *vt) {
    const anchor_slot *slots = index->slots;
    size_t cap = index->cap;
    uint64_t level_mask = index->level_mask;

    uint64_t batch_tags[ROT_PROBE_BATCH];
    size_t batch_home[ROT_PROBE_BATCH];
    uint32_t batch_ax[ROT_PROBE_BATCH];
    uint32_t batch_ay[ROT_PROBE_BATCH];
    size_t i = 0;

    while (i < list->count) {
        size_t bn = 0;
        while (i < list->count && bn < ROT_PROBE_BATCH) {
            uint64_t tag = key_to_tag(list->items[i].key);
            if ((tag & level_mask) == 0) {
                size_t home = slot_home(tag, cap);
                ROT_PREFETCH_R(&slots[home]);
                batch_tags[bn] = tag;
                batch_home[bn] = home;
                batch_ax[bn] = list->items[i].x;
                batch_ay[bn] = list->items[i].y;
                bn++;
            }
            ++i;
        }
        for (size_t b = 0; b < bn; ++b) {
            uint64_t tag = batch_tags[b];
            size_t pos = batch_home[b];
            while (slots[pos].key_and_part != 0) {
                uint64_t kp = slots[pos].key_and_part;
                if (slot_tag(kp) == tag) {
                    uint16_t ps = slot_part(kp);
                    if (ps == ROT_PART_SATURATED) {
                        break;
                    }
                    int64_t ox = (int64_t)slots[pos].x - (int64_t)batch_ax[b];
                    int64_t oy = (int64_t)slots[pos].y - (int64_t)batch_ay[b];
                    if (ox >= INT32_MIN && ox <= INT32_MAX && oy >= INT32_MIN && oy <= INT32_MAX) {
                        rot_status st = vote_table_add(vt, ps, (int32_t)ox, (int32_t)oy);
                        if (st != ROT_OK) {
                            return st;
                        }
                    }
                }
                pos = pos + 1U == cap ? 0 : pos + 1U;
            }
        }
    }
    return ROT_OK;
}

rot_status rot_anchor_index_locate_min(const rot_anchor_index *index, const rot_anchor_list *list, uint32_t min_votes,
                                       rot_offset *out, size_t capacity, size_t *out_count) {
    if (index == NULL || list == NULL || out_count == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (capacity > 0 && out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (list->count > 0 && list->items == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (capacity == 0 || list->count == 0 || index->count == 0) {
        *out_count = 0;
        return ROT_OK;
    }

    vote_slot stack_slots[ROT_VOTE_STACK_CAP] = {0};
    vote_table vt = {
        .slots = stack_slots,
        .cap = ROT_VOTE_STACK_CAP,
        .count = 0,
        .on_heap = false,
    };

    rot_status st = locate_probe_batch(index, list, &vt);
    size_t found = 0;
    if (st == ROT_OK) {
        if (min_votes >= 2U) {
            st = collect_ranked_offsets(index, &vt, min_votes, false, out, 0, capacity, &found);
        } else {
            st = collect_ranked_offsets(index, &vt, 2U, false, out, 0, capacity, &found);
            if (st == ROT_OK && found < capacity) {
                st = collect_ranked_offsets(index, &vt, 1U, true, out, found, capacity, &found);
            }
        }
    }

    if (vt.on_heap) {
        free(vt.slots);
    }
    if (st != ROT_OK) {
        return st;
    }
    *out_count = found;
    return ROT_OK;
}

size_t rot_anchor_index_locate(const rot_anchor_index *index, const rot_anchor_list *list, rot_offset *out,
                               size_t capacity) {
    size_t count = 0;
    if (rot_anchor_index_locate_min(index, list, 1U, out, capacity, &count) != ROT_OK) {
        return 0;
    }
    return count;
}

static bool probe_has_placement(const rot_anchor_index *index, uint64_t tag, uint16_t part_slot, int32_t x, int32_t y) {
    const anchor_slot *slots = index->slots;
    size_t cap = index->cap;
    size_t pos = slot_home(tag, cap);
    while (slots[pos].key_and_part != 0) {
        uint64_t kp = slots[pos].key_and_part;
        if (slot_tag(kp) == tag && slot_part(kp) == part_slot && slots[pos].x == x && slots[pos].y == y) {
            return true;
        }
        pos = pos + 1U == cap ? 0 : pos + 1U;
    }
    return false;
}

static bool part_shift_fits(const rot_anchor_index *index, uint16_t from_slot, int32_t dx, int32_t dy) {
    for (size_t i = 0; i < index->cap; ++i) {
        uint64_t kp = index->slots[i].key_and_part;
        if (kp == 0 || slot_part(kp) != from_slot) {
            continue;
        }
        int64_t nx = (int64_t)index->slots[i].x + (int64_t)dx;
        int64_t ny = (int64_t)index->slots[i].y + (int64_t)dy;
        if (nx < INT32_MIN || nx > INT32_MAX || ny < INT32_MIN || ny > INT32_MAX) {
            return false;
        }
    }
    return true;
}

rot_status rot_anchor_index_join_checked(rot_anchor_index *index, uint32_t from, uint32_t to, int32_t dx, int32_t dy) {
    if (index == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (from == to && dx == 0 && dy == 0) {
        return ROT_OK;
    }
    uint16_t from_slot = part_find(index, from);
    if (from_slot == ROT_PART_EMPTY) {
        return ROT_OK;
    }
    if (!part_shift_fits(index, from_slot, dx, dy)) {
        return ROT_ERR_OVERFLOW;
    }

    uint16_t to_slot = from == to ? from_slot : part_find(index, to);
    bool merge_into_existing = to_slot != ROT_PART_EMPTY && to_slot != from_slot;
    if (to_slot == ROT_PART_EMPTY) {
        index->parts[from_slot - 1U].id = to;
        to_slot = from_slot;
    }

    if (!merge_into_existing) {
        for (size_t j = 0; j < index->cap; ++j) {
            uint64_t kp = index->slots[j].key_and_part;
            if (kp != 0 && slot_part(kp) == from_slot) {
                index->slots[j].x += dx;
                index->slots[j].y += dy;
            }
        }
        return ROT_OK;
    }

    size_t i = 0;
    while (i < index->cap) {
        uint64_t kp = index->slots[i].key_and_part;
        if (kp == 0 || slot_part(kp) != from_slot) {
            ++i;
            continue;
        }
        int32_t nx = (int32_t)((int64_t)index->slots[i].x + (int64_t)dx);
        int32_t ny = (int32_t)((int64_t)index->slots[i].y + (int64_t)dy);
        uint64_t tag = slot_tag(kp);
        if (probe_has_placement(index, tag, to_slot, nx, ny)) {
            delete_slot_at(index, i);
            continue;
        }
        index->slots[i] = (anchor_slot){
            .key_and_part = pack_slot(tag, to_slot),
            .x = nx,
            .y = ny,
        };
        ++i;
    }
    index->parts[from_slot - 1U] = (part_entry){0};
    return ROT_OK;
}

void rot_anchor_index_join(rot_anchor_index *index, uint32_t from, uint32_t to, int32_t dx, int32_t dy) {
    (void)rot_anchor_index_join_checked(index, from, to, dx, dy);
}
