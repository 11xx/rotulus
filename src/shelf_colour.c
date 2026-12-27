#include "shelf_colour.h"

#include <math.h>
#include <stdlib.h>

static float linear(float c) {
    return c <= .04045f ? c / 12.92f : powf((c + .055f) / 1.055f, 2.4f);
}

static float encoded(float c) {
    return c <= .0031308f ? 12.92f * c : 1.055f * powf(c, 1 / 2.4f) - .055f;
}

rot_oklch rot_to_oklch(uint32_t c) {
    float r = linear((float)(c >> 16 & 255) / 255), g = linear((float)(c >> 8 & 255) / 255),
          b = linear((float)(c & 255) / 255);
    float x = cbrtf(.4122214708f * r + .5363325363f * g + .0514459929f * b);
    float y = cbrtf(.2119034982f * r + .6806995451f * g + .1073969566f * b);
    float z = cbrtf(.0883024619f * r + .2817188376f * g + .6299787005f * b);
    float a = 1.9779984951f * x - 2.4285922050f * y + .4505937099f * z,
          b_axis = .0259040371f * x + .7827717662f * y - .8086757660f * z;
    return (rot_oklch){
        .lightness = .2104542553f * x + .7936177850f * y - .0040720468f * z,
        .chroma = hypotf(a, b_axis),
        .radians = atan2f(b_axis, a),
    };
}

uint32_t rot_from_oklch(rot_oklch colour) {
    float l = colour.lightness, ch = colour.chroma, h = colour.radians;
    for (;; ch *= .96f) { /* keep lightness and hue, give up strength until it fits */
        float a = ch * cosf(h), b_axis = ch * sinf(h);
        float x = l + .3963377774f * a + .2158037573f * b_axis, y = l - .1055613458f * a - .0638541728f * b_axis,
              z = l - .0894841775f * a - 1.2914855480f * b_axis;
        x *= x * x;
        y *= y * y;
        z *= z * z;
        float c[] = {4.0767416621f * x - 3.3077115913f * y + .2309699292f * z,
                     -1.2684380046f * x + 2.6097574011f * y - .3413193965f * z,
                     -.0041960863f * x - .7034186147f * y + 1.7076147010f * z};
        uint32_t out = 0;
        bool ok = true;
        for (int i = 0; i < 3; i++) {
            ok &= c[i] > -.001f && c[i] < 1.001f;
            out = out << 8 | (uint32_t)(encoded(fminf(fmaxf(c[i], 0), 1)) * 255 + .5f);
        }
        if (ok || ch < .001f) {
            return out;
        }
    }
}

uint32_t rot_derived(uint32_t chosen_colour, size_t i) {
    static const float light[] = {0, -.13f, .10f, -.22f, .05f, -.07f}, turn[] = {0, 30, 26, 58, 48, 14};
    i %= 6;
    if (!i) {
        return chosen_colour;
    }
    rot_oklch base = rot_to_oklch(chosen_colour);
    float l = base.lightness, h = base.radians;
    float at = fminf(fmaxf(l + light[i], .28f), .92f), goal = light[i] < 0 ? 5.06f : 1.92f; /* violet, yellow */
    float way = remainderf(goal - h, 6.2831853f), step = turn[i] * .01745329f;
    return rot_from_oklch((rot_oklch){
        .lightness = at,
        .chroma = base.chroma,
        .radians = h + copysignf(fminf(step, fabsf(way)), way),
    });
}

uint32_t rot_distinct(uint32_t rgb, uint32_t newer) {
    rot_oklch a = rot_to_oklch(rgb), b = rot_to_oklch(newer);
    float x = a.chroma * cosf(a.radians) - b.chroma * cosf(b.radians);
    float y = a.chroma * sinf(a.radians) - b.chroma * sinf(b.radians);
    if (hypotf(a.lightness - b.lightness, hypotf(x, y)) >= .06f) {
        return rgb;
    }
    return rot_derived(newer, b.lightness < .42f ? 2 : 1);
}

uint32_t rot_stripe_ink(uint32_t rgb) {
    float l = .2126f * linear((float)(rgb >> 16 & 255) / 255) + .7152f * linear((float)(rgb >> 8 & 255) / 255) +
              .0722f * linear((float)(rgb & 255) / 255);
    if (1.05f / (l + .05f) >= 4.5f) {
        return 0xffffff;
    }
    return l < .212f ? 0 : ROT_COAL;
}

uint32_t rot_stripe_shade(uint32_t rgb, size_t position) {
    float t = position ? .06f + .12f * (float)position : 0;
    uint32_t out = 0;
    for (int i = 0; i < 24; i += 8) {
        out |= (uint32_t)((float)(rgb >> i & 255) * (1 - t) + (float)(ROT_COAL >> i & 255) * t + .5f) << i;
    }
    return out;
}

uint32_t rot_thumbnail_colour(rot_image image) {
    typedef struct hue {
        rot_oklch peak;
        unsigned count;
    } hue;
    hue bins[18] = {0};
    unsigned samples = 0;
    uint32_t step = 1 + image.width * image.height / 8192;
    for (uint32_t i = 0; i < image.width * image.height; i += step) {
        const uint8_t *p = image.rgba + (i / image.width) * image.stride + 4 * (i % image.width);
        samples++;
        int span = abs(p[0] - p[1]) + abs(p[1] - p[2]) + abs(p[2] - p[0]);
        if (p[3] < 128 || span < 36) {
            continue;
        }
        rot_oklch c = rot_to_oklch((uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]);
        if (c.chroma < .025f || c.lightness < .2f || c.lightness > .95f) {
            continue;
        }
        hue *bin = &bins[(int)roundf(c.radians * 18 / 6.2831853f + 18) % 18];
        bin->count++;
        if (c.chroma > bin->peak.chroma) {
            bin->peak = c;
        }
    }
    float best = 0;
    rot_oklch winner = {0};
    for (size_t i = 0; i < 18; i++) {
        hue bin = bins[i];
        float score = bin.peak.chroma * powf((float)bin.count, .75f);
        if (bin.count >= 2 && bin.count * 1000 >= samples && score > best) {
            best = score;
            winner = bin.peak;
        }
    }
    if (best == 0) {
        return ROT_SLATE;
    }
    winner.lightness = fminf(.70f, fmaxf(.50f, winner.lightness));
    winner.chroma = fminf(.18f, fmaxf(winner.lightness >= .70f ? .15f : .11f, winner.chroma * 1.14f));
    return rot_from_oklch(winner);
}
