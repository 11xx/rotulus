#define _POSIX_C_SOURCE 200809L

#include "score.h"

#include <errno.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

enum {
    PNG_MAX_ROWS = 4096,
    PNG_BAND_ROWS = 64,
};

typedef struct png_stream {
    FILE *fp;
    png_structp png;
    png_infop info;
} png_stream;

static bool png_stream_open(png_stream *ps, const char *path, uint32_t w, uint32_t h) {
    *ps = (png_stream){0};
    ps->fp = fopen(path, "wb");
    if (ps->fp == NULL) {
        return false;
    }
    ps->png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (ps->png == NULL) {
        fclose(ps->fp);
        return false;
    }
    ps->info = png_create_info_struct(ps->png);
    if (ps->info == NULL) {
        png_destroy_write_struct(&ps->png, NULL);
        fclose(ps->fp);
        return false;
    }
    if (setjmp(png_jmpbuf(ps->png))) {
        png_destroy_write_struct(&ps->png, &ps->info);
        fclose(ps->fp);
        return false;
    }
    png_init_io(ps->png, ps->fp);
    png_set_compression_level(ps->png, 3);
    png_set_IHDR(ps->png, ps->info, w, h, 8, PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
                 PNG_FILTER_TYPE_DEFAULT);
    png_write_info(ps->png, ps->info);
    return true;
}

static bool png_stream_write_row(png_stream *ps, uint8_t *row) {
    if (setjmp(png_jmpbuf(ps->png))) {
        return false;
    }
    png_write_row(ps->png, row);
    return true;
}

static void png_stream_close(png_stream *ps, bool finish) {
    if (ps->png != NULL) {
        if (finish && !setjmp(png_jmpbuf(ps->png))) {
            png_write_end(ps->png, NULL);
        }
        png_destroy_write_struct(&ps->png, &ps->info);
    }
    if (ps->fp != NULL) {
        fclose(ps->fp);
    }
    *ps = (png_stream){0};
}

static bool find_part_for_row(const rot_page_part *parts, size_t count, uint32_t y, size_t *out_idx) {
    for (size_t i = 0; i < count; ++i) {
        uint32_t h =
            (parts[i].bounds.y1 > parts[i].bounds.y0) ? (uint32_t)(parts[i].bounds.y1 - parts[i].bounds.y0) : 0U;
        if (y >= parts[i].y_start && y < parts[i].y_start + h) {
            *out_idx = i;
            return true;
        }
    }
    return false;
}

static void build_diff_row(const sc_scene *sc, uint32_t doc_idx, int32_t tx0, int32_t ty, uint32_t width, uint8_t tol,
                           const uint8_t *got, const uint8_t *truth, uint8_t *diff, bool in_part) {
    for (uint32_t x = 0; x < width; ++x) {
        const uint8_t *g = got + (size_t)x * 4U;
        const uint8_t *t = truth + (size_t)x * 4U;
        uint8_t *d = diff + (size_t)x * 4U;
        if (!in_part) {
            d[0] = 240;
            d[1] = 180;
            d[2] = 40;
            d[3] = 255;
            continue;
        }
        if (g[3] == 0U) {
            d[0] = 0;
            d[1] = 210;
            d[2] = 245;
            d[3] = 255;
        } else if (sc_scene_pixel_matches(sc, doc_idx, tx0 + (int32_t)x, ty, g, t, tol)) {
            uint8_t l = (uint8_t)(((uint32_t)g[0] * 77U + (uint32_t)g[1] * 150U + (uint32_t)g[2] * 29U) >> 9);
            d[0] = l;
            d[1] = l;
            d[2] = l;
            d[3] = 255;
        } else {
            d[0] = 255;
            d[1] = 36;
            d[2] = 36;
            d[3] = 255;
        }
    }
}

bool sc_write_diff_pngs(const char *dir, const sc_scene *sc, const rot_row_source *src, const rot_page_part *parts,
                        size_t part_count, const sc_part_align *aligns, uint8_t tol) {
    if (dir == NULL || sc == NULL || src == NULL || src->width == 0 || src->height == 0) {
        return false;
    }
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) {
        return false;
    }
    const char *name = sc_scene_spec(sc)->name;
    char p_truth[2048];
    char p_res[2048];
    char p_diff[2048];
    int n1 = snprintf(p_truth, sizeof p_truth, "%s/%s_truth.png", dir, name);
    int n2 = snprintf(p_res, sizeof p_res, "%s/%s_result.png", dir, name);
    int n3 = snprintf(p_diff, sizeof p_diff, "%s/%s_diff.png", dir, name);
    if (n1 < 0 || (size_t)n1 >= sizeof p_truth || n2 < 0 || (size_t)n2 >= sizeof p_res || n3 < 0 ||
        (size_t)n3 >= sizeof p_diff) {
        return false;
    }

    uint32_t w = src->width;
    uint32_t h = src->height > PNG_MAX_ROWS ? PNG_MAX_ROWS : src->height;
    size_t stride = (size_t)w * 4U;

    png_stream s_truth = {0};
    png_stream s_res = {0};
    png_stream s_diff = {0};
    uint8_t *got_buf = calloc((size_t)PNG_BAND_ROWS, stride);
    uint8_t *truth_row = calloc(1, stride);
    uint8_t *diff_row = calloc(1, stride);
    bool ok = (got_buf != NULL && truth_row != NULL && diff_row != NULL && png_stream_open(&s_truth, p_truth, w, h) &&
               png_stream_open(&s_res, p_res, w, h) && png_stream_open(&s_diff, p_diff, w, h));

    for (uint32_t y = 0; ok && y < h; y += PNG_BAND_ROWS) {
        uint32_t bh = (y + PNG_BAND_ROWS <= h) ? PNG_BAND_ROWS : (h - y);
        if (src->read(src->context, y, bh, got_buf, stride) != ROT_OK) {
            ok = false;
            break;
        }
        for (uint32_t r = 0; ok && r < bh; ++r) {
            uint32_t cy = y + r;
            size_t pidx = 0;
            bool in_part = find_part_for_row(parts, part_count, cy, &pidx);
            uint32_t doc_idx = 0;
            int32_t tx0 = 0;
            int32_t ty = 0;
            memset(truth_row, 0, stride);
            if (in_part) {
                uint32_t pw = (uint32_t)(parts[pidx].bounds.x1 - parts[pidx].bounds.x0);
                if (pw > w) {
                    pw = w;
                }
                doc_idx = aligns[pidx].doc_index;
                tx0 = parts[pidx].bounds.x0 + aligns[pidx].origin_x;
                ty = parts[pidx].bounds.y0 + aligns[pidx].origin_y + (int32_t)(cy - parts[pidx].y_start);
                sc_scene_truth_band(sc, doc_idx, tx0, ty, pw, 1U, truth_row, stride);
            }
            uint8_t *got_row = got_buf + (size_t)r * stride;
            build_diff_row(sc, doc_idx, tx0, ty, w, tol, got_row, truth_row, diff_row, in_part);
            ok = png_stream_write_row(&s_truth, truth_row) && png_stream_write_row(&s_res, got_row) &&
                 png_stream_write_row(&s_diff, diff_row);
        }
    }

    png_stream_close(&s_truth, ok);
    png_stream_close(&s_res, ok);
    png_stream_close(&s_diff, ok);
    free(got_buf);
    free(truth_row);
    free(diff_row);
    return ok;
}
