#include "shelf_skin.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

static const float turn = 3.14159265f / 180;

/* Plain comparisons: fminf and fmaxf are calls, which cost more than the pixel they are for. */
static float least(float a, float b) {
    return a < b ? a : b;
}

static float most(float a, float b) {
    return a > b ? a : b;
}

static float cover(float distance) {
    return least(1, most(0, .5f - distance));
}

static void blend(uint8_t *q, uint32_t colour, float amount) {
    for (int k = 0; k < 3; k++) {
        q[k] = (uint8_t)((float)q[k] + ((float)(colour >> 8 * k & 255) - (float)q[k]) * amount);
    }
}

/* X and Y are in 1/65536 of a source pixel. */
static void sample(rot_image src, int32_t x, int32_t y, uint8_t *out) {
    int32_t right = ((int32_t)src.width - 1) << 16, bottom = ((int32_t)src.height - 1) << 16;
    x = x < 0 ? 0 : x > right ? right : x;
    y = y < 0 ? 0 : y > bottom ? bottom : y;
    uint32_t wx = (uint32_t)x >> 8 & 255, wy = (uint32_t)y >> 8 & 255;
    const uint8_t *p = src.rgba + (size_t)(y >> 16) * src.stride + (size_t)(x >> 16) * 4;
    const uint8_t *q = p + (y < bottom ? src.stride : 0);
    size_t next = x < right ? 4 : 0;
    for (size_t k = 0; k < 3; k++) {
        uint32_t near = p[k] * (256 - wx) + p[k + next] * wx, below = q[k] * (256 - wx) + q[k + next] * wx;
        out[k] = (uint8_t)((near * (256 - wy) + below * wy) >> 16);
    }
}

#if defined(__SSE2__)
static __m128i texels(const uint8_t *first, const uint8_t *second, __m128i left, __m128i right) {
    __m128i a = _mm_loadl_epi64((const __m128i *)(const void *)first);
    __m128i b = _mm_loadl_epi64((const __m128i *)(const void *)second);
    __m128i near = _mm_unpacklo_epi8(_mm_unpacklo_epi32(a, b), _mm_setzero_si128());
    __m128i far = _mm_unpackhi_epi8(_mm_unpacklo_epi32(a, b), _mm_setzero_si128());
    return _mm_add_epi16(_mm_mullo_epi16(near, left), _mm_mullo_epi16(far, right));
}

static __m128i weights(uint32_t first, uint32_t second) {
    return _mm_unpacklo_epi64(_mm_set1_epi16((short)first), _mm_set1_epi16((short)second));
}

/* What sample() gives for X, Y and the pixel DX, DY further on. All their texels lie inside the picture. */
static void sample_two(rot_image src, int32_t x, int32_t y, int32_t dx, int32_t dy, uint8_t *out) {
    const __m128i one = _mm_set1_epi16(256);
    const uint8_t *p = src.rgba + (size_t)(y >> 16) * src.stride + (size_t)(x >> 16) * 4;
    __m128i wx = weights((uint32_t)x >> 8 & 255, (uint32_t)(x + dx) >> 8 & 255);
    __m128i wy = weights((uint32_t)y >> 8 & 255, (uint32_t)(y + dy) >> 8 & 255);
    const uint8_t *q = src.rgba + (size_t)((y + dy) >> 16) * src.stride + (size_t)((x + dx) >> 16) * 4;
    __m128i near = texels(p, q, _mm_sub_epi16(one, wx), wx);
    __m128i below = texels(p + src.stride, q + src.stride, _mm_sub_epi16(one, wx), wx);
    __m128i above = _mm_sub_epi16(one, wy);
    __m128i lo0 = _mm_mullo_epi16(near, above), hi0 = _mm_mulhi_epu16(near, above);
    __m128i lo1 = _mm_mullo_epi16(below, wy), hi1 = _mm_mulhi_epu16(below, wy);
    __m128i first = _mm_add_epi32(_mm_unpacklo_epi16(lo0, hi0), _mm_unpacklo_epi16(lo1, hi1));
    __m128i second = _mm_add_epi32(_mm_unpackhi_epi16(lo0, hi0), _mm_unpackhi_epi16(lo1, hi1));
    first = _mm_packs_epi32(_mm_srli_epi32(first, 16), _mm_srli_epi32(second, 16));
    first = _mm_or_si128(_mm_packus_epi16(first, first), _mm_set1_epi32((int)0xff000000U));
    _mm_storel_epi64((__m128i *)(void *)out, first);
}

static bool within(int32_t at, uint32_t size) {
    return at >= 0 && at < ((int32_t)size - 1) << 16;
}
#endif

/* COUNT opaque pixels from X, Y on. */
static void sample_run(rot_image src, int32_t x, int32_t y, int32_t dx, int32_t dy, int count, uint8_t *out) {
    int i = 0;
#if defined(__SSE2__)
    int32_t last = count - 1;
    if (count > 1 && within(x, src.width) && within(x + last * dx, src.width) && within(y, src.height) &&
        within(y + last * dy, src.height)) {
        for (; i + 2 <= count; i += 2) {
            sample_two(src, x + i * dx, y + i * dy, dx, dy, out + 4 * i);
        }
    }
#endif
    for (; i < count; i++) {
        sample(src, x + i * dx, y + i * dy, out + 4 * i);
        out[4 * i + 3] = 255;
    }
}

typedef struct frame {
    float hx, hy, scale, step;
    int32_t cx, cy; /* the middle of the source */
} frame;

/* Pixels near the outline, which may be cut, bent, edged or ringed. */
static void outline(uint8_t *q, float u, float v, const frame *f, const rot_card *card, rot_image src) {
    float r = card->radius * f->scale, ax = fabsf(u) - f->hx + r, ay = fabsf(v) - f->hy + r;
    bool corner = ax > 0 && ay > 0;
    float length = corner ? sqrtf(ax * ax + ay * ay) : 1, d = corner ? length - r : most(ax, ay) - r;
    if (d >= (card->ring ? 4 * f->scale + .5f : .5f)) {
        return;
    }
    float whole = cover(d), alpha = whole;
    if (whole > 0) {
        float rim = card->bend > 0 ? least(1, most(0, 1 + d / (card->bend * f->scale))) : 0;
        /* Less than half the rim's width: more would fold the picture back on itself. */
        float shift = rim * rim * .45f * card->bend * f->scale;
        float nx = corner ? ax / length : ax > ay, ny = corner ? ay / length : ax <= ay;
        u -= copysignf(nx * shift, u);
        v -= copysignf(ny * shift, v);
        sample(src, f->cx + (int32_t)(u * f->step), f->cy + (int32_t)(v * f->step), q);
        if (card->bend <= 0) {
            blend(q, UINT32_MAX, .5f * (1 - cover(d + f->scale)));
        }
    }
    if (card->ring) {
        float ring = cover(d - 4 * f->scale) * (1 - cover(d - f->scale));
        blend(q, card->ring, ring > whole ? 1 : ring);
        alpha = most(alpha, ring);
    }
    q[3] = (uint8_t)(255 * alpha + .5f);
}

/* Straight RGBA of W by H pixels around the middle of the card. */
static void paint(uint8_t *pixels, int w, int h, float hx, float hy, float scale, rot_card card, rot_image src) {
    float cosine = cosf(card.degrees * turn), sine = sinf(card.degrees * turn);
    frame f = {.hx = hx,
               .hy = hy,
               .scale = scale,
               .step = 65536 * fminf((float)src.width / (2 * hx), (float)src.height / (2 * hy)),
               .cx = (int32_t)(src.width - 1) << 15,
               .cy = (int32_t)(src.height - 1) << 15};
    float keep = fmaxf(card.radius * .3f + 1, card.bend) * scale + 1;
    int32_t du = (int32_t)(cosine * f.step), dv = (int32_t)(-sine * f.step);
    for (int y = 0; y < h; y++) {
        float py = (float)y + .5f - (float)h / 2, px = .5f - (float)w / 2;
        float u = cosine * px + sine * py, v = cosine * py - sine * px;
        int32_t sx = f.cx + (int32_t)(u * f.step), sy = f.cy + (int32_t)(v * f.step);
        uint8_t *q = pixels + 4 * (y * w);
        for (int x = 0; x < w; x++, u += cosine, v -= sine) {
            int from = x;
            for (; x < w && fabsf(u) < hx - keep && fabsf(v) < hy - keep; x++, u += cosine, v -= sine) {
            }
            sample_run(src, sx + from * du, sy + from * dv, du, dv, x - from, q + 4 * from);
            if (x < w) {
                outline(q + 4 * x, u, v, &f, &card, src);
            }
        }
    }
}

float rot_lean(const rot_item *item) {
    static const float degrees[] = {-1, 2, 1, -2};
    uint32_t sum = 0;
    for (const char *id = item->id; *id; id++) {
        sum = sum * 31 + (unsigned char)*id;
    }
    return degrees[sum % 4];
}

void rot_draw_card(rot_canvas *c, size_t i, rot_shelf_box b, rot_card card) {
    rot_shelf_thumb *thumb = rot_shelf_find(c->images, &c->m->items[i]);
    if (!thumb || !thumb->image.rgba) {
        rot_put(c, b, UMBER_FILL, 0xff433a32U, card.radius);
        return;
    }
    float hx = (float)b.w * c->scale / 2, hy = (float)b.h * c->scale / 2;
    float cosine = cosf(card.degrees * turn), sine = fabsf(sinf(card.degrees * turn));
    float pad = card.ring ? 4 * c->scale + 1 : 1;
    int w = 2 * (int)ceilf(cosine * hx + sine * hy + pad), h = 2 * (int)ceilf(cosine * hy + sine * hx + pad);
    int holds = h | (int)(card.degrees * 2 + 32) << 16 | (card.ring != 0) << 24 | (int)card.bend << 25;
    if (!thumb->copies[card.place].ref || thumb->copies[card.place].holds != holds) {
        uint8_t *pixels = calloc((size_t)w * (size_t)h, 4);
        if (!pixels) {
            return;
        }
        paint(pixels, w, h, hx, hy, c->scale, card, thumb->image);
        if (!rot_shelf_copy(c->images, c->cpu, thumb, card.place, holds, w, h, pixels)) {
            return;
        }
    }
    umber_command *k = rot_put(c, b, UMBER_IMAGE, UINT32_MAX, 0);
    k->x = roundf(k->x + hx) - (float)(w / 2);
    k->y = roundf(k->y + hy) - (float)(h / 2);
    k->w = (float)w;
    k->h = (float)h;
    k->ref = thumb->copies[card.place].ref;
}
