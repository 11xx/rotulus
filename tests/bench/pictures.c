#include "pictures.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "content.h"

static void draw_document(uint8_t *rgba, uint32_t width, uint32_t height, sc_doc_kind kind, uint32_t x, uint32_t y,
                          uint32_t doc_width) {
    sc_doc_config cfg = {.kind = kind, .seed = 7U, .width = doc_width, .height = height - y};
    sc_doc *doc = NULL;
    if (!sc_doc_open(&cfg, &doc)) {
        fputs("bench: cannot draw a document\n", stderr);
        exit(1);
    }
    size_t stride = (size_t)width * 4U;
    sc_doc_render_rect(doc, 0, 0, doc_width, height - y, rgba + (size_t)y * stride + (size_t)x * 4U, stride, NULL);
    sc_doc_close(doc);
}

static void draw_interface(uint8_t *rgba, uint32_t width, uint32_t height) {
    size_t stride = (size_t)width * 4U;
    int32_t w = (int32_t)width;
    int32_t h = (int32_t)height;
    sc_fill_rect(rgba, width, height, stride, 0, 0, w, h, (sc_rgba){246U, 245U, 244U, 255U});
    sc_fill_rect(rgba, width, height, stride, 0, 0, w, 48, (sc_rgba){235U, 235U, 237U, 255U});
    for (int32_t i = 0; i < 6; ++i) {
        sc_fill_rrect(rgba, width, height, stride, 12 + i * 44, 8, 32, 32, 8, (sc_rgba){53U, 132U, 228U, 255U});
    }
    for (int32_t y = 64; y + 40 < h; y += 48) {
        sc_fill_rrect(rgba, width, height, stride, 12, y, w / 5, 40, 10, (sc_rgba){222U, 221U, 218U, 255U});
        sc_fill_circle(rgba, width, height, stride, 36.0f, (float)y + 20.0f, 11.0f, (sc_rgba){46U, 194U, 126U, 255U});
    }
    uint32_t left = width / 4U;
    draw_document(rgba, width, height, SC_DOC_CHAT, left, 64U, (width - left) / 2U);
}

static float lattice(uint32_t x, uint32_t y, uint32_t channel) {
    uint32_t v = x * 374761393U + y * 668265263U + channel * 2246822519U;
    v = (v ^ (v >> 13U)) * 1274126177U;
    return (float)((v ^ (v >> 16U)) & 0xFFFFU) / 65535.0f;
}

static float smooth_noise(float x, float y, uint32_t channel) {
    uint32_t ix = (uint32_t)x;
    uint32_t iy = (uint32_t)y;
    float fx = x - (float)ix;
    float fy = y - (float)iy;
    fx = fx * fx * (3.0f - 2.0f * fx);
    fy = fy * fy * (3.0f - 2.0f * fy);
    float top = lattice(ix, iy, channel) * (1.0f - fx) + lattice(ix + 1U, iy, channel) * fx;
    float low = lattice(ix, iy + 1U, channel) * (1.0f - fx) + lattice(ix + 1U, iy + 1U, channel) * fx;
    return top * (1.0f - fy) + low * fy;
}

/* Soft shapes at several sizes with a little sensor grain. */
static void draw_photo(uint8_t *rgba, uint32_t width, uint32_t height) {
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            float shared = 0.0f;
            float amount = 0.5f;
            for (float size = 240.0f; size > 6.0f; size /= 2.5f) {
                shared += amount * smooth_noise((float)x / size, (float)y / size, 9U);
                amount *= 0.55f;
            }
            uint8_t *px = rgba + ((size_t)y * width + x) * 4U;
            for (uint32_t c = 0; c < 3U; ++c) {
                float tint = smooth_noise((float)x / 400.0f, (float)y / 400.0f, c);
                float grain = (lattice(x, y, c + 20U) - 0.5f) * 5.0f;
                px[c] = (uint8_t)fminf(255.0f, fmaxf(0.0f, shared * (110.0f + 120.0f * tint) + grain + 12.0f));
            }
        }
    }
}

uint8_t *bench_picture(bench_content content, uint32_t width, uint32_t height) {
    uint8_t *pixels = calloc((size_t)width * height, 4U);
    if (pixels == NULL) {
        fputs("bench: out of memory\n", stderr);
        exit(1);
    }
    switch (content) {
    case BENCH_INTERFACE:
        draw_interface(pixels, width, height);
        break;
    case BENCH_TEXT:
        draw_document(pixels, width, height, SC_DOC_ARTICLE, 0U, 0U, width);
        break;
    case BENCH_DARK:
        draw_document(pixels, width, height, SC_DOC_TERMINAL, 0U, 0U, width);
        break;
    case BENCH_TABLE:
        draw_document(pixels, width, height, SC_DOC_IDENTICAL_TABLE, 0U, 0U, width);
        break;
    case BENCH_MAP:
        draw_document(pixels, width, height, SC_DOC_MAP, 0U, 0U, width);
        break;
    case BENCH_PHOTO:
        draw_photo(pixels, width, height);
        break;
    }
    for (size_t i = 0; i < (size_t)width * height; ++i) {
        uint8_t red = pixels[i * 4U];
        pixels[i * 4U] = pixels[i * 4U + 2U];
        pixels[i * 4U + 2U] = red;
    }
    return pixels;
}
