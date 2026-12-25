#define _POSIX_C_SOURCE 200809L

#include "rotulus/rotulus.h"

#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const status_names[] = {
    [ROT_OK] = "ok",
    [ROT_ERR_INVALID_ARG] = "invalid-arg",
    [ROT_ERR_NO_MEMORY] = "no-memory",
    [ROT_ERR_OVERFLOW] = "overflow",
    [ROT_ERR_IO] = "io-error",
    [ROT_ERR_WAYLAND] = "wayland-error",
    [ROT_ERR_UNSUPPORTED] = "unsupported",
    [ROT_ERR_MIXED_SCALE] = "mixed-scale",
    [ROT_ERR_CANCELLED] = "cancelled",
    [ROT_ERR_EMPTY] = "empty",
};
static_assert(sizeof status_names / sizeof *status_names == ROT_STATUS_COUNT, "status_names length");

static const char *const cut_kind_names[] = {
    [ROT_CUT_BLANK_ROW] = "blank_row",
    [ROT_CUT_OVERLAP] = "overlap",
    [ROT_CUT_END] = "end",
};
static_assert(sizeof cut_kind_names / sizeof *cut_kind_names == ROT_CUT_KIND_COUNT, "cut_kind_names length");

const char *rot_status_name(rot_status status) {
    if ((int)status < 0 || (int)status >= ROT_STATUS_COUNT) {
        return "unknown";
    }
    return status_names[status];
}

const char *rot_cut_kind_name(rot_cut_kind kind) {
    if ((int)kind < 0 || (int)kind >= ROT_CUT_KIND_COUNT) {
        return "unknown";
    }
    return cut_kind_names[kind];
}

rot_status rot_image_alloc(uint32_t width, uint32_t height, rot_image *out) {
    if (out == NULL || width == 0U || height == 0U) {
        return ROT_ERR_INVALID_ARG;
    }
    if (width > UINT32_MAX / 4U) {
        return ROT_ERR_OVERFLOW;
    }
    uint32_t stride = width * 4U;
    if ((size_t)height > SIZE_MAX / (size_t)stride) {
        return ROT_ERR_OVERFLOW;
    }
    size_t total = (size_t)stride * (size_t)height;
    uint8_t *buf = calloc(1U, total);
    if (buf == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    *out = (rot_image){
        .width = width,
        .height = height,
        .stride = stride,
        .rgba = buf,
    };
    return ROT_OK;
}

void rot_image_free(rot_image *img) {
    if (img == NULL) {
        return;
    }
    free(img->rgba);
    *img = (rot_image){0};
}

rot_status rot_image_copy(const rot_image *src, rot_image *out) {
    if (src == NULL || src->rgba == NULL || out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_image dst = {0};
    rot_status st = rot_image_alloc(src->width, src->height, &dst);
    if (st != ROT_OK) {
        return st;
    }
    size_t row_bytes = (size_t)src->width * 4U;
    for (uint32_t y = 0; y < src->height; ++y) {
        memcpy(dst.rgba + (size_t)y * dst.stride, src->rgba + (size_t)y * src->stride, row_bytes);
    }
    *out = dst;
    return ROT_OK;
}

static void configure_png_rgba(png_structp png, png_infop info) {
    int color_type = png_get_color_type(png, info);
    int bit_depth = png_get_bit_depth(png, info);
    if (bit_depth == 16) {
        png_set_strip_16(png);
    }
    if (color_type == PNG_COLOR_TYPE_PALETTE) {
        png_set_palette_to_rgb(png);
    }
    if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8) {
        png_set_expand_gray_1_2_4_to_8(png);
    }
    if (png_get_valid(png, info, PNG_INFO_tRNS)) {
        png_set_tRNS_to_alpha(png);
    }
    if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_GRAY_ALPHA) {
        png_set_gray_to_rgb(png);
    }
    if (color_type == PNG_COLOR_TYPE_RGB || color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_PALETTE) {
        png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
    }
    png_read_update_info(png, info);
}

rot_status rot_png_read(const char *path, rot_image *out) {
    if (path == NULL || out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return ROT_ERR_IO;
    }
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (png == NULL) {
        fclose(fp);
        return ROT_ERR_NO_MEMORY;
    }
    png_infop info = png_create_info_struct(png);
    if (info == NULL) {
        png_destroy_read_struct(&png, NULL, NULL);
        fclose(fp);
        return ROT_ERR_NO_MEMORY;
    }
    rot_image img = {0};
    png_bytep *rows = NULL;
    if (setjmp(png_jmpbuf(png))) {
        free(rows);
        rot_image_free(&img);
        png_destroy_read_struct(&png, &info, NULL);
        fclose(fp);
        return ROT_ERR_IO;
    }
    png_init_io(png, fp);
    png_read_info(png, info);
    uint32_t w = png_get_image_width(png, info);
    uint32_t h = png_get_image_height(png, info);
    configure_png_rgba(png, info);

    rot_status st = rot_image_alloc(w, h, &img);
    if (st != ROT_OK) {
        png_destroy_read_struct(&png, &info, NULL);
        fclose(fp);
        return st;
    }
    rows = calloc(h, sizeof *rows);
    if (rows == NULL) {
        rot_image_free(&img);
        png_destroy_read_struct(&png, &info, NULL);
        fclose(fp);
        return ROT_ERR_NO_MEMORY;
    }
    for (uint32_t y = 0; y < h; ++y) {
        rows[y] = img.rgba + (size_t)y * img.stride;
    }
    png_read_image(png, rows);
    png_read_end(png, NULL);
    free(rows);
    png_destroy_read_struct(&png, &info, NULL);
    fclose(fp);
    *out = img;
    return ROT_OK;
}
