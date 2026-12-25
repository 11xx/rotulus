#include "content.h"

#include <math.h>
#include <stdlib.h>

static const char *const MAP_NAMES[] = {
    "Harbour",   "Oakfield", "Millbrook", "Alder",     "Stonebridge", "Redcliff",  "Westgate", "Ashford",
    "Bramwell",  "Larkspur", "Coldwater", "Pinecrest", "Dunmore",     "Fairhaven", "Greymoor", "Highfield",
    "Ironwood",  "Kingsway", "Lowell",    "Marsh",     "Northwood",   "Oldtown",   "Portside", "Quarry",
    "Riverbend", "Sandbay",  "Thornhill", "Upland",    "Vale",        "Windmere",
};

enum {
    MAP_NAME_COUNT = (int)(sizeof MAP_NAMES / sizeof *MAP_NAMES),
};

static float hash_grid(uint64_t seed, int32_t gx, int32_t gy) {
    uint64_t h = seed ^ ((uint64_t)(uint32_t)gx * UINT64_C(0x9E3779B97F4A7C15)) ^
                 ((uint64_t)(uint32_t)gy * UINT64_C(0xBF58476D1CE4E5B9));
    h = (h ^ (h >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
    h = (h ^ (h >> 27)) * UINT64_C(0x94D049BB133111EB);
    h ^= h >> 31;
    return (float)(h >> 40) * (1.0f / 16777216.0f);
}

static float smoothstep(float t) {
    return t * t * (3.0f - 2.0f * t);
}

static float value_noise(uint64_t seed, float x, float y) {
    int32_t x0 = (int32_t)floorf(x);
    int32_t y0 = (int32_t)floorf(y);
    float sx = smoothstep(x - (float)x0);
    float sy = smoothstep(y - (float)y0);
    float n00 = hash_grid(seed, x0, y0);
    float n10 = hash_grid(seed, x0 + 1, y0);
    float n01 = hash_grid(seed, x0, y0 + 1);
    float n11 = hash_grid(seed, x0 + 1, y0 + 1);
    float nx0 = n00 + sx * (n10 - n00);
    float nx1 = n01 + sx * (n11 - n01);
    return nx0 + sy * (nx1 - nx0);
}

static void paint_terrain(uint64_t seed, uint8_t *rgba, uint32_t w, uint32_t h) {
    size_t stride = (size_t)w * 4U;
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *row = rgba + (size_t)y * stride;
        float fy1 = (float)y * (1.0f / 220.0f);
        float fy2 = (float)y * (1.0f / 95.0f);
        for (uint32_t x = 0; x < w; ++x) {
            float fx1 = (float)x * (1.0f / 220.0f);
            float fx2 = (float)x * (1.0f / 95.0f);
            float n = value_noise(seed, fx1, fy1) * 0.68f + value_noise(seed ^ 0x5555U, fx2, fy2) * 0.32f;
            uint8_t *p = row + (size_t)x * 4U;
            if (n > 0.64f) {
                p[0] = 166;
                p[1] = 208;
                p[2] = 224;
            } else if (n < 0.36f) {
                p[0] = 198;
                p[1] = 224;
                p[2] = 178;
            } else {
                p[0] = 242;
                p[1] = 239;
                p[2] = 233;
            }
            p[3] = 255;
        }
    }
}

static void paint_roads(sc_rng *rng, uint8_t *rgba, uint32_t w, uint32_t h) {
    size_t stride = (size_t)w * 4U;
    uint32_t road_count = (w * h) / 18000U + 40U;
    for (uint32_t r = 0; r < road_count; ++r) {
        float px = sc_rng_f32(rng) * (float)w;
        float py = sc_rng_f32(rng) * (float)h;
        float ang = sc_rng_f32(rng) * 6.2831853f;
        uint32_t tier = sc_rng_u32(rng, 6U);
        float width = (tier == 0U) ? 8.5f : ((tier < 3U) ? 5.0f : 3.2f);
        sc_rgba casing = {196, 190, 182, 255};
        sc_rgba fill = (tier == 0U) ? (sc_rgba){248, 212, 116, 255} : (sc_rgba){255, 255, 255, 255};

        float pts_x[14];
        float pts_y[14];
        pts_x[0] = px;
        pts_y[0] = py;
        for (int k = 1; k < 14; ++k) {
            ang += (sc_rng_f32(rng) - 0.5f) * 0.65f;
            px += cosf(ang) * 65.0f;
            py += sinf(ang) * 65.0f;
            pts_x[k] = px;
            pts_y[k] = py;
        }
        for (int k = 0; k < 13; ++k) {
            sc_draw_thick_line(rgba, w, h, stride, pts_x[k], pts_y[k], pts_x[k + 1], pts_y[k + 1], width + 2.4f,
                               casing);
        }
        for (int k = 0; k < 13; ++k) {
            sc_draw_thick_line(rgba, w, h, stride, pts_x[k], pts_y[k], pts_x[k + 1], pts_y[k + 1], width, fill);
        }
    }
}

static void paint_labels(sc_rng *rng, uint8_t *rgba, uint32_t w, uint32_t h, const sc_font *font) {
    size_t stride = (size_t)w * 4U;
    uint32_t count = (w * h) / 17000U + 12U;
    sc_rgba halo = {248, 246, 242, 220};
    sc_rgba ink = {68, 70, 82, 255};
    for (uint32_t i = 0; i < count; ++i) {
        int32_t x = (int32_t)sc_rng_u32(rng, w > 120U ? w - 110U : 1U) + 10;
        int32_t y = (int32_t)sc_rng_u32(rng, h > 36U ? h - 28U : 1U) + 10;
        const char *name = MAP_NAMES[sc_rng_u32(rng, (uint32_t)MAP_NAME_COUNT)];
        sc_font_draw(font, rgba, w, h, stride, x - 1, y, name, halo);
        sc_font_draw(font, rgba, w, h, stride, x + 1, y, name, halo);
        sc_font_draw(font, rgba, w, h, stride, x, y - 1, name, halo);
        sc_font_draw(font, rgba, w, h, stride, x, y + 1, name, halo);
        sc_font_draw(font, rgba, w, h, stride, x, y, name, ink);
    }
}

uint8_t *sc_map_generate(uint64_t seed, uint32_t w, uint32_t h, const sc_font *label_font) {
    if (w == 0 || h == 0 || label_font == NULL) {
        return NULL;
    }
    uint8_t *rgba = calloc((size_t)w * h, 4U);
    if (rgba == NULL) {
        return NULL;
    }
    paint_terrain(seed, rgba, w, h);
    sc_rng rng = {.state = seed ^ UINT64_C(0xA11CE5EED1234567)};
    paint_roads(&rng, rgba, w, h);
    paint_labels(&rng, rgba, w, h, label_font);
    return rgba;
}
