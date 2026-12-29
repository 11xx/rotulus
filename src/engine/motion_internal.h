#ifndef ROT_ENGINE_MOTION_INTERNAL_H
#define ROT_ENGINE_MOTION_INTERNAL_H

#include "engine/crew.h"
#include "engine/motion.h"

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef ROT_HAVE_X86_AVX2
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define ROT_HAVE_X86_AVX2 1
#else
#define ROT_HAVE_X86_AVX2 0
#endif
#endif

#if defined(__has_attribute)
#define ROT_MOTION_HAS_TARGET_CLONES __has_attribute(target_clones)
#else
#define ROT_MOTION_HAS_TARGET_CLONES 0
#endif

#if ROT_HAVE_X86_AVX2 && ROT_MOTION_HAS_TARGET_CLONES && defined(__GLIBC__)
#if defined(__clang__)
#define ROT_MOTION_HOT __attribute__((target_clones("avx2", "default")))
#else
#define ROT_MOTION_HOT __attribute__((target_clones("avx2,fma", "default")))
#endif
#else
#define ROT_MOTION_HOT
#endif

#define ROT_RIVAL_DIST_SQ 16.0

enum {
    ROT_MOTION_BLOCK = 24,
    ROT_MOTION_MIN_FFT = 16,
    ROT_MOTION_MAX_DIM = 32768,
    ROT_MOTION_MIN_VIEW_BLOCKS = 4,
    ROT_MOTION_TOP_PEAKS = 24,
    ROT_MOTION_TILE_KEEP = 128,
    ROT_MOTION_MAX_CANDS = 128,
    ROT_MOTION_MAX_REFINE = 5,
    ROT_MOTION_SUBPIX_BLOCKS = 24,
    ROT_MOTION_SUBPIX_ITERS = 6,
    ROT_MOTION_VAR_FLOOR = 64,
    ROT_MOTION_PLACES = 32, /* that are scored together */
    ROT_MOTION_EVAL_BLOCKS = 4096, /* that are correlated before they are added up */
};

static_assert(ROT_MOTION_BLOCK == 24, "block24 mask fast path assumes 24-pixel blocks");

typedef struct rot_motion_fft_plan {
    uint32_t n;
    uint32_t m;
    uint32_t *bitrev;
    uint32_t *bitrev_half;
    float *stage_cos;
    float *stage_sin;
    float *hstage_cos;
    float *hstage_sin;
    float *unpack_cos;
    float *unpack_sin;
} rot_motion_fft_plan;

typedef struct rot_motion_fft2d {
    uint32_t fw;
    uint32_t fh;
    uint32_t col_stride;
    rot_motion_fft_plan x_plan;
    rot_motion_fft_plan y_plan;
} rot_motion_fft2d;

typedef struct rot_motion_cand {
    int32_t dx;
    int32_t dy;
    double score;
} rot_motion_cand;

typedef struct rot_motion_eval {
    double x;
    double y;
    double agreement;
    double mean_corr;
    double rank_score;
    uint32_t blocks;
    uint32_t agreed;
} rot_motion_eval;

typedef struct rot_motion_peak {
    uint32_t x;
    uint32_t y;
    float val;
} rot_motion_peak;

struct rot_motion_work {
    uint32_t width;
    uint32_t height;
    uint32_t scale;
    uint32_t rw;
    uint32_t rh;
    uint32_t crw;
    uint32_t crh;
    uint32_t min_ov_w;
    uint32_t min_ov_h;
    bool has_coarse_fft;
    rot_motion_fft2d fft_full;
    rot_motion_fft2d fft_coarse;
    uint8_t *red_a;
    uint8_t *red_b;
    uint8_t *rmask_a;
    uint8_t *rmask_b;
    uint8_t *cred_a;
    uint8_t *cred_b;
    uint8_t *cmask_a;
    uint8_t *cmask_b;
    float *spec_a_re;
    float *spec_a_im;
    float *spec_b_re;
    float *spec_b_im;
    float *spatial;
    float *batch_re;
    float *batch_im;
    bool target_active;
    bool target_has_detail;
    bool target_spec_ready;
    bool target_coarse_ready;
    bool target_mask_empty;
    uint64_t target_luma_h0;
    uint64_t target_luma_h1;
    uint64_t target_mask_h0;
    uint64_t target_mask_h1;
};

static inline bool rot_motion_block24_mask_clear(const uint8_t *mask, uint32_t stride, uint32_t x, uint32_t y) {
    if (mask == NULL) {
        return true;
    }
    const uint8_t *row = mask + (size_t)y * stride + x;
    for (uint32_t j = 0; j < ROT_MOTION_BLOCK; j++) {
        uint64_t a = 0;
        uint64_t b = 0;
        uint64_t c = 0;
        memcpy(&a, row, sizeof a);
        memcpy(&b, row + 8u, sizeof b);
        memcpy(&c, row + 16u, sizeof c);
        if ((a | b | c) != 0u) {
            return false;
        }
        row += stride;
    }
    return true;
}

static inline bool rot_motion_rect_mask_clear(const uint8_t *mask, uint32_t stride, uint32_t x, uint32_t y, uint32_t bw,
                                              uint32_t bh) {
    if (mask == NULL) {
        return true;
    }
    const uint8_t *row = mask + (size_t)y * stride + x;
    for (uint32_t j = 0; j < bh; j++) {
        uint32_t i = 0;
        while (i + 8u <= bw) {
            uint64_t v = 0;
            memcpy(&v, row + i, sizeof v);
            if (v != 0u) {
                return false;
            }
            i += 8u;
        }
        while (i < bw) {
            if (row[i] != 0u) {
                return false;
            }
            i++;
        }
        row += stride;
    }
    return true;
}

static inline int32_t rot_motion_clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static inline double rot_motion_clamp_d(double v, double lo, double hi) {
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static inline double rot_motion_dist_sq(double x0, double y0, double x1, double y1) {
    double dx = x0 - x1;
    double dy = y0 - y1;
    return dx * dx + dy * dy;
}

void *rot_motion_alloc_aligned(size_t bytes);

rot_status rot_motion_fft2d_init(uint32_t fw, uint32_t fh, rot_motion_fft2d *out);
void rot_motion_fft2d_deinit(rot_motion_fft2d *f);
void rot_motion_fft_plane(rot_motion_work *w, const rot_motion_fft2d *f, const uint8_t *p, const uint8_t *m,
                          uint32_t rw, uint32_t rh, float *spec_re, float *spec_im);
void rot_motion_phase_corr(rot_motion_work *w, const rot_motion_fft2d *f, const uint8_t *pa, const uint8_t *ma,
                           const uint8_t *pb, const uint8_t *mb, uint32_t rw, uint32_t rh, bool reuse_b_spec);
uint32_t rot_motion_extract_peaks(const float *corr, uint32_t fw, uint32_t fh, rot_motion_peak *out,
                                  uint32_t max_peaks);

double rot_motion_score_coarse(const uint8_t *pa, const uint8_t *ma, const uint8_t *pb, const uint8_t *mb, uint32_t pw,
                               uint32_t ph, uint32_t bsz, int32_t dx, int32_t dy, uint32_t max_blocks);
void rot_motion_refine_int(const rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                           const uint8_t *b_mask, int32_t start_x, int32_t start_y, uint32_t start_step,
                           int32_t *out_dx, int32_t *out_dy);
rot_motion_eval rot_motion_eval_at(const rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask,
                                   const rot_plane *b, const uint8_t *b_mask, double x, double y);
rot_motion_eval rot_motion_refine_subpix(const rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask,
                                         const rot_plane *b, const uint8_t *b_mask, int32_t dx0, int32_t dy0,
                                         uint32_t iters);
double rot_motion_ring_rival(const rot_motion_work *w, const rot_plane *a, const uint8_t *a_mask, const rot_plane *b,
                             const uint8_t *b_mask, const rot_motion_eval *winner);

#endif
