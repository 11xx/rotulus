#define _GNU_SOURCE

#include "engine/writer.h"
#include "engine/writer_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <png.h>
#include <sys/stat.h>
#include <titellus.h>
#include <unistd.h>

enum {
    PICTURE_MEM_LIMIT_BYTES = 16 * 1024 * 1024,
    PICTURE_BAND_TARGET_BYTES = 2 * 1024 * 1024,
    PICTURE_MAX_SIDE = 4000000,
    JXL_BAND_ROWS = 1024,
    JXL_BAND_BYTES = 16 * 1024 * 1024,
};

static const uint64_t picture_max_spill_bytes = UINT64_C(4) * 1024U * 1024U * 1024U;

struct rot_picture {
    uint32_t width;
    uint32_t height;
    size_t row_stride;
    bool has_unseen;
    uint8_t *pixels;
    int spill_fd;
};

typedef struct png_read_ctx {
    rot_picture *pic;
    uint8_t *band_buf;
    rot_status status;
} png_read_ctx;

static rot_status io_status_from_errno(int err) {
    if (err == ENOSPC || err == EDQUOT || err == EFBIG) {
        return ROT_ERR_NO_SPACE;
    }
    return ROT_ERR_IO;
}

static void png_read_silent_error(png_structp png, png_const_charp msg) {
    (void)msg;
    png_longjmp(png, 1);
}

static void png_read_silent_warning(png_structp png, png_const_charp msg) {
    (void)png;
    (void)msg;
}

rot_status rot_spill_read(int fd, uint8_t *dst, size_t len, off_t off) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, dst + done, len - done, off + (off_t)done);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return ROT_ERR_IO;
        }
        if (n == 0) {
            return ROT_ERR_IO;
        }
        done += (size_t)n;
    }
    return ROT_OK;
}

rot_status rot_spill_write(int fd, const uint8_t *src, size_t len, off_t off) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = pwrite(fd, src + done, len - done, off + (off_t)done);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return io_status_from_errno(errno);
        }
        if (n == 0) {
            return ROT_ERR_IO;
        }
        done += (size_t)n;
    }
    return ROT_OK;
}

static rot_status mkdir_parents(char *path) {
    struct stat sb;
    for (size_t i = 1U; path[i] != '\0'; ++i) {
        if (path[i] == '/') {
            path[i] = '\0';
            if ((stat(path, &sb) != 0 || !S_ISDIR(sb.st_mode)) && mkdir(path, 0755) != 0 && errno != EEXIST) {
                return io_status_from_errno(errno);
            }
            path[i] = '/';
        }
    }
    if ((stat(path, &sb) != 0 || !S_ISDIR(sb.st_mode)) && mkdir(path, 0755) != 0 && errno != EEXIST) {
        return io_status_from_errno(errno);
    }
    return ROT_OK;
}

rot_status rot_spill_open(uint64_t total_bytes, int *out_fd) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    size_t cap = 0;
    char *dir = NULL;
    if (xdg != NULL && xdg[0] == '/') {
        cap = strlen(xdg) + sizeof "/rotulus";
        dir = malloc(cap);
        if (dir == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        snprintf(dir, cap, "%s/rotulus", xdg);
    } else if (home != NULL && home[0] != '\0') {
        cap = strlen(home) + sizeof "/.cache/rotulus";
        dir = malloc(cap);
        if (dir == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        snprintf(dir, cap, "%s/.cache/rotulus", home);
    } else {
        cap = sizeof "/tmp/rotulus";
        dir = malloc(cap);
        if (dir == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        memcpy(dir, "/tmp/rotulus", cap);
    }

    rot_status st = mkdir_parents(dir);
    if (st != ROT_OK) {
        free(dir);
        return st;
    }
    size_t tmpl_cap = strlen(dir) + sizeof "/rot-pic-XXXXXX";
    char *tmpl = malloc(tmpl_cap);
    if (tmpl == NULL) {
        free(dir);
        return ROT_ERR_NO_MEMORY;
    }
    snprintf(tmpl, tmpl_cap, "%s/rot-pic-XXXXXX", dir);
    free(dir);

    int fd = mkostemp(tmpl, O_CLOEXEC);
    if (fd < 0) {
        int err = errno;
        free(tmpl);
        return io_status_from_errno(err);
    }
    if (unlink(tmpl) != 0) {
        int err = errno;
        close(fd);
        free(tmpl);
        return io_status_from_errno(err);
    }
    free(tmpl);

    if (total_bytes > (uint64_t)INT64_MAX) {
        close(fd);
        return ROT_ERR_OVERFLOW;
    }
    if (ftruncate(fd, (off_t)total_bytes) != 0) {
        int err = errno;
        close(fd);
        return io_status_from_errno(err);
    }
    *out_fd = fd;
    return ROT_OK;
}

static rot_status picture_alloc_storage(rot_picture *pic, uint32_t width, uint32_t height) {
    if (width == 0U || height == 0U) {
        return ROT_ERR_IO;
    }
    if (width > PICTURE_MAX_SIDE || height > PICTURE_MAX_SIDE) {
        return ROT_ERR_OVERFLOW;
    }
    size_t row_stride = (size_t)width * 4U;
    if ((uint64_t)height > picture_max_spill_bytes / (uint64_t)row_stride) {
        return ROT_ERR_OVERFLOW;
    }
    uint64_t total = (uint64_t)height * (uint64_t)row_stride;
    pic->width = width;
    pic->height = height;
    pic->row_stride = row_stride;
    if (total <= PICTURE_MEM_LIMIT_BYTES) {
        pic->pixels = calloc(1U, (size_t)total);
        if (pic->pixels == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        return ROT_OK;
    }
    return rot_spill_open(total, &pic->spill_fd);
}

static bool row_has_transparent(const uint8_t *rgba, uint32_t width) {
    for (uint32_t x = 0; x < width; ++x) {
        if (rgba[(size_t)x * 4U + 3U] != 255U) {
            return true;
        }
    }
    return false;
}

static uint32_t pick_spill_band_rows(uint32_t width, uint32_t height) {
    size_t row_stride = (size_t)width * 4U;
    size_t max_rows = (row_stride >= PICTURE_BAND_TARGET_BYTES) ? 1U : (PICTURE_BAND_TARGET_BYTES / row_stride);
    uint32_t rows = 1U;
    if (max_rows >= 256U) {
        rows = 256U;
    } else if (max_rows >= 128U) {
        rows = 128U;
    } else if (max_rows >= 64U) {
        rows = 64U;
    } else if (max_rows > 0U) {
        rows = (uint32_t)max_rows;
    }
    return (rows > height) ? height : rows;
}

static rot_status read_png_to_memory(png_structp png, rot_picture *pic, int passes, bool may_have_alpha) {
    size_t row_stride = pic->row_stride;
    for (int p = 0; p < passes; ++p) {
        for (uint32_t y = 0; y < pic->height; ++y) {
            uint8_t *dst = pic->pixels + (size_t)y * row_stride;
            png_read_row(png, dst, NULL);
            if (p == passes - 1 && may_have_alpha && !pic->has_unseen && row_has_transparent(dst, pic->width)) {
                pic->has_unseen = true;
            }
        }
    }
    return ROT_OK;
}

static rot_status read_png_to_spill(png_structp png, png_read_ctx *ctx, int passes, bool may_have_alpha) {
    rot_picture *pic = ctx->pic;
    size_t row_stride = pic->row_stride;
    uint32_t band_rows = pick_spill_band_rows(pic->width, pic->height);
    ctx->band_buf = calloc((size_t)band_rows, row_stride);
    if (ctx->band_buf == NULL) {
        return ROT_ERR_NO_MEMORY;
    }

    for (int p = 0; p < passes; ++p) {
        uint32_t y0 = 0;
        while (y0 < pic->height) {
            uint32_t rows = (pic->height - y0 < band_rows) ? (pic->height - y0) : band_rows;
            size_t bytes = (size_t)rows * row_stride;
            off_t off = (off_t)((uint64_t)y0 * (uint64_t)row_stride);
            if (p > 0) {
                rot_status st = rot_spill_read(pic->spill_fd, ctx->band_buf, bytes, off);
                if (st != ROT_OK) {
                    return st;
                }
            }
            for (uint32_t r = 0; r < rows; ++r) {
                uint8_t *dst = ctx->band_buf + (size_t)r * row_stride;
                png_read_row(png, dst, NULL);
                if (p == passes - 1 && may_have_alpha && !pic->has_unseen && row_has_transparent(dst, pic->width)) {
                    pic->has_unseen = true;
                }
            }
            rot_status st = rot_spill_write(pic->spill_fd, ctx->band_buf, bytes, off);
            if (st != ROT_OK) {
                return st;
            }
            y0 += rows;
        }
    }
    return ROT_OK;
}

static rot_status decode_png_body(png_structp png, png_infop info, FILE *fp, png_read_ctx *ctx) {
    if (setjmp(png_jmpbuf(png))) {
        return (ctx->status != ROT_OK) ? ctx->status : ROT_ERR_IO;
    }

    png_init_io(png, fp);
    png_set_user_limits(png, PICTURE_MAX_SIDE, PICTURE_MAX_SIDE);
    png_read_info(png, info);

    uint32_t w = png_get_image_width(png, info);
    uint32_t h = png_get_image_height(png, info);
    int color_type = png_get_color_type(png, info);
    int bit_depth = png_get_bit_depth(png, info);
    bool has_trns = png_get_valid(png, info, PNG_INFO_tRNS) != 0;
    bool may_have_alpha = ((color_type & PNG_COLOR_MASK_ALPHA) != 0) || has_trns;

    if (bit_depth == 16) {
        png_set_strip_16(png);
    }
    if (color_type == PNG_COLOR_TYPE_PALETTE) {
        png_set_palette_to_rgb(png);
    }
    if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8) {
        png_set_expand_gray_1_2_4_to_8(png);
    }
    if (has_trns) {
        png_set_tRNS_to_alpha(png);
    }
    if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_GRAY_ALPHA) {
        png_set_gray_to_rgb(png);
    }
    if (!may_have_alpha) {
        png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
    }

    int passes = png_set_interlace_handling(png);
    png_read_update_info(png, info);
    if (png_get_rowbytes(png, info) != (size_t)w * 4U) {
        ctx->status = ROT_ERR_IO;
        return ROT_ERR_IO;
    }

    rot_status st = picture_alloc_storage(ctx->pic, w, h);
    if (st == ROT_OK) {
        st = (ctx->pic->pixels != NULL) ? read_png_to_memory(png, ctx->pic, passes, may_have_alpha)
                                        : read_png_to_spill(png, ctx, passes, may_have_alpha);
    }
    if (st != ROT_OK) {
        ctx->status = st;
        return st;
    }

    png_read_end(png, NULL);
    return ROT_OK;
}

static rot_status decode_png_file(FILE *fp, rot_picture *pic) {
    png_structp png =
        png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, png_read_silent_error, png_read_silent_warning);
    if (png == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    png_infop info = png_create_info_struct(png);
    if (info == NULL) {
        png_destroy_read_struct(&png, NULL, NULL);
        return ROT_ERR_NO_MEMORY;
    }

    png_read_ctx ctx = {.pic = pic};
    rot_status st = decode_png_body(png, info, fp, &ctx);
    png_destroy_read_struct(&png, &info, NULL);
    free(ctx.band_buf);
    return st;
}

static rot_status status_from_titellus(titellus_status status) {
    switch (status) {
    case TITELLUS_OK:
        return ROT_OK;
    case TITELLUS_NO_MEMORY:
        return ROT_ERR_NO_MEMORY;
    case TITELLUS_TOO_LARGE:
        return ROT_ERR_OVERFLOW;
    case TITELLUS_NOT_JXL:
    case TITELLUS_UNSUPPORTED:
        return ROT_ERR_UNSUPPORTED;
    default:
        return ROT_ERR_IO;
    }
}

static bool band_has_transparent(const uint8_t *rgba, uint32_t width, uint32_t rows) {
    for (uint32_t y = 0; y < rows; ++y) {
        if (row_has_transparent(rgba + (size_t)y * width * 4U, width)) {
            return true;
        }
    }
    return false;
}

/* Bands as tall as the groups that writers use spare most groups a second decoding. */
static rot_status read_jxl_to_spill(titellus_reader *reader, rot_picture *pic, bool may_have_alpha) {
    const size_t most_rows = JXL_BAND_BYTES / pic->row_stride;
    const uint32_t band_rows = (most_rows >= JXL_BAND_ROWS) ? JXL_BAND_ROWS
                               : (most_rows > 0U)           ? (uint32_t)most_rows
                                                            : 1U;
    uint8_t *band = malloc((size_t)band_rows * pic->row_stride);
    if (band == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    rot_status st = ROT_OK;
    for (uint32_t y = 0; y < pic->height && st == ROT_OK; y += band_rows) {
        const uint32_t rows = (pic->height - y < band_rows) ? pic->height - y : band_rows;
        const titellus_rectangle part = {.top = y, .width = pic->width, .height = rows};
        st = status_from_titellus(titellus_reader_read(reader, part, TITELLUS_RGBA, band, pic->row_stride));
        if (st == ROT_OK) {
            pic->has_unseen = pic->has_unseen || (may_have_alpha && band_has_transparent(band, pic->width, rows));
            st = rot_spill_write(pic->spill_fd, band, (size_t)rows * pic->row_stride,
                                 (off_t)((uint64_t)y * (uint64_t)pic->row_stride));
        }
    }
    free(band);
    return st;
}

/* The same reader for both ways, so that both ask the same of a file. */
static rot_status decode_jxl(const uint8_t *file, size_t size, rot_picture *pic) {
    titellus_info info;
    rot_status st = status_from_titellus(titellus_read_info(file, size, &info));
    if (st != ROT_OK) {
        return st;
    }
    titellus_reader *reader = NULL;
    st = status_from_titellus(titellus_reader_open(file, size, NULL, &reader));
    if (st == ROT_OK && (info.has_other_colours || info.is_multiplied)) {
        st = ROT_ERR_UNSUPPORTED; /* nothing here converts them */
    }
    if (st == ROT_OK) {
        st = picture_alloc_storage(pic, info.width, info.height);
    }
    if (st == ROT_OK && pic->pixels != NULL) {
        const titellus_rectangle all = {.width = pic->width, .height = pic->height};
        st = status_from_titellus(titellus_reader_read(reader, all, TITELLUS_RGBA, pic->pixels, pic->row_stride));
        pic->has_unseen = st == ROT_OK && info.has_alpha && band_has_transparent(pic->pixels, pic->width, pic->height);
    } else if (st == ROT_OK) {
        st = read_jxl_to_spill(reader, pic, info.has_alpha);
    }
    titellus_reader_close(reader);
    return st;
}

static rot_status decode_jxl_file(FILE *fp, rot_picture *pic) {
    struct stat sb;
    if (fstat(fileno(fp), &sb) != 0 || !S_ISREG(sb.st_mode) || sb.st_size <= 0) {
        return ROT_ERR_IO;
    }
    const size_t size = (size_t)sb.st_size;
    uint8_t *file = malloc(size);
    if (file == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    const rot_status st = (fread(file, 1U, size, fp) == size) ? decode_jxl(file, size, pic) : ROT_ERR_IO;
    free(file);
    return st;
}

static rot_status picture_read_rows(void *context, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    const rot_picture *pic = context;
    if (pic == NULL || y > pic->height || rows > pic->height - y) {
        return ROT_ERR_INVALID_ARG;
    }
    if (rows == 0U) {
        return ROT_OK;
    }
    if (rgba == NULL || stride < pic->row_stride) {
        return ROT_ERR_INVALID_ARG;
    }
    if (pic->pixels != NULL) {
        if (stride == pic->row_stride) {
            memcpy(rgba, pic->pixels + (size_t)y * pic->row_stride, (size_t)rows * pic->row_stride);
        } else {
            for (uint32_t i = 0; i < rows; ++i) {
                memcpy(rgba + (size_t)i * stride, pic->pixels + (size_t)(y + i) * pic->row_stride, pic->row_stride);
            }
        }
        return ROT_OK;
    }
    if (stride == pic->row_stride) {
        off_t off = (off_t)((uint64_t)y * (uint64_t)pic->row_stride);
        return rot_spill_read(pic->spill_fd, rgba, (size_t)rows * pic->row_stride, off);
    }
    for (uint32_t i = 0; i < rows; ++i) {
        off_t off = (off_t)((uint64_t)(y + i) * (uint64_t)pic->row_stride);
        rot_status st = rot_spill_read(pic->spill_fd, rgba + (size_t)i * stride, pic->row_stride, off);
        if (st != ROT_OK) {
            return st;
        }
    }
    return ROT_OK;
}

rot_status rot_picture_open(const char *path, rot_picture **out, rot_row_source *out_source) {
    if (path == NULL || path[0] == '\0' || out == NULL || out_source == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return ROT_ERR_IO;
    }

    uint8_t sig[16];
    size_t sig_len = fread(sig, 1U, sizeof sig, fp);
    if (sig_len < 2U || fseeko(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return ROT_ERR_IO;
    }

    bool is_png = (sig_len >= 8U && png_sig_cmp(sig, 0U, 8U) == 0);
    static const uint8_t container[12] = {0U, 0U, 0U, 12U, 'J', 'X', 'L', ' ', 13U, 10U, 0x87U, 10U};
    bool is_jxl = (sig[0] == 0xFFU && sig[1] == 0x0AU) ||
                  (sig_len >= sizeof container && memcmp(sig, container, sizeof container) == 0);
    if (!is_png && !is_jxl) {
        fclose(fp);
        return ROT_ERR_UNSUPPORTED;
    }

    rot_picture *pic = calloc(1U, sizeof *pic);
    if (pic == NULL) {
        fclose(fp);
        return ROT_ERR_NO_MEMORY;
    }
    pic->spill_fd = -1;

    rot_status st = is_png ? decode_png_file(fp, pic) : decode_jxl_file(fp, pic);
    fclose(fp);
    if (st != ROT_OK) {
        rot_picture_close(pic);
        return st;
    }

    *out = pic;
    *out_source = (rot_row_source){
        .width = pic->width,
        .height = pic->height,
        .has_unseen = pic->has_unseen,
        .context = pic,
        .read = picture_read_rows,
    };
    return ROT_OK;
}

void rot_picture_close(rot_picture *picture) {
    if (picture == NULL) {
        return;
    }
    free(picture->pixels);
    if (picture->spill_fd >= 0) {
        close(picture->spill_fd);
    }
    free(picture);
}
