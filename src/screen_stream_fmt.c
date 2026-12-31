#include "screen_stream_fmt.h"

#include <limits.h>
#include <math.h>
#include <string.h>

#include <pthread.h>

#include <wayland-client-protocol.h>

#if defined(__x86_64__) && defined(__GLIBC__)
#define ROT_AVX2_CLONES __attribute__((target_clones("avx2", "default")))
#else
#define ROT_AVX2_CLONES
#endif

enum {
    HDR_CHUNK_PIXELS = 64,
    TEN_BIT_LEVELS = 1024,
    ENCODE_FIRST = 0x39000000, /* bits of 2^-13, below which a linear value encodes to 0 */
    ENCODE_LAST = 0x3F800000, /* bits of 1.0, from which on it encodes to 255 */
    ENCODE_SHIFT = 16,
    ENCODE_STEPS = ((ENCODE_LAST - ENCODE_FIRST) >> ENCODE_SHIFT) + 1,
};

static const double PIXEL_MARGIN = 1e-6;

typedef struct hdr_chunk {
    float r[HDR_CHUNK_PIXELS];
    float g[HDR_CHUNK_PIXELS];
    float b[HDR_CHUNK_PIXELS];
} hdr_chunk;

/* A step covers the floats that share all but their low ENCODE_SHIFT bits. The byte for them rises at most once: encoded
 * holds the first byte, and above its eight bits the low bits from which on the byte is one higher. */
typedef struct tone_tables {
    float linear[ROT_COLOR_TF_COUNT][TEN_BIT_LEVELS];
    int32_t encoded[ENCODE_STEPS];
} tone_tables;

static tone_tables tone;
static pthread_once_t tone_once = PTHREAD_ONCE_INIT;

/* A half goes up on both sides of zero, so that a shift by whole pixels changes no length. The margin takes in the
 * halves that a product of doubles just misses. */
static bool round_scaled_i64(int64_t coord, double scale, int64_t *out) {
    if (!isfinite(scale) || scale <= 0.0) {
        return false;
    }
    double scaled = (double)coord * scale;
    if (!isfinite(scaled) || scaled < -4.0e15 || scaled > 4.0e15) {
        return false;
    }
    *out = (int64_t)floor(scaled + 0.5 + PIXEL_MARGIN);
    return true;
}

static bool fits_i32(int64_t v) {
    return v >= (int64_t)INT32_MIN && v <= (int64_t)INT32_MAX;
}

static int64_t clamp_i64(int64_t v, int64_t lo, int64_t hi) {
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

/* The nearest byte to c / 1023 and c / 65535 of full scale. */
static inline uint32_t round_u10_to_u8(uint32_t c) {
    uint32_t v = c * 255U + 511U;
    return (v + (v >> 10U) + 1U) >> 10U;
}

static inline uint32_t round_u16_to_u8(uint32_t c) {
    uint32_t v = c * 255U + 32767U;
    return (v + (v >> 16U) + 1U) >> 16U;
}

static float sanitize_fp16_channel(float v) {
    if (isnan(v) || v <= 0.0f) {
        return 0.0f;
    }
    if (isinf(v)) {
        return 10000.0f;
    }
    return v;
}

static uint8_t float_unit_to_u8(float v) {
    if (isnan(v) || v <= 0.0f) {
        return 0U;
    }
    if (v >= 1.0f) {
        return 255U;
    }
    return (uint8_t)(v * 255.0f + 0.5f);
}

static float srgb_eotf(float c) {
    if (c <= 0.0f) {
        return 0.0f;
    }
    if (c <= 0.04045f) {
        return c / 12.92f;
    }
    return powf((c + 0.055f) / 1.055f, 2.4f);
}

static float srgb_oetf(float c) {
    if (isnan(c) || c <= 0.0f) {
        return 0.0f;
    }
    if (c >= 1.0f) {
        return 1.0f;
    }
    if (c <= 0.0031308f) {
        return 12.92f * c;
    }
    return 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
}

static float pq_eotf_rel(float e) {
    static const float m1 = 2610.0f / 16384.0f;
    static const float m2 = 2523.0f / 32.0f;
    static const float c1 = 3424.0f / 4096.0f;
    static const float c2 = 2413.0f / 128.0f;
    static const float c3 = 2392.0f / 128.0f;
    static const float sdr_white_nits = 203.0f;

    if (isnan(e) || e <= 0.0f) {
        return 0.0f;
    }
    if (e >= 1.0f) {
        return 10000.0f / sdr_white_nits;
    }
    float ep = powf(e, 1.0f / m2);
    float num = ep - c1;
    if (num <= 0.0f) {
        return 0.0f;
    }
    float den = c2 - c3 * ep;
    if (den < 1e-12f) {
        den = 1e-12f;
    }
    float nits = 10000.0f * powf(num / den, 1.0f / m1);
    return nits / sdr_white_nits;
}

static float hlg_inv_oetf(float e) {
    static const float a = 0.17883277f;
    static const float b = 0.28466892f;
    static const float c = 0.55991073f;

    if (isnan(e) || e <= 0.0f) {
        return 0.0f;
    }
    if (e >= 1.0f) {
        return 1.0f;
    }
    if (e <= 0.5f) {
        return (e * e) / 3.0f;
    }
    return (expf((e - c) / a) + b) / 12.0f;
}

int rot_shm_format_rank(uint32_t wl_format) {
    switch (wl_format) {
    case WL_SHM_FORMAT_XRGB8888:
        return 1;
    case WL_SHM_FORMAT_XBGR8888:
        return 2;
    case WL_SHM_FORMAT_ARGB8888:
        return 3;
    case WL_SHM_FORMAT_ABGR8888:
        return 4;
    case WL_SHM_FORMAT_RGBX8888:
        return 5;
    case WL_SHM_FORMAT_RGBA8888:
        return 6;
    case WL_SHM_FORMAT_BGRX8888:
        return 7;
    case WL_SHM_FORMAT_BGRA8888:
        return 8;
    case WL_SHM_FORMAT_RGB888:
        return 9;
    case WL_SHM_FORMAT_BGR888:
        return 10;
    case WL_SHM_FORMAT_XRGB2101010:
        return 11;
    case WL_SHM_FORMAT_ARGB2101010:
        return 12;
    case WL_SHM_FORMAT_XBGR2101010:
        return 13;
    case WL_SHM_FORMAT_ABGR2101010:
        return 14;
    case WL_SHM_FORMAT_XBGR16161616:
        return 15;
    case WL_SHM_FORMAT_ABGR16161616:
        return 16;
    case WL_SHM_FORMAT_XBGR16161616F:
        return 17;
    case WL_SHM_FORMAT_ABGR16161616F:
        return 18;
    default:
        return 0;
    }
}

int rot_shm_format_rank_for_color(uint32_t wl_format, rot_color_desc color) {
    int sdr_rank = rot_shm_format_rank(wl_format);
    if (sdr_rank == 0 || rot_color_desc_is_sdr(color)) {
        return sdr_rank;
    }
    switch (wl_format) {
    case WL_SHM_FORMAT_XBGR16161616F:
        return 1;
    case WL_SHM_FORMAT_ABGR16161616F:
        return 2;
    case WL_SHM_FORMAT_XBGR16161616:
        return 3;
    case WL_SHM_FORMAT_ABGR16161616:
        return 4;
    case WL_SHM_FORMAT_XRGB2101010:
        return 5;
    case WL_SHM_FORMAT_ARGB2101010:
        return 6;
    case WL_SHM_FORMAT_XBGR2101010:
        return 7;
    case WL_SHM_FORMAT_ABGR2101010:
        return 8;
    default:
        return 8 + sdr_rank;
    }
}

bool rot_shm_format_is_direct(uint32_t wl_format) {
    int r = rot_shm_format_rank(wl_format);
    return r >= 1 && r <= 4;
}

bool rot_shm_format_is_bgr(uint32_t wl_format) {
    return wl_format == WL_SHM_FORMAT_XRGB8888 || wl_format == WL_SHM_FORMAT_ARGB8888;
}

bool rot_shm_format_is_16bit(uint32_t wl_format) {
    return wl_format == WL_SHM_FORMAT_XBGR16161616 || wl_format == WL_SHM_FORMAT_ABGR16161616 ||
           wl_format == WL_SHM_FORMAT_XBGR16161616F || wl_format == WL_SHM_FORMAT_ABGR16161616F;
}

uint32_t rot_shm_format_bpp(uint32_t wl_format) {
    if (rot_shm_format_rank(wl_format) == 0) {
        return 0U;
    }
    if (wl_format == WL_SHM_FORMAT_RGB888 || wl_format == WL_SHM_FORMAT_BGR888) {
        return 3U;
    }
    if (rot_shm_format_is_16bit(wl_format)) {
        return 8U;
    }
    return 4U;
}

float rot_fp16_to_float(uint16_t bits) {
    uint32_t sign = ((uint32_t)bits >> 15U) & 1U;
    uint32_t exp = ((uint32_t)bits >> 10U) & 0x1FU;
    uint32_t mant = (uint32_t)bits & 0x3FFU;
    uint32_t fbits = 0U;
    if (exp == 0U) {
        if (mant == 0U) {
            fbits = sign << 31U;
            float z = 0.0f;
            memcpy(&z, &fbits, sizeof z);
            return z;
        }
        float sub = (float)mant * (1.0f / 16777216.0f);
        return sign != 0U ? -sub : sub;
    }
    if (exp == 31U) {
        fbits = (sign << 31U) | (0xFFU << 23U) | (mant << 13U);
    } else {
        fbits = (sign << 31U) | ((exp + 112U) << 23U) | (mant << 13U);
    }
    float out = 0.0f;
    memcpy(&out, &fbits, sizeof out);
    return out;
}

/* HLG stays scene light here, because its display light depends on all three channels. */
static float to_linear(float v, rot_color_tf tf) {
    v = sanitize_fp16_channel(v);
    switch (tf) {
    case ROT_COLOR_TF_SRGB:
        return srgb_eotf(v);
    case ROT_COLOR_TF_PQ:
        return pq_eotf_rel(v);
    case ROT_COLOR_TF_HLG:
        return hlg_inv_oetf(v);
    case ROT_COLOR_TF_LINEAR:
        break;
    }
    return v;
}

static int32_t encode_bits(int32_t bits) {
    float v = 0.0f;
    memcpy(&v, &bits, sizeof v);
    return (int32_t)float_unit_to_u8(srgb_oetf(v));
}

static void build_tone_tables(void) {
    for (int tf = 0; tf < ROT_COLOR_TF_COUNT; ++tf) {
        for (uint32_t c = 0; c < TEN_BIT_LEVELS; ++c) {
            tone.linear[tf][c] = to_linear((float)c * (1.0f / 1023.0f), (rot_color_tf)tf);
        }
    }
    for (int32_t i = 0; i < ENCODE_STEPS; ++i) {
        const int32_t start = ENCODE_FIRST + (i << ENCODE_SHIFT);
        const int32_t byte = encode_bits(start);
        int32_t low = start;
        int32_t high = start + (1 << ENCODE_SHIFT);
        while (high - low > 1) {
            int32_t mid = low + (high - low) / 2;
            if (encode_bits(mid) > byte) {
                high = mid;
            } else {
                low = mid;
            }
        }
        tone.encoded[i] = ((high - start) << 8) | byte;
    }
}

static inline uint32_t encode_srgb8(float v) {
    int32_t bits = 0;
    memcpy(&bits, &v, sizeof bits);
    bits = bits < ENCODE_FIRST ? ENCODE_FIRST : bits;
    bits = bits > ENCODE_LAST ? ENCODE_LAST : bits;
    int32_t entry = tone.encoded[(bits - ENCODE_FIRST) >> ENCODE_SHIFT];
    return (uint32_t)((entry & 0xFF) + ((bits & 0xFFFF) >= (entry >> 8) ? 1 : 0));
}

/* ITU-R BT.2100 OOTF (gamma=1.2) on a 1000-nit reference display, relative to 203-nit SDR white. */
static void hlg_to_display(hdr_chunk *px, uint32_t n, rot_color_primaries primaries) {
    bool wide = primaries == ROT_COLOR_PRIM_BT2020;
    float last = -1.0f;
    float gain = 0.0f;
    for (uint32_t i = 0; i < n; ++i) {
        float ys = wide ? (0.2627f * px->r[i] + 0.6780f * px->g[i] + 0.0593f * px->b[i])
                        : (0.2126f * px->r[i] + 0.7152f * px->g[i] + 0.0722f * px->b[i]);
        if (ys != last) {
            gain = (ys > 0.0f) ? (powf(ys, 0.2f) * (1000.0f / 203.0f)) : 0.0f;
            last = ys;
        }
        px->r[i] *= gain;
        px->g[i] *= gain;
        px->b[i] *= gain;
    }
}

ROT_AVX2_CLONES
static void bt2020_to_bt709(hdr_chunk *restrict px, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        float r = px->r[i];
        float g = px->g[i];
        float b = px->b[i];
        float lr = 1.6604910f * r - 0.5876411f * g - 0.0728499f * b;
        float lg = -0.1245505f * r + 1.1328999f * g - 0.0083494f * b;
        float lb = -0.0181508f * r - 0.1005789f * g + 1.1187297f * b;
        px->r[i] = lr > 0.0f ? lr : 0.0f;
        px->g[i] = lg > 0.0f ? lg : 0.0f;
        px->b[i] = lb > 0.0f ? lb : 0.0f;
    }
}

/* C1 shoulder rolloff: identity up to 0.8 linear, soft hyperbolic compression above into [0.8, 1.0). Both arms of each
 * choice are computed first, because the compiler does not vectorize a division under a condition. */
ROT_AVX2_CLONES
static void encode_chunk(const hdr_chunk *restrict px, uint32_t n, uint8_t *restrict dst) {
    static const float knee = 0.8f;
    static const float headroom = 0.2f;
    uint32_t out[HDR_CHUNK_PIXELS];
    for (uint32_t i = 0; i < n; ++i) {
        float peak = px->r[i] > px->g[i] ? px->r[i] : px->g[i];
        peak = px->b[i] > peak ? px->b[i] : peak;
        float bright = peak > knee ? peak : knee;
        float excess = bright - knee;
        float mapped = knee + headroom * (excess / (excess + headroom));
        float rolled = mapped / bright;
        float scale = peak > knee ? rolled : 1.0f;
        out[i] = encode_srgb8(px->r[i] * scale) | (encode_srgb8(px->g[i] * scale) << 8U) |
                 (encode_srgb8(px->b[i] * scale) << 16U) | 0xFF000000U;
    }
    memcpy(dst, out, (size_t)n * sizeof *out);
}

/* px holds linear light, or scene light for HLG. */
static void tone_map_chunk(hdr_chunk *px, uint32_t n, rot_color_desc color, uint8_t *dst) {
    if (color.tf == ROT_COLOR_TF_HLG) {
        hlg_to_display(px, n, color.primaries);
    }
    if (color.primaries == ROT_COLOR_PRIM_BT2020) {
        bt2020_to_bt709(px, n);
    }
    encode_chunk(px, n, dst);
}

void rot_hdr_rgb_to_srgb8(float r, float g, float b, rot_color_desc color, uint8_t dst[4]) {
    pthread_once(&tone_once, build_tone_tables);
    hdr_chunk px = {{to_linear(r, color.tf)}, {to_linear(g, color.tf)}, {to_linear(b, color.tf)}};
    tone_map_chunk(&px, 1U, color, dst);
}

/* Whether red is in the low bits of a 10-bit pixel. */
static bool format_is_red_first(uint32_t wl_format) {
    return wl_format == WL_SHM_FORMAT_XBGR2101010 || wl_format == WL_SHM_FORMAT_ABGR2101010;
}

static bool format_is_10bit(uint32_t wl_format) {
    return format_is_red_first(wl_format) || wl_format == WL_SHM_FORMAT_XRGB2101010 ||
           wl_format == WL_SHM_FORMAT_ARGB2101010;
}

ROT_AVX2_CLONES
static void convert_row_sdr_10(const uint8_t *restrict src, uint32_t count, bool red_first, uint8_t *restrict dst) {
    const uint32_t red = red_first ? 0U : 20U;
    const uint32_t blue = 20U - red;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t v = 0U;
        memcpy(&v, src + (size_t)i * 4U, sizeof v);
        v = round_u10_to_u8((v >> red) & 0x3FFU) | (round_u10_to_u8((v >> 10U) & 0x3FFU) << 8U) |
            (round_u10_to_u8((v >> blue) & 0x3FFU) << 16U) | 0xFF000000U;
        memcpy(dst + (size_t)i * 4U, &v, sizeof v);
    }
}

static void convert_row_sdr_8_10(const uint8_t *src, uint32_t count, uint32_t wl_format, uint8_t *dst) {
    switch (wl_format) {
    case WL_SHM_FORMAT_XRGB8888:
    case WL_SHM_FORMAT_ARGB8888:
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t *p = src + (size_t)i * 4U;
            uint8_t *d = dst + (size_t)i * 4U;
            d[0] = p[2];
            d[1] = p[1];
            d[2] = p[0];
            d[3] = 255U;
        }
        return;
    case WL_SHM_FORMAT_XBGR8888:
    case WL_SHM_FORMAT_ABGR8888:
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t *p = src + (size_t)i * 4U;
            uint8_t *d = dst + (size_t)i * 4U;
            d[0] = p[0];
            d[1] = p[1];
            d[2] = p[2];
            d[3] = 255U;
        }
        return;
    case WL_SHM_FORMAT_RGBX8888:
    case WL_SHM_FORMAT_RGBA8888:
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t *p = src + (size_t)i * 4U;
            uint8_t *d = dst + (size_t)i * 4U;
            d[0] = p[3];
            d[1] = p[2];
            d[2] = p[1];
            d[3] = 255U;
        }
        return;
    case WL_SHM_FORMAT_BGRX8888:
    case WL_SHM_FORMAT_BGRA8888:
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t *p = src + (size_t)i * 4U;
            uint8_t *d = dst + (size_t)i * 4U;
            d[0] = p[1];
            d[1] = p[2];
            d[2] = p[3];
            d[3] = 255U;
        }
        return;
    case WL_SHM_FORMAT_RGB888:
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t *p = src + (size_t)i * 3U;
            uint8_t *d = dst + (size_t)i * 4U;
            d[0] = p[2];
            d[1] = p[1];
            d[2] = p[0];
            d[3] = 255U;
        }
        return;
    case WL_SHM_FORMAT_BGR888:
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t *p = src + (size_t)i * 3U;
            uint8_t *d = dst + (size_t)i * 4U;
            d[0] = p[0];
            d[1] = p[1];
            d[2] = p[2];
            d[3] = 255U;
        }
        return;
    case WL_SHM_FORMAT_XRGB2101010:
    case WL_SHM_FORMAT_ARGB2101010:
    case WL_SHM_FORMAT_XBGR2101010:
    case WL_SHM_FORMAT_ABGR2101010:
        convert_row_sdr_10(src, count, format_is_red_first(wl_format), dst);
        return;
    default:
        for (uint32_t i = 0; i < count; ++i) {
            uint8_t *d = dst + (size_t)i * 4U;
            d[0] = 0U;
            d[1] = 0U;
            d[2] = 0U;
            d[3] = 255U;
        }
        return;
    }
}

ROT_AVX2_CLONES
static void convert_row_unorm16(const uint8_t *restrict src, uint32_t count, uint8_t *restrict dst) {
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t v = 0U;
        memcpy(&v, src + (size_t)i * 8U, sizeof v);
        uint32_t low = (uint32_t)v;
        uint32_t blue = (uint32_t)(v >> 32U) & 0xFFFFU;
        uint32_t px = round_u16_to_u8(low & 0xFFFFU) | (round_u16_to_u8(low >> 16U) << 8U) |
                      (round_u16_to_u8(blue) << 16U) | 0xFF000000U;
        memcpy(dst + (size_t)i * 4U, &px, sizeof px);
    }
}

/* What sanitize_fp16_channel makes of rot_fp16_to_float, without branches. */
static inline float fp16_light(uint32_t bits) {
    uint32_t size = bits & 0x7FFFU;
    uint32_t normal_bits = (size << 13U) + (112U << 23U);
    float normal = 0.0f;
    memcpy(&normal, &normal_bits, sizeof normal);
    float subnormal = (float)(int32_t)size * (1.0f / 16777216.0f);
    float v = size < 0x400U ? subnormal : normal;
    v = size == 0x7C00U ? 10000.0f : v;
    return (size > 0x7C00U || bits > 0x7FFFU) ? 0.0f : v;
}

ROT_AVX2_CLONES
static void unpack_fp16(const uint8_t *restrict src, uint32_t n, hdr_chunk *restrict px) {
    for (uint32_t i = 0; i < n; ++i) {
        uint64_t v = 0U;
        memcpy(&v, src + (size_t)i * 8U, sizeof v);
        px->r[i] = fp16_light((uint32_t)v & 0xFFFFU);
        px->g[i] = fp16_light((uint32_t)(v >> 16U) & 0xFFFFU);
        px->b[i] = fp16_light((uint32_t)(v >> 32U) & 0xFFFFU);
    }
}

static void unpack_unorm16(const uint8_t *src, uint32_t n, hdr_chunk *px) {
    for (uint32_t i = 0; i < n; ++i) {
        uint16_t ch[4] = {0};
        memcpy(ch, src + (size_t)i * 8U, sizeof ch);
        px->r[i] = (float)ch[0] * (1.0f / 65535.0f);
        px->g[i] = (float)ch[1] * (1.0f / 65535.0f);
        px->b[i] = (float)ch[2] * (1.0f / 65535.0f);
    }
}

static void unpack_8bit(const uint8_t *src, uint32_t n, uint32_t wl_format, hdr_chunk *px) {
    uint8_t rgba[HDR_CHUNK_PIXELS * 4];
    convert_row_sdr_8_10(src, n, wl_format, rgba);
    for (uint32_t i = 0; i < n; ++i) {
        px->r[i] = (float)rgba[i * 4U] * (1.0f / 255.0f);
        px->g[i] = (float)rgba[i * 4U + 1U] * (1.0f / 255.0f);
        px->b[i] = (float)rgba[i * 4U + 2U] * (1.0f / 255.0f);
    }
}

ROT_AVX2_CLONES
static void unpack_linear_10(const uint8_t *restrict src, uint32_t n, bool red_first, const float *restrict linear,
                             hdr_chunk *restrict px) {
    const uint32_t red = red_first ? 0U : 20U;
    const uint32_t blue = 20U - red;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t v = 0U;
        memcpy(&v, src + (size_t)i * 4U, sizeof v);
        px->r[i] = linear[(v >> red) & 0x3FFU];
        px->g[i] = linear[(v >> 10U) & 0x3FFU];
        px->b[i] = linear[(v >> blue) & 0x3FFU];
    }
}

/* Neighbours are often equal, and the curves are slow. */
static void channel_to_linear(float *v, uint32_t n, rot_color_tf tf) {
    float last = 0.0f;
    float linear = to_linear(last, tf);
    for (uint32_t i = 0; tf != ROT_COLOR_TF_LINEAR && i < n; ++i) {
        if (v[i] != last) {
            last = v[i];
            linear = to_linear(last, tf);
        }
        v[i] = linear;
    }
}

static void unpack_linear(const uint8_t *src, uint32_t n, uint32_t wl_format, rot_color_tf tf, hdr_chunk *px) {
    if (format_is_10bit(wl_format)) {
        unpack_linear_10(src, n, format_is_red_first(wl_format), tone.linear[tf], px);
        return;
    }
    if (wl_format == WL_SHM_FORMAT_XBGR16161616 || wl_format == WL_SHM_FORMAT_ABGR16161616) {
        unpack_unorm16(src, n, px);
    } else if (rot_shm_format_is_16bit(wl_format)) {
        unpack_fp16(src, n, px);
    } else {
        unpack_8bit(src, n, wl_format, px);
    }
    channel_to_linear(px->r, n, tf);
    channel_to_linear(px->g, n, tf);
    channel_to_linear(px->b, n, tf);
}

ROT_AVX2_CLONES
static void pack_unit_chunk(const hdr_chunk *restrict px, uint32_t n, uint8_t *restrict dst) {
    for (uint32_t i = 0; i < n; ++i) {
        float r = px->r[i] < 1.0f ? px->r[i] : 1.0f;
        float g = px->g[i] < 1.0f ? px->g[i] : 1.0f;
        float b = px->b[i] < 1.0f ? px->b[i] : 1.0f;
        uint32_t v = (uint32_t)(int32_t)(r * 255.0f + 0.5f) | ((uint32_t)(int32_t)(g * 255.0f + 0.5f) << 8U) |
                     ((uint32_t)(int32_t)(b * 255.0f + 0.5f) << 16U) | 0xFF000000U;
        memcpy(dst + (size_t)i * 4U, &v, sizeof v);
    }
}

static void convert_row_fp16(const uint8_t *src, uint32_t count, uint8_t *dst) {
    hdr_chunk px;
    for (uint32_t off = 0; off < count; off += (uint32_t)HDR_CHUNK_PIXELS) {
        uint32_t n = count - off < (uint32_t)HDR_CHUNK_PIXELS ? count - off : (uint32_t)HDR_CHUNK_PIXELS;
        unpack_fp16(src + (size_t)off * 8U, n, &px);
        pack_unit_chunk(&px, n, dst + (size_t)off * 4U);
    }
}

void rot_shm_convert_row(const uint8_t *src, uint32_t count, uint32_t wl_format, rot_color_desc color, uint8_t *dst) {
    if (count == 0U) {
        return;
    }
    if (rot_color_desc_is_sdr(color)) {
        if (wl_format == WL_SHM_FORMAT_XBGR16161616 || wl_format == WL_SHM_FORMAT_ABGR16161616) {
            convert_row_unorm16(src, count, dst);
        } else if (rot_shm_format_is_16bit(wl_format)) {
            convert_row_fp16(src, count, dst);
        } else {
            convert_row_sdr_8_10(src, count, wl_format, dst);
        }
        return;
    }
    pthread_once(&tone_once, build_tone_tables);
    uint32_t bpp = rot_shm_format_bpp(wl_format);
    const size_t chunk_bytes = (size_t)HDR_CHUNK_PIXELS * bpp;
    hdr_chunk px;
    for (uint32_t off = 0; off < count; off += (uint32_t)HDR_CHUNK_PIXELS) {
        uint32_t n = count - off < (uint32_t)HDR_CHUNK_PIXELS ? count - off : (uint32_t)HDR_CHUNK_PIXELS;
        const uint8_t *from = src + (size_t)off * bpp;
        uint8_t *to = dst + (size_t)off * 4U;
        if (off > 0U && memcmp(from, from - chunk_bytes, (size_t)n * bpp) == 0) {
            memcpy(to, to - (size_t)HDR_CHUNK_PIXELS * 4U, (size_t)n * 4U);
            continue;
        }
        unpack_linear(from, n, wl_format, color.tf, &px);
        tone_map_chunk(&px, n, color, to);
    }
}

void rot_shm_convert_line(const uint8_t *src, ptrdiff_t step, uint32_t count, uint32_t wl_format, rot_color_desc color,
                          uint8_t *dst) {
    const uint32_t bpp = rot_shm_format_bpp(wl_format);
    if (step == (ptrdiff_t)bpp) {
        rot_shm_convert_row(src, count, wl_format, color, dst);
        return;
    }
    uint8_t line[HDR_CHUNK_PIXELS * 8];
    for (uint32_t off = 0; off < count; off += (uint32_t)HDR_CHUNK_PIXELS) {
        uint32_t n = count - off < (uint32_t)HDR_CHUNK_PIXELS ? count - off : (uint32_t)HDR_CHUNK_PIXELS;
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t *from = src + (ptrdiff_t)(off + i) * step;
            if (bpp == 4U) {
                memcpy(line + (size_t)i * 4U, from, 4U);
            } else {
                memcpy(line + (size_t)i * bpp, from, bpp);
            }
        }
        rot_shm_convert_row(line, n, wl_format, color, dst + (size_t)off * 4U);
    }
}

bool rot_transform_swaps_axes(int32_t transform) {
    return transform == WL_OUTPUT_TRANSFORM_90 || transform == WL_OUTPUT_TRANSFORM_270 ||
           transform == WL_OUTPUT_TRANSFORM_FLIPPED_90 || transform == WL_OUTPUT_TRANSFORM_FLIPPED_270;
}

void rot_transform_inverse_pixel(uint32_t ux, uint32_t uy, uint32_t bw, uint32_t bh, int32_t transform, uint32_t *sx,
                                 uint32_t *sy) {
    switch (transform) {
    case WL_OUTPUT_TRANSFORM_90:
        *sx = bw - 1U - uy;
        *sy = ux;
        return;
    case WL_OUTPUT_TRANSFORM_180:
        *sx = bw - 1U - ux;
        *sy = bh - 1U - uy;
        return;
    case WL_OUTPUT_TRANSFORM_270:
        *sx = uy;
        *sy = bh - 1U - ux;
        return;
    case WL_OUTPUT_TRANSFORM_FLIPPED:
        *sx = bw - 1U - ux;
        *sy = uy;
        return;
    case WL_OUTPUT_TRANSFORM_FLIPPED_90:
        *sx = uy;
        *sy = ux;
        return;
    case WL_OUTPUT_TRANSFORM_FLIPPED_180:
        *sx = ux;
        *sy = bh - 1U - uy;
        return;
    case WL_OUTPUT_TRANSFORM_FLIPPED_270:
        *sx = bw - 1U - uy;
        *sy = bh - 1U - ux;
        return;
    case WL_OUTPUT_TRANSFORM_NORMAL:
    default:
        *sx = ux;
        *sy = uy;
        return;
    }
}

void rot_transform_damage_to_upright(rot_damage_rect d, uint32_t bw, uint32_t bh, int32_t transform, int64_t *ox0,
                                     int64_t *oy0, int64_t *ox1, int64_t *oy1) {
    int64_t w = (int64_t)bw;
    int64_t h = (int64_t)bh;
    int64_t x0 = clamp_i64((int64_t)d.x, 0, w);
    int64_t y0 = clamp_i64((int64_t)d.y, 0, h);
    int64_t x1 = clamp_i64((int64_t)d.x + (int64_t)d.w, x0, w);
    int64_t y1 = clamp_i64((int64_t)d.y + (int64_t)d.h, y0, h);

    switch (transform) {
    case WL_OUTPUT_TRANSFORM_90:
        *ox0 = y0;
        *ox1 = y1;
        *oy0 = w - x1;
        *oy1 = w - x0;
        return;
    case WL_OUTPUT_TRANSFORM_180:
        *ox0 = w - x1;
        *ox1 = w - x0;
        *oy0 = h - y1;
        *oy1 = h - y0;
        return;
    case WL_OUTPUT_TRANSFORM_270:
        *ox0 = h - y1;
        *ox1 = h - y0;
        *oy0 = x0;
        *oy1 = x1;
        return;
    case WL_OUTPUT_TRANSFORM_FLIPPED:
        *ox0 = w - x1;
        *ox1 = w - x0;
        *oy0 = y0;
        *oy1 = y1;
        return;
    case WL_OUTPUT_TRANSFORM_FLIPPED_90:
        *ox0 = y0;
        *ox1 = y1;
        *oy0 = x0;
        *oy1 = x1;
        return;
    case WL_OUTPUT_TRANSFORM_FLIPPED_180:
        *ox0 = x0;
        *ox1 = x1;
        *oy0 = h - y1;
        *oy1 = h - y0;
        return;
    case WL_OUTPUT_TRANSFORM_FLIPPED_270:
        *ox0 = h - y1;
        *ox1 = h - y0;
        *oy0 = w - x1;
        *oy1 = w - x0;
        return;
    case WL_OUTPUT_TRANSFORM_NORMAL:
    default:
        *ox0 = x0;
        *ox1 = x1;
        *oy0 = y0;
        *oy1 = y1;
        return;
    }
}

bool rot_stream_region_pixels(rot_rect region, const rot_pixel_grid *grid, uint32_t *out_w, uint32_t *out_h) {
    if (out_w == NULL || out_h == NULL || region.width == 0U || region.height == 0U) {
        return false;
    }
    int64_t rx0 = (int64_t)region.x - (int64_t)grid->x;
    int64_t ry0 = (int64_t)region.y - (int64_t)grid->y;
    int64_t rx1 = rx0 + (int64_t)region.width;
    int64_t ry1 = ry0 + (int64_t)region.height;

    int64_t px0 = 0;
    int64_t px1 = 0;
    int64_t py0 = 0;
    int64_t py1 = 0;
    if (!round_scaled_i64(rx0, grid->scale_x, &px0) || !round_scaled_i64(rx1, grid->scale_x, &px1) ||
        !round_scaled_i64(ry0, grid->scale_y, &py0) || !round_scaled_i64(ry1, grid->scale_y, &py1)) {
        return false;
    }
    int64_t pw = px1 - px0;
    int64_t ph = py1 - py0;
    if (pw <= 0 || ph <= 0 || pw > (int64_t)(UINT32_MAX / 4U) || ph > (int64_t)UINT32_MAX) {
        return false;
    }
    if ((size_t)ph > SIZE_MAX / ((size_t)pw * 4U)) {
        return false;
    }
    *out_w = (uint32_t)pw;
    *out_h = (uint32_t)ph;
    return true;
}

/* Places LENGTH pixels on the output of a slice that covers FROM up to END in logical units there. Its scale and the
 * common grid, which gave the length, round apart, and then the slice starts or ends with a pixel covered in part. */
static bool fit_slice(int64_t from, int64_t end, int64_t length, double scale, uint32_t size, int64_t *start) {
    if (!round_scaled_i64(from, scale, start)) {
        return false;
    }
    int64_t first = (int64_t)floor((double)from * scale + PIXEL_MARGIN);
    int64_t limit = (int64_t)ceil((double)end * scale - PIXEL_MARGIN);
    if (size > 0U && limit > (int64_t)size) {
        limit = (int64_t)size;
    }
    if (*start + length > limit) {
        *start = limit - length;
    }
    if (*start < first) {
        *start = first;
    }
    return true;
}

/* The pixels that a slice shows on an output of another scale than the common grid. */
static bool cover_slice(int64_t from, int64_t end, double scale, uint32_t size, int64_t *start, int64_t *length) {
    double first = floor((double)from * scale + PIXEL_MARGIN), limit = ceil((double)end * scale - PIXEL_MARGIN);
    if (!isfinite(first) || !isfinite(limit) || limit > INT32_MAX) {
        return false;
    }
    limit = fmin(limit, size);
    *start = (int64_t)first;
    *length = (int64_t)(limit - first);
    return *length > 0;
}

bool rot_stream_compute_slot_geom(rot_rect region, int32_t out_logical_x, int32_t out_logical_y, int32_t out_logical_w,
                                  int32_t out_logical_h, uint32_t out_upright_w, uint32_t out_upright_h,
                                  const rot_pixel_grid *grid, rot_slot_geom *out) {
    if (out == NULL || region.width == 0U || region.height == 0U || out_logical_w <= 0 || out_logical_h <= 0) {
        return false;
    }
    int64_t rx0 = (int64_t)region.x - (int64_t)grid->x;
    int64_t ry0 = (int64_t)region.y - (int64_t)grid->y;
    int64_t rx1 = rx0 + (int64_t)region.width;
    int64_t ry1 = ry0 + (int64_t)region.height;
    int64_t ox0 = (int64_t)out_logical_x - (int64_t)grid->x;
    int64_t oy0 = (int64_t)out_logical_y - (int64_t)grid->y;
    int64_t ox1 = ox0 + (int64_t)out_logical_w;
    int64_t oy1 = oy0 + (int64_t)out_logical_h;

    int64_t ix0 = rx0 > ox0 ? rx0 : ox0;
    int64_t iy0 = ry0 > oy0 ? ry0 : oy0;
    int64_t ix1 = rx1 < ox1 ? rx1 : ox1;
    int64_t iy1 = ry1 < oy1 ? ry1 : oy1;
    if (ix1 <= ix0 || iy1 <= iy0) {
        return false;
    }

    int64_t reg_px0 = 0;
    int64_t reg_py0 = 0;
    int64_t sx0 = 0;
    int64_t sy0 = 0;
    int64_t ipx0 = 0;
    int64_t ipx1 = 0;
    int64_t ipy0 = 0;
    int64_t ipy1 = 0;
    if (!round_scaled_i64(rx0, grid->scale_x, &reg_px0) || !round_scaled_i64(ry0, grid->scale_y, &reg_py0) ||
        !round_scaled_i64(ix0, grid->scale_x, &ipx0) || !round_scaled_i64(ix1, grid->scale_x, &ipx1) ||
        !round_scaled_i64(iy0, grid->scale_y, &ipy0) || !round_scaled_i64(iy1, grid->scale_y, &ipy1)) {
        return false;
    }

    /* The slices meet on the common grid, but where one starts in its output is counted on that output alone. */
    const double own_x = out_upright_w > 0U ? (double)out_upright_w / (double)out_logical_w : grid->scale_x;
    const double own_y = out_upright_h > 0U ? (double)out_upright_h / (double)out_logical_h : grid->scale_y;
    /* The same difference that rot_wl_pick_outputs takes for a rounded size. */
    if (fabs(own_x - grid->scale_x) > ROT_SAME_SCALE || fabs(own_y - grid->scale_y) > ROT_SAME_SCALE) {
        int64_t w = 0;
        int64_t h = 0;
        if (!cover_slice(ix0 - ox0, ix1 - ox0, own_x, out_upright_w, &sx0, &w) ||
            !cover_slice(iy0 - oy0, iy1 - oy0, own_y, out_upright_h, &sy0, &h) || !fits_i32(ipx1 - reg_px0) ||
            !fits_i32(ipy1 - reg_py0) || ipx1 <= ipx0 || ipy1 <= ipy0) {
            return false;
        }
        *out = (rot_slot_geom){
            .local_x = (int32_t)(ix0 - ox0),
            .local_y = (int32_t)(iy0 - oy0),
            .local_w = (int32_t)(ix1 - ix0),
            .local_h = (int32_t)(iy1 - iy0),
            .src_x0 = (int32_t)sx0,
            .src_y0 = (int32_t)sy0,
            .dst_x0 = (int32_t)(ipx0 - reg_px0),
            .dst_y0 = (int32_t)(ipy0 - reg_py0),
            .slice_w = (uint32_t)(ipx1 - ipx0),
            .slice_h = (uint32_t)(ipy1 - ipy0),
            .src_w = (uint32_t)w,
            .src_h = (uint32_t)h,
        };
        return true;
    }
    if (!fit_slice(ix0 - ox0, ix1 - ox0, ipx1 - ipx0, own_x, out_upright_w, &sx0) ||
        !fit_slice(iy0 - oy0, iy1 - oy0, ipy1 - ipy0, own_y, out_upright_h, &sy0)) {
        return false;
    }
    int64_t sx1 = sx0 + ipx1 - ipx0;
    int64_t sy1 = sy0 + ipy1 - ipy0;
    int64_t dx0 = ipx0 - reg_px0;
    int64_t dy0 = ipy0 - reg_py0;

    if (out_upright_w > 0U) {
        int64_t clamped_x0 = clamp_i64(sx0, 0, (int64_t)out_upright_w);
        dx0 += clamped_x0 - sx0;
        sx0 = clamped_x0;
        sx1 = clamp_i64(sx1, sx0, (int64_t)out_upright_w);
    }
    if (out_upright_h > 0U) {
        int64_t clamped_y0 = clamp_i64(sy0, 0, (int64_t)out_upright_h);
        dy0 += clamped_y0 - sy0;
        sy0 = clamped_y0;
        sy1 = clamp_i64(sy1, sy0, (int64_t)out_upright_h);
    }

    int64_t local_x = ix0 - ox0;
    int64_t local_y = iy0 - oy0;
    int64_t local_w = ix1 - ix0;
    int64_t local_h = iy1 - iy0;
    int64_t sw = sx1 - sx0;
    int64_t sh = sy1 - sy0;
    if (!fits_i32(local_x) || !fits_i32(local_y) || !fits_i32(local_w) || !fits_i32(local_h) || !fits_i32(sx0) ||
        !fits_i32(sy0) || !fits_i32(dx0) || !fits_i32(dy0) || sw < 0 || sh < 0 || sw > (int64_t)UINT32_MAX ||
        sh > (int64_t)UINT32_MAX) {
        return false;
    }

    *out = (rot_slot_geom){
        .local_x = (int32_t)local_x,
        .local_y = (int32_t)local_y,
        .local_w = (int32_t)local_w,
        .local_h = (int32_t)local_h,
        .src_x0 = (int32_t)sx0,
        .src_y0 = (int32_t)sy0,
        .dst_x0 = (int32_t)dx0,
        .dst_y0 = (int32_t)dy0,
        .slice_w = (uint32_t)sw,
        .slice_h = (uint32_t)sh,
        .src_w = (uint32_t)sw,
        .src_h = (uint32_t)sh,
    };
    return true;
}

uint32_t rot_stretch_at(uint32_t at, uint32_t count, uint32_t size) {
    int64_t middle = (int64_t)(2U * (uint64_t)at + 1U) * size * 128 / count - 128;
    return (uint32_t)clamp_i64(middle, 0, ((int64_t)size - 1) * 256);
}

void rot_stretch_row(const uint8_t *above, const uint8_t *under, uint32_t below, uint32_t width, uint32_t count,
                     uint8_t *dst) {
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t at = rot_stretch_at(i, count, width);
        uint32_t right = at & 255U;
        size_t p = (size_t)(at >> 8) * 4U;
        size_t q = right != 0U ? p + 4U : p;
        for (size_t k = 0; k < 4U; ++k) {
            uint32_t first = above[p + k] * (256U - right) + above[q + k] * right;
            uint32_t second = under[p + k] * (256U - right) + under[q + k] * right;
            dst[(size_t)i * 4U + k] = (uint8_t)((first * (256U - below) + second * below + 32768U) >> 16);
        }
    }
}

static bool is_whole_pixel(int64_t v, const double scale[2]) {
    for (size_t i = 0; i < 2U; ++i) {
        double p = (double)v * scale[i];
        if (fabs(p - round(p)) > PIXEL_MARGIN) {
            return false;
        }
    }
    return true;
}

/* END is the pixel after the last one that has to be inside. */
static void widen_to_pixels(int32_t *from, int32_t *length, int32_t size, int64_t end, const double scale[2]) {
    int32_t to = *from + *length;
    while (*from > 0 && !is_whole_pixel(*from, scale)) {
        --*from;
    }
    while (to < size && (!is_whole_pixel(to, scale) || (double)to * scale[0] < (double)end - PIXEL_MARGIN)) {
        ++to;
    }
    *length = to - *from;
}

rot_grab rot_stream_grab(const rot_slot_geom *geom, int32_t out_logical_w, int32_t out_logical_h,
                         uint32_t out_upright_w, uint32_t out_upright_h) {
    /* The two differ where the logical size is rounded, and then only the whole output is sure. */
    const double scale[2] = {
        (double)out_upright_w / (double)out_logical_w,
        (double)out_upright_h / (double)out_logical_h,
    };
    rot_grab g = {.x = geom->local_x, .y = geom->local_y, .w = geom->local_w, .h = geom->local_h};
    widen_to_pixels(&g.x, &g.w, out_logical_w, (int64_t)geom->src_x0 + (int64_t)geom->src_w, scale);
    widen_to_pixels(&g.y, &g.h, out_logical_h, (int64_t)geom->src_y0 + (int64_t)geom->src_h, scale);
    g.px = (uint32_t)llround((double)g.x * scale[0]);
    g.py = (uint32_t)llround((double)g.y * scale[1]);
    g.pw = (uint32_t)llround((double)(g.x + g.w) * scale[0]) - g.px;
    g.ph = (uint32_t)llround((double)(g.y + g.h) * scale[1]) - g.py;
    return g;
}
