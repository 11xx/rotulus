#include "shelf_skin.h"

#include <math.h>
#include <stdlib.h>

static const float turn = 3.14159265f / 180;

static float cover(float distance) {
    return fminf(1, fmaxf(0, .5f - distance));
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

typedef struct frame {
    float hx, hy, scale, step;
    int32_t cx, cy; /* the middle of the source */
} frame;

/* Pixels near the outline, which may be cut, bent, edged or ringed. */
static void outline(uint8_t *q, float u, float v, const frame *f, const rot_card *card, rot_image src) {
    float r = card->radius * f->scale, ax = fabsf(u) - f->hx + r, ay = fabsf(v) - f->hy + r;
    bool corner = ax > 0 && ay > 0;
    float length = corner ? sqrtf(ax * ax + ay * ay) : 1, d = corner ? length - r : fmaxf(ax, ay) - r;
    float whole = cover(d), alpha = whole;
    if (whole > 0) {
        float rim = card->bend > 0 ? fminf(1, fmaxf(0, 1 + d / (card->bend * f->scale))) : 0;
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
        alpha = fmaxf(alpha, ring);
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
        for (int x = 0; x < w; x++, q += 4, u += cosine, v -= sine, sx += du, sy += dv) {
            if (fabsf(u) < hx - keep && fabsf(v) < hy - keep) {
                sample(src, sx, sy, q);
                q[3] = 255;
            } else {
                outline(q, u, v, &f, &card, src);
            }
        }
    }
}

static uint32_t slot(const rot_shelf_images *images, const rot_shelf_thumb *thumb, rot_card card) {
    uint32_t row = (uint32_t)(thumb - images->slots);
    return card.place == ROT_CARD_POINTED ? 49 + images->pointed : (card.place == ROT_CARD_PILE ? 33 : 17) + row;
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
    rot_shelf_images *images = c->images;
    if (thumb->prepared[card.place] != holds) {
        uint8_t *pixels = calloc((size_t)w * (size_t)h, 4);
        if (!pixels) {
            return;
        }
        paint(pixels, w, h, hx, hy, c->scale, card, thumb->image);
        if (card.place == ROT_CARD_POINTED) {
            images->pointed ^= 1;
            for (size_t j = 0; j < sizeof images->slots / sizeof *images->slots; j++) {
                images->slots[j].prepared[card.place] = 0;
            }
        }
        if (!umber_cpu_set_image_take(c->cpu, slot(images, thumb, card), w, h, pixels, NULL, NULL, 0)) {
            return;
        }
        /* The target notices another size or slot by itself, but not new pixels in the same place. */
        if (c->target && card.place != ROT_CARD_POINTED && !thumb->prepared[card.place]) {
            ush_layer_cpu_target_invalidate(c->target);
        }
        thumb->prepared[card.place] = holds;
    }
    umber_command *k = rot_put(c, b, UMBER_IMAGE, UINT32_MAX, 0);
    k->x = roundf(k->x + hx) - (float)(w / 2);
    k->y = roundf(k->y + hy) - (float)(h / 2);
    k->w = (float)w;
    k->h = (float)h;
    k->ref = slot(images, thumb, card);
}
