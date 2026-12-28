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

#include <jxl/decode.h>
#include <jxl/memory_manager.h>
#include <png.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    PICTURE_MEM_LIMIT_BYTES = 16 * 1024 * 1024,
    PICTURE_IO_CHUNK_BYTES = 64 * 1024,
    PICTURE_IO_MAX_BYTES = 4 * 1024 * 1024,
    PICTURE_BAND_TARGET_BYTES = 2 * 1024 * 1024,
    PICTURE_MAX_SIDE = 4000000,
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

typedef struct jxl_read_ctx {
    rot_picture *pic;
    bool check_alpha;
    bool failed;
    rot_status status;
    uint32_t band_rows;
    uint32_t cur_band;
    bool has_band;
    uint8_t *band_buf;
    uint8_t *band_touched;
} jxl_read_ctx;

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

static rot_status jxl_band_init(jxl_read_ctx *ctx) {
    rot_picture *pic = ctx->pic;
    ctx->band_rows = pick_spill_band_rows(pic->width, pic->height);
    uint64_t num_bands = ((uint64_t)pic->height + (uint64_t)ctx->band_rows - 1U) / (uint64_t)ctx->band_rows;
    uint64_t touched_bytes = (num_bands + 7U) / 8U;
    if (touched_bytes > SIZE_MAX) {
        return ROT_ERR_OVERFLOW;
    }
    ctx->band_buf = malloc((size_t)ctx->band_rows * pic->row_stride);
    ctx->band_touched = calloc((size_t)touched_bytes, 1U);
    if (ctx->band_buf == NULL || ctx->band_touched == NULL) {
        free(ctx->band_buf);
        free(ctx->band_touched);
        ctx->band_buf = NULL;
        ctx->band_touched = NULL;
        return ROT_ERR_NO_MEMORY;
    }
    return ROT_OK;
}

static rot_status jxl_band_flush(jxl_read_ctx *ctx) {
    if (!ctx->has_band) {
        return ROT_OK;
    }
    rot_picture *pic = ctx->pic;
    uint32_t y0 = ctx->cur_band * ctx->band_rows;
    uint32_t rows = (pic->height - y0 < ctx->band_rows) ? (pic->height - y0) : ctx->band_rows;
    off_t off = (off_t)((uint64_t)y0 * (uint64_t)pic->row_stride);
    rot_status st = rot_spill_write(pic->spill_fd, ctx->band_buf, (size_t)rows * pic->row_stride, off);
    ctx->band_touched[ctx->cur_band >> 3U] |= (uint8_t)(1U << (ctx->cur_band & 7U));
    ctx->has_band = false;
    return st;
}

static rot_status jxl_band_select(jxl_read_ctx *ctx, uint32_t band) {
    if (ctx->has_band && ctx->cur_band == band) {
        return ROT_OK;
    }
    rot_status st = jxl_band_flush(ctx);
    if (st != ROT_OK) {
        return st;
    }
    rot_picture *pic = ctx->pic;
    uint32_t y0 = band * ctx->band_rows;
    uint32_t rows = (pic->height - y0 < ctx->band_rows) ? (pic->height - y0) : ctx->band_rows;
    size_t bytes = (size_t)rows * pic->row_stride;
    if ((ctx->band_touched[band >> 3U] & (1U << (band & 7U))) != 0U) {
        off_t off = (off_t)((uint64_t)y0 * (uint64_t)pic->row_stride);
        st = rot_spill_read(pic->spill_fd, ctx->band_buf, bytes, off);
        if (st != ROT_OK) {
            return st;
        }
    } else {
        memset(ctx->band_buf, 0, bytes);
    }
    ctx->cur_band = band;
    ctx->has_band = true;
    return ROT_OK;
}

static void jxl_image_out_cb(void *opaque, size_t x, size_t y, size_t num_pixels, const void *pixels) {
    jxl_read_ctx *ctx = opaque;
    rot_picture *pic = ctx->pic;
    if (ctx->failed || y >= pic->height || x > pic->width || num_pixels > pic->width - x) {
        ctx->failed = true;
        return;
    }
    const uint8_t *src = pixels;
    size_t bytes = num_pixels * 4U;
    if (ctx->check_alpha && !pic->has_unseen && row_has_transparent(src, (uint32_t)num_pixels)) {
        pic->has_unseen = true;
    }
    if (pic->pixels != NULL) {
        memcpy(pic->pixels + y * pic->row_stride + x * 4U, src, bytes);
        return;
    }
    uint32_t band = (uint32_t)y / ctx->band_rows;
    rot_status st = jxl_band_select(ctx, band);
    if (st != ROT_OK) {
        ctx->failed = true;
        ctx->status = st;
        return;
    }
    size_t rel_y = y - (size_t)band * ctx->band_rows;
    memcpy(ctx->band_buf + rel_y * pic->row_stride + x * 4U, src, bytes);
}

static rot_status feed_jxl_input(JxlDecoder *dec, FILE *fp, uint8_t **inbuf, size_t *cap, size_t *avail, bool *eof) {
    size_t rem = JxlDecoderReleaseInput(dec);
    if (rem > 0U) {
        memmove(*inbuf, *inbuf + (*avail - rem), rem);
    }
    if (rem == *cap) {
        if (*cap >= PICTURE_IO_MAX_BYTES) {
            return ROT_ERR_IO;
        }
        size_t next_cap = (*cap <= PICTURE_IO_MAX_BYTES / 2U) ? (*cap * 2U) : PICTURE_IO_MAX_BYTES;
        uint8_t *grown = realloc(*inbuf, next_cap);
        if (grown == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        *inbuf = grown;
        *cap = next_cap;
    }
    size_t got = fread(*inbuf + rem, 1U, *cap - rem, fp);
    if (ferror(fp)) {
        return ROT_ERR_IO;
    }
    *avail = rem + got;
    if (got == 0U) {
        if (*eof) {
            return ROT_ERR_IO;
        }
        *eof = true;
        if (rem > 0U && JxlDecoderSetInput(dec, *inbuf, rem) != JXL_DEC_SUCCESS) {
            return ROT_ERR_IO;
        }
        JxlDecoderCloseInput(dec);
        return ROT_OK;
    }
    return (JxlDecoderSetInput(dec, *inbuf, *avail) == JXL_DEC_SUCCESS) ? ROT_OK : ROT_ERR_IO;
}

static rot_status decode_jxl_file(FILE *fp, rot_picture *pic) {
    size_t inbuf_cap = PICTURE_IO_CHUNK_BYTES;
    uint8_t *inbuf = malloc(inbuf_cap);
    if (inbuf == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    JxlMemoryManager mm = {
        .opaque = NULL,
        .alloc = rot_writer_jxl_alloc,
        .free = rot_writer_jxl_free,
    };
    JxlDecoder *dec = JxlDecoderCreate(&mm);
    if (dec == NULL) {
        free(inbuf);
        return ROT_ERR_NO_MEMORY;
    }

    jxl_read_ctx ctx = {.pic = pic, .status = ROT_OK};
    rot_status st = ROT_ERR_IO;
    if (JxlDecoderSetUnpremultiplyAlpha(dec, JXL_TRUE) != JXL_DEC_SUCCESS ||
        JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS) {
        goto done;
    }

    JxlPixelFormat fmt = {
        .num_channels = 4U,
        .data_type = JXL_TYPE_UINT8,
        .endianness = JXL_NATIVE_ENDIAN,
        .align = 0U,
    };
    size_t avail = 0;
    bool eof = false;
    bool got_image = false;

    for (;;) {
        JxlDecoderStatus dst = JxlDecoderProcessInput(dec);
        if (dst == JXL_DEC_NEED_MORE_INPUT) {
            st = feed_jxl_input(dec, fp, &inbuf, &inbuf_cap, &avail, &eof);
            if (st != ROT_OK) {
                break;
            }
        } else if (dst == JXL_DEC_BASIC_INFO) {
            JxlBasicInfo info;
            if (JxlDecoderGetBasicInfo(dec, &info) != JXL_DEC_SUCCESS) {
                st = ROT_ERR_IO;
                break;
            }
            ctx.check_alpha = info.alpha_bits > 0U;
            st = picture_alloc_storage(pic, info.xsize, info.ysize);
            if (st == ROT_OK && pic->pixels == NULL) {
                st = jxl_band_init(&ctx);
            }
            if (st != ROT_OK) {
                break;
            }
        } else if (dst == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            if (JxlDecoderSetImageOutCallback(dec, &fmt, jxl_image_out_cb, &ctx) != JXL_DEC_SUCCESS) {
                st = ROT_ERR_IO;
                break;
            }
        } else if (dst == JXL_DEC_FULL_IMAGE) {
            got_image = true;
            rot_status flush_st =
                ctx.failed ? ((ctx.status != ROT_OK) ? ctx.status : ROT_ERR_IO) : jxl_band_flush(&ctx);
            st = flush_st;
            break;
        } else if (dst == JXL_DEC_SUCCESS) {
            st = (got_image && !ctx.failed) ? ROT_OK : ((ctx.status != ROT_OK) ? ctx.status : ROT_ERR_IO);
            break;
        } else {
            st = (ctx.status != ROT_OK) ? ctx.status : ROT_ERR_IO;
            break;
        }
    }

done:
    free(ctx.band_buf);
    free(ctx.band_touched);
    JxlDecoderDestroy(dec);
    free(inbuf);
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
    JxlSignature jxl_sig = is_png ? JXL_SIG_INVALID : JxlSignatureCheck(sig, sig_len);
    bool is_jxl = (jxl_sig == JXL_SIG_CODESTREAM || jxl_sig == JXL_SIG_CONTAINER);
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
