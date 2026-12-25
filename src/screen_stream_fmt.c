#include "screen_stream_fmt.h"

#include <limits.h>
#include <math.h>
#include <string.h>

#include <wayland-client-protocol.h>

enum {
    HDR_CHUNK_PIXELS = 64,
};

static bool round_scaled_i64(int64_t coord, double scale, int64_t *out) {
    if (!isfinite(scale) || scale <= 0.0) {
        return false;
    }
    double scaled = (double)coord * scale;
    if (!isfinite(scaled) || scaled < -4.0e15 || scaled > 4.0e15) {
        return false;
    }
    *out = (int64_t)llround(scaled);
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

static uint8_t round_u10_to_u8(uint32_t c) {
    return (uint8_t)((c * 255U + 511U) / 1023U);
}

static uint8_t round_u16_to_u8(uint16_t c) {
    return (uint8_t)(((uint32_t)c * 255U + 32767U) / 65535U);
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

void rot_hdr_rgb_to_srgb8(float r, float g, float b, rot_color_desc color, uint8_t dst[4]) {
    r = sanitize_fp16_channel(r);
    g = sanitize_fp16_channel(g);
    b = sanitize_fp16_channel(b);

    switch (color.tf) {
    case ROT_COLOR_TF_SRGB:
        r = srgb_eotf(r);
        g = srgb_eotf(g);
        b = srgb_eotf(b);
        break;
    case ROT_COLOR_TF_LINEAR:
        break;
    case ROT_COLOR_TF_PQ:
        r = pq_eotf_rel(r);
        g = pq_eotf_rel(g);
        b = pq_eotf_rel(b);
        break;
    case ROT_COLOR_TF_HLG: {
        r = hlg_inv_oetf(r);
        g = hlg_inv_oetf(g);
        b = hlg_inv_oetf(b);
        float ys = (color.primaries == ROT_COLOR_PRIM_BT2020) ? (0.2627f * r + 0.6780f * g + 0.0593f * b)
                                                              : (0.2126f * r + 0.7152f * g + 0.0722f * b);
        /* ITU-R BT.2100 OOTF (gamma=1.2) on a 1000-nit reference display, relative to 203-nit SDR white. */
        float gain = (ys > 0.0f) ? (powf(ys, 0.2f) * (1000.0f / 203.0f)) : 0.0f;
        r *= gain;
        g *= gain;
        b *= gain;
        break;
    }
    }

    if (color.primaries == ROT_COLOR_PRIM_BT2020) {
        float lr = 1.6604910f * r - 0.5876411f * g - 0.0728499f * b;
        float lg = -0.1245505f * r + 1.1328999f * g - 0.0083494f * b;
        float lb = -0.0181508f * r - 0.1005789f * g + 1.1187297f * b;
        r = lr > 0.0f ? lr : 0.0f;
        g = lg > 0.0f ? lg : 0.0f;
        b = lb > 0.0f ? lb : 0.0f;
    }

    /* C1 shoulder rolloff: identity up to 0.8 linear, soft hyperbolic compression above into [0.8, 1.0). */
    float peak = r > g ? r : g;
    if (b > peak) {
        peak = b;
    }
    static const float knee = 0.8f;
    static const float headroom = 0.2f;
    if (peak > knee) {
        float excess = peak - knee;
        float mapped = knee + headroom * (excess / (excess + headroom));
        float scale = mapped / peak;
        r *= scale;
        g *= scale;
        b *= scale;
    }

    dst[0] = float_unit_to_u8(srgb_oetf(r));
    dst[1] = float_unit_to_u8(srgb_oetf(g));
    dst[2] = float_unit_to_u8(srgb_oetf(b));
    dst[3] = 255U;
}

static void convert_row_sdr_10(const uint8_t *src, uint32_t count, uint32_t wl_format, uint8_t *dst) {
    if (wl_format == WL_SHM_FORMAT_XRGB2101010 || wl_format == WL_SHM_FORMAT_ARGB2101010) {
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t v = 0U;
            memcpy(&v, src + (size_t)i * 4U, sizeof v);
            uint8_t *d = dst + (size_t)i * 4U;
            d[0] = round_u10_to_u8((v >> 20U) & 0x3FFU);
            d[1] = round_u10_to_u8((v >> 10U) & 0x3FFU);
            d[2] = round_u10_to_u8(v & 0x3FFU);
            d[3] = 255U;
        }
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t v = 0U;
        memcpy(&v, src + (size_t)i * 4U, sizeof v);
        uint8_t *d = dst + (size_t)i * 4U;
        d[0] = round_u10_to_u8(v & 0x3FFU);
        d[1] = round_u10_to_u8((v >> 10U) & 0x3FFU);
        d[2] = round_u10_to_u8((v >> 20U) & 0x3FFU);
        d[3] = 255U;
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
        convert_row_sdr_10(src, count, wl_format, dst);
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

static void convert_row_sdr_16(const uint8_t *src, uint32_t count, uint32_t wl_format, uint8_t *dst) {
    if (wl_format == WL_SHM_FORMAT_XBGR16161616 || wl_format == WL_SHM_FORMAT_ABGR16161616) {
        for (uint32_t i = 0; i < count; ++i) {
            uint16_t ch[4] = {0};
            memcpy(ch, src + (size_t)i * 8U, sizeof ch);
            uint8_t *d = dst + (size_t)i * 4U;
            d[0] = round_u16_to_u8(ch[0]);
            d[1] = round_u16_to_u8(ch[1]);
            d[2] = round_u16_to_u8(ch[2]);
            d[3] = 255U;
        }
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint16_t ch[4] = {0};
        memcpy(ch, src + (size_t)i * 8U, sizeof ch);
        uint8_t *d = dst + (size_t)i * 4U;
        d[0] = float_unit_to_u8(rot_fp16_to_float(ch[0]));
        d[1] = float_unit_to_u8(rot_fp16_to_float(ch[1]));
        d[2] = float_unit_to_u8(rot_fp16_to_float(ch[2]));
        d[3] = 255U;
    }
}

static void unpack_chunk_float_wide(const uint8_t *src, uint32_t n, uint32_t wl_format, float rgb[][3]) {
    switch (wl_format) {
    case WL_SHM_FORMAT_XRGB2101010:
    case WL_SHM_FORMAT_ARGB2101010:
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t v = 0U;
            memcpy(&v, src + (size_t)i * 4U, sizeof v);
            rgb[i][0] = (float)((v >> 20U) & 0x3FFU) * (1.0f / 1023.0f);
            rgb[i][1] = (float)((v >> 10U) & 0x3FFU) * (1.0f / 1023.0f);
            rgb[i][2] = (float)(v & 0x3FFU) * (1.0f / 1023.0f);
        }
        return;
    case WL_SHM_FORMAT_XBGR2101010:
    case WL_SHM_FORMAT_ABGR2101010:
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t v = 0U;
            memcpy(&v, src + (size_t)i * 4U, sizeof v);
            rgb[i][0] = (float)(v & 0x3FFU) * (1.0f / 1023.0f);
            rgb[i][1] = (float)((v >> 10U) & 0x3FFU) * (1.0f / 1023.0f);
            rgb[i][2] = (float)((v >> 20U) & 0x3FFU) * (1.0f / 1023.0f);
        }
        return;
    case WL_SHM_FORMAT_XBGR16161616:
    case WL_SHM_FORMAT_ABGR16161616:
        for (uint32_t i = 0; i < n; ++i) {
            uint16_t ch[4] = {0};
            memcpy(ch, src + (size_t)i * 8U, sizeof ch);
            rgb[i][0] = (float)ch[0] * (1.0f / 65535.0f);
            rgb[i][1] = (float)ch[1] * (1.0f / 65535.0f);
            rgb[i][2] = (float)ch[2] * (1.0f / 65535.0f);
        }
        return;
    case WL_SHM_FORMAT_XBGR16161616F:
    case WL_SHM_FORMAT_ABGR16161616F:
        for (uint32_t i = 0; i < n; ++i) {
            uint16_t ch[4] = {0};
            memcpy(ch, src + (size_t)i * 8U, sizeof ch);
            rgb[i][0] = rot_fp16_to_float(ch[0]);
            rgb[i][1] = rot_fp16_to_float(ch[1]);
            rgb[i][2] = rot_fp16_to_float(ch[2]);
        }
        return;
    default:
        for (uint32_t i = 0; i < n; ++i) {
            rgb[i][0] = 0.0f;
            rgb[i][1] = 0.0f;
            rgb[i][2] = 0.0f;
        }
        return;
    }
}

static void unpack_chunk_float(const uint8_t *src, uint32_t n, uint32_t wl_format, float rgb[][3]) {
    switch (wl_format) {
    case WL_SHM_FORMAT_XRGB8888:
    case WL_SHM_FORMAT_ARGB8888:
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t *p = src + (size_t)i * 4U;
            rgb[i][0] = (float)p[2] * (1.0f / 255.0f);
            rgb[i][1] = (float)p[1] * (1.0f / 255.0f);
            rgb[i][2] = (float)p[0] * (1.0f / 255.0f);
        }
        return;
    case WL_SHM_FORMAT_XBGR8888:
    case WL_SHM_FORMAT_ABGR8888:
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t *p = src + (size_t)i * 4U;
            rgb[i][0] = (float)p[0] * (1.0f / 255.0f);
            rgb[i][1] = (float)p[1] * (1.0f / 255.0f);
            rgb[i][2] = (float)p[2] * (1.0f / 255.0f);
        }
        return;
    case WL_SHM_FORMAT_RGBX8888:
    case WL_SHM_FORMAT_RGBA8888:
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t *p = src + (size_t)i * 4U;
            rgb[i][0] = (float)p[3] * (1.0f / 255.0f);
            rgb[i][1] = (float)p[2] * (1.0f / 255.0f);
            rgb[i][2] = (float)p[1] * (1.0f / 255.0f);
        }
        return;
    case WL_SHM_FORMAT_BGRX8888:
    case WL_SHM_FORMAT_BGRA8888:
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t *p = src + (size_t)i * 4U;
            rgb[i][0] = (float)p[1] * (1.0f / 255.0f);
            rgb[i][1] = (float)p[2] * (1.0f / 255.0f);
            rgb[i][2] = (float)p[3] * (1.0f / 255.0f);
        }
        return;
    case WL_SHM_FORMAT_RGB888:
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t *p = src + (size_t)i * 3U;
            rgb[i][0] = (float)p[2] * (1.0f / 255.0f);
            rgb[i][1] = (float)p[1] * (1.0f / 255.0f);
            rgb[i][2] = (float)p[0] * (1.0f / 255.0f);
        }
        return;
    case WL_SHM_FORMAT_BGR888:
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t *p = src + (size_t)i * 3U;
            rgb[i][0] = (float)p[0] * (1.0f / 255.0f);
            rgb[i][1] = (float)p[1] * (1.0f / 255.0f);
            rgb[i][2] = (float)p[2] * (1.0f / 255.0f);
        }
        return;
    default:
        unpack_chunk_float_wide(src, n, wl_format, rgb);
        return;
    }
}

void rot_shm_convert_row(const uint8_t *src, uint32_t count, uint32_t wl_format, rot_color_desc color, uint8_t *dst) {
    if (count == 0U) {
        return;
    }
    if (rot_color_desc_is_sdr(color)) {
        if (rot_shm_format_is_16bit(wl_format)) {
            convert_row_sdr_16(src, count, wl_format, dst);
        } else {
            convert_row_sdr_8_10(src, count, wl_format, dst);
        }
        return;
    }
    uint32_t bpp = rot_shm_format_bpp(wl_format);
    float rgb[HDR_CHUNK_PIXELS][3];
    for (uint32_t off = 0; off < count; off += (uint32_t)HDR_CHUNK_PIXELS) {
        uint32_t n = count - off;
        if (n > (uint32_t)HDR_CHUNK_PIXELS) {
            n = (uint32_t)HDR_CHUNK_PIXELS;
        }
        unpack_chunk_float(src + (size_t)off * bpp, n, wl_format, rgb);
        for (uint32_t i = 0; i < n; ++i) {
            rot_hdr_rgb_to_srgb8(rgb[i][0], rgb[i][1], rgb[i][2], color, dst + (size_t)(off + i) * 4U);
        }
    }
}

void rot_shm_convert_pixel(const uint8_t *src, uint32_t wl_format, rot_color_desc color, uint8_t dst[4]) {
    rot_shm_convert_row(src, 1U, wl_format, color, dst);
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

bool rot_stream_region_pixels(rot_rect region, double scale, uint32_t *out_w, uint32_t *out_h) {
    if (out_w == NULL || out_h == NULL || region.width == 0U || region.height == 0U) {
        return false;
    }
    int64_t rx0 = (int64_t)region.x;
    int64_t ry0 = (int64_t)region.y;
    int64_t rx1 = rx0 + (int64_t)region.width;
    int64_t ry1 = ry0 + (int64_t)region.height;

    int64_t px0 = 0;
    int64_t px1 = 0;
    int64_t py0 = 0;
    int64_t py1 = 0;
    if (!round_scaled_i64(rx0, scale, &px0) || !round_scaled_i64(rx1, scale, &px1) ||
        !round_scaled_i64(ry0, scale, &py0) || !round_scaled_i64(ry1, scale, &py1)) {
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

bool rot_stream_compute_slot_geom(rot_rect region, int32_t out_logical_x, int32_t out_logical_y, int32_t out_logical_w,
                                  int32_t out_logical_h, uint32_t out_upright_w, uint32_t out_upright_h, double scale,
                                  rot_slot_geom *out) {
    if (out == NULL || region.width == 0U || region.height == 0U || out_logical_w <= 0 || out_logical_h <= 0) {
        return false;
    }
    int64_t rx0 = (int64_t)region.x;
    int64_t ry0 = (int64_t)region.y;
    int64_t rx1 = rx0 + (int64_t)region.width;
    int64_t ry1 = ry0 + (int64_t)region.height;
    int64_t ox0 = (int64_t)out_logical_x;
    int64_t oy0 = (int64_t)out_logical_y;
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
    int64_t out_px0 = 0;
    int64_t out_py0 = 0;
    int64_t ipx0 = 0;
    int64_t ipx1 = 0;
    int64_t ipy0 = 0;
    int64_t ipy1 = 0;
    if (!round_scaled_i64(rx0, scale, &reg_px0) || !round_scaled_i64(ry0, scale, &reg_py0) ||
        !round_scaled_i64(ox0, scale, &out_px0) || !round_scaled_i64(oy0, scale, &out_py0) ||
        !round_scaled_i64(ix0, scale, &ipx0) || !round_scaled_i64(ix1, scale, &ipx1) ||
        !round_scaled_i64(iy0, scale, &ipy0) || !round_scaled_i64(iy1, scale, &ipy1)) {
        return false;
    }

    int64_t sx0 = ipx0 - out_px0;
    int64_t sx1 = ipx1 - out_px0;
    int64_t sy0 = ipy0 - out_py0;
    int64_t sy1 = ipy1 - out_py0;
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
    };
    return true;
}
