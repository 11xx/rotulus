#include "content.h"

#include <math.h>
#include <string.h>

uint64_t sc_rng_next(sc_rng *rng) {
    uint64_t z = (rng->state += UINT64_C(0x9E3779B97F4A7C15));
    z = (z ^ (z >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94D049BB133111EB);
    return z ^ (z >> 31);
}

uint32_t sc_rng_u32(sc_rng *rng, uint32_t bound) {
    if (bound <= 1U) {
        return 0U;
    }
    return (uint32_t)(sc_rng_next(rng) % bound);
}

float sc_rng_f32(sc_rng *rng) {
    return (float)(sc_rng_next(rng) >> 40) * (1.0f / 16777216.0f);
}

static inline void blend_px(uint8_t *dst, sc_rgba c, uint32_t cov) {
    uint32_t a = (cov * c.a + 127U) / 255U;
    if (a == 0U) {
        return;
    }
    if (a == 255U) {
        dst[0] = c.r;
        dst[1] = c.g;
        dst[2] = c.b;
        dst[3] = 255U;
        return;
    }
    uint32_t inv = 255U - a;
    dst[0] = (uint8_t)((dst[0] * inv + c.r * a + 127U) / 255U);
    dst[1] = (uint8_t)((dst[1] * inv + c.g * a + 127U) / 255U);
    dst[2] = (uint8_t)((dst[2] * inv + c.b * a + 127U) / 255U);
    dst[3] = 255U;
}

void sc_fill_rect(uint8_t *rgba, uint32_t bw, uint32_t bh, size_t stride, int32_t x, int32_t y, int32_t w, int32_t h,
                  sc_rgba c) {
    if (w <= 0 || h <= 0 || c.a == 0) {
        return;
    }
    int32_t x0 = x < 0 ? 0 : x;
    int32_t y0 = y < 0 ? 0 : y;
    int32_t x1 = x + w > (int32_t)bw ? (int32_t)bw : x + w;
    int32_t y1 = y + h > (int32_t)bh ? (int32_t)bh : y + h;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    for (int32_t py = y0; py < y1; ++py) {
        uint8_t *row = rgba + (size_t)py * stride;
        if (c.a == 255) {
            for (int32_t px = x0; px < x1; ++px) {
                uint8_t *p = row + (size_t)px * 4U;
                p[0] = c.r;
                p[1] = c.g;
                p[2] = c.b;
                p[3] = 255U;
            }
        } else {
            for (int32_t px = x0; px < x1; ++px) {
                blend_px(row + (size_t)px * 4U, c, 255U);
            }
        }
    }
}

static float rrect_sdf(float px, float py, float cx, float cy, float hx, float hy, float r) {
    float qx = fabsf(px - cx) - (hx - r);
    float qy = fabsf(py - cy) - (hy - r);
    float ox = qx > 0.0f ? qx : 0.0f;
    float oy = qy > 0.0f ? qy : 0.0f;
    float inside = qx > qy ? qx : qy;
    if (inside > 0.0f) {
        inside = 0.0f;
    }
    return sqrtf(ox * ox + oy * oy) + inside - r;
}

void sc_fill_rrect(uint8_t *rgba, uint32_t bw, uint32_t bh, size_t stride, int32_t x, int32_t y, int32_t w, int32_t h,
                   int32_t radius, sc_rgba c) {
    if (w <= 0 || h <= 0 || c.a == 0) {
        return;
    }
    if (radius <= 0) {
        sc_fill_rect(rgba, bw, bh, stride, x, y, w, h, c);
        return;
    }
    float hx = (float)w * 0.5f;
    float hy = (float)h * 0.5f;
    float cx = (float)x + hx;
    float cy = (float)y + hy;
    float r = (float)radius;
    if (r > hx) {
        r = hx;
    }
    if (r > hy) {
        r = hy;
    }
    int32_t x0 = x < 0 ? 0 : x;
    int32_t y0 = y < 0 ? 0 : y;
    int32_t x1 = x + w > (int32_t)bw ? (int32_t)bw : x + w;
    int32_t y1 = y + h > (int32_t)bh ? (int32_t)bh : y + h;
    for (int32_t py = y0; py < y1; ++py) {
        uint8_t *row = rgba + (size_t)py * stride;
        for (int32_t px = x0; px < x1; ++px) {
            float d = rrect_sdf((float)px + 0.5f, (float)py + 0.5f, cx, cy, hx, hy, r);
            float cov = 0.5f - d;
            if (cov > 0.0f) {
                if (cov > 1.0f) {
                    cov = 1.0f;
                }
                blend_px(row + (size_t)px * 4U, c, (uint32_t)(cov * 255.0f + 0.5f));
            }
        }
    }
}

void sc_stroke_rrect(uint8_t *rgba, uint32_t bw, uint32_t bh, size_t stride, int32_t x, int32_t y, int32_t w, int32_t h,
                     int32_t radius, sc_rgba c) {
    if (w <= 0 || h <= 0 || c.a == 0) {
        return;
    }
    float hx = (float)w * 0.5f;
    float hy = (float)h * 0.5f;
    float cx = (float)x + hx;
    float cy = (float)y + hy;
    float r = (float)radius;
    if (r > hx) {
        r = hx;
    }
    if (r > hy) {
        r = hy;
    }
    int32_t x0 = x - 1 < 0 ? 0 : x - 1;
    int32_t y0 = y - 1 < 0 ? 0 : y - 1;
    int32_t x1 = x + w + 1 > (int32_t)bw ? (int32_t)bw : x + w + 1;
    int32_t y1 = y + h + 1 > (int32_t)bh ? (int32_t)bh : y + h + 1;
    for (int32_t py = y0; py < y1; ++py) {
        uint8_t *row = rgba + (size_t)py * stride;
        for (int32_t px = x0; px < x1; ++px) {
            float d = fabsf(rrect_sdf((float)px + 0.5f, (float)py + 0.5f, cx, cy, hx, hy, r) + 0.5f);
            float cov = 1.0f - d;
            if (cov > 0.0f) {
                if (cov > 1.0f) {
                    cov = 1.0f;
                }
                blend_px(row + (size_t)px * 4U, c, (uint32_t)(cov * 255.0f + 0.5f));
            }
        }
    }
}

void sc_fill_circle(uint8_t *rgba, uint32_t bw, uint32_t bh, size_t stride, float cx, float cy, float r, sc_rgba c) {
    if (r <= 0.0f || c.a == 0) {
        return;
    }
    int32_t x0 = (int32_t)floorf(cx - r - 1.0f);
    int32_t y0 = (int32_t)floorf(cy - r - 1.0f);
    int32_t x1 = (int32_t)ceilf(cx + r + 1.0f);
    int32_t y1 = (int32_t)ceilf(cy + r + 1.0f);
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 > (int32_t)bw) {
        x1 = (int32_t)bw;
    }
    if (y1 > (int32_t)bh) {
        y1 = (int32_t)bh;
    }
    for (int32_t py = y0; py < y1; ++py) {
        float dy = (float)py + 0.5f - cy;
        uint8_t *row = rgba + (size_t)py * stride;
        for (int32_t px = x0; px < x1; ++px) {
            float dx = (float)px + 0.5f - cx;
            float cov = r + 0.5f - sqrtf(dx * dx + dy * dy);
            if (cov > 0.0f) {
                if (cov > 1.0f) {
                    cov = 1.0f;
                }
                blend_px(row + (size_t)px * 4U, c, (uint32_t)(cov * 255.0f + 0.5f));
            }
        }
    }
}

void sc_draw_thick_line(uint8_t *rgba, uint32_t bw, uint32_t bh, size_t stride, float x0, float y0, float x1, float y1,
                        float width, sc_rgba c) {
    float r = width * 0.5f;
    float pad = r + 1.5f;
    int32_t min_x = (int32_t)floorf((x0 < x1 ? x0 : x1) - pad);
    int32_t min_y = (int32_t)floorf((y0 < y1 ? y0 : y1) - pad);
    int32_t max_x = (int32_t)ceilf((x0 > x1 ? x0 : x1) + pad);
    int32_t max_y = (int32_t)ceilf((y0 > y1 ? y0 : y1) + pad);
    if (min_x < 0) {
        min_x = 0;
    }
    if (min_y < 0) {
        min_y = 0;
    }
    if (max_x > (int32_t)bw) {
        max_x = (int32_t)bw;
    }
    if (max_y > (int32_t)bh) {
        max_y = (int32_t)bh;
    }
    float vx = x1 - x0;
    float vy = y1 - y0;
    float len2 = vx * vx + vy * vy;
    for (int32_t py = min_y; py < max_y; ++py) {
        uint8_t *row = rgba + (size_t)py * stride;
        float fy = (float)py + 0.5f;
        for (int32_t px = min_x; px < max_x; ++px) {
            float fx = (float)px + 0.5f;
            float t = 0.0f;
            if (len2 > 1e-6f) {
                t = ((fx - x0) * vx + (fy - y0) * vy) / len2;
                if (t < 0.0f) {
                    t = 0.0f;
                } else if (t > 1.0f) {
                    t = 1.0f;
                }
            }
            float dx = x0 + t * vx - fx;
            float dy = y0 + t * vy - fy;
            float cov = r + 0.5f - sqrtf(dx * dx + dy * dy);
            if (cov > 0.0f) {
                if (cov > 1.0f) {
                    cov = 1.0f;
                }
                blend_px(row + (size_t)px * 4U, c, (uint32_t)(cov * 255.0f + 0.5f));
            }
        }
    }
}
