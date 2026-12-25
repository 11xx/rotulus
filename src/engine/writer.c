#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "engine/writer.h"
#include "engine/writer_internal.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jxl/encode.h>
#include <jxl/memory_manager.h>
#include <jxl/thread_parallel_runner.h>
#include <png.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

enum {
    PNG_BAND_TARGET_BYTES = 1024 * 1024,
    PNG_COMPRESSION_LEVEL = 3,
    JXL_OUT_BYTES = 64 * 1024,
    JXL_MM_MMAP_THRESHOLD = 256 * 1024,
    JXL_MM_HDR_BYTES = 64,
    JXL_LEVEL5_MAX_DIM = 262144,
    JXL_LEVEL5_MAX_PIXELS = 268435456,
};

typedef struct jxl_alloc_hdr {
    size_t total;
    bool is_mmap;
} jxl_alloc_hdr;
static_assert(sizeof(jxl_alloc_hdr) <= JXL_MM_HDR_BYTES, "jxl_alloc_hdr fits in 64-byte aligned prefix");

typedef struct jxl_profile {
    uint64_t max_raw_bytes;
    uint32_t max_width; /* 0 matches any width */
    bool allow_alpha;
    int effort;
    int buffering;
    int output_mode;
    int group_size;
    uint32_t max_threads; /* further capped to max(1, online_cpus / 2) */
} jxl_profile;

/* Measured against a 60 MiB encoder RSS cap (single frame, patches off, 128x128 groups, mmap >= 256 KiB). */
static const jxl_profile jxl_profiles[] = {
    {
        .max_raw_bytes = 2ULL * 1024U * 1024U,
        .max_width = 0U,
        .allow_alpha = true,
        .effort = 7,
        .buffering = 2,
        .output_mode = 1,
        .group_size = 0,
        .max_threads = 4U,
    },
    {
        .max_raw_bytes = 128ULL * 1024U * 1024U,
        .max_width = 0U,
        .allow_alpha = false,
        .effort = 5,
        .buffering = 2,
        .output_mode = 1,
        .group_size = 0,
        .max_threads = 4U,
    },
    {
        .max_raw_bytes = 128ULL * 1024U * 1024U,
        .max_width = 960U,
        .allow_alpha = true,
        .effort = 5,
        .buffering = 2,
        .output_mode = 1,
        .group_size = 0,
        .max_threads = 1U,
    },
    {
        .max_raw_bytes = UINT64_MAX,
        .max_width = 0U,
        .allow_alpha = true,
        .effort = 1,
        .buffering = 2,
        .output_mode = 1,
        .group_size = 0,
        .max_threads = 2U,
    },
};

typedef struct png_write_ctx {
    const rot_row_source *source;
    uint32_t y0;
    uint32_t height;
    bool composite_white;
    uint8_t *rgba_band;
    uint8_t *rgb_row;
    rot_status status;
} png_write_ctx;

typedef struct jxl_out_ctx {
    FILE *fp;
    uint8_t *buf;
    size_t cap;
    bool failed;
} jxl_out_ctx;

typedef struct jxl_chunk_ctx {
    const rot_row_source *source;
    uint8_t *rgba_band;
    uint32_t band_rows;
    rot_status status;
    pthread_mutex_t mu;
} jxl_chunk_ctx;

static void png_silent_error(png_structp png, png_const_charp msg) {
    (void)msg;
    png_longjmp(png, 1);
}

static void png_silent_warning(png_structp png, png_const_charp msg) {
    (void)png;
    (void)msg;
}

static bool has_suffix_ci(const char *path, const char *suffix) {
    size_t len = strlen(path);
    size_t slen = strlen(suffix);
    if (len <= slen) {
        return false;
    }
    const char *tail = path + (len - slen);
    for (size_t i = 0; i < slen; ++i) {
        if (tolower((unsigned char)tail[i]) != tolower((unsigned char)suffix[i])) {
            return false;
        }
    }
    return true;
}

static const jxl_profile *select_jxl_profile(const rot_row_source *source) {
    uint64_t raw_bytes = (uint64_t)source->width * (uint64_t)source->height * 4U;
    size_t n = sizeof jxl_profiles / sizeof *jxl_profiles;
    for (size_t i = 0; i < n; ++i) {
        bool width_ok = (jxl_profiles[i].max_width == 0U || source->width <= jxl_profiles[i].max_width);
        bool alpha_ok = (!source->has_unseen || jxl_profiles[i].allow_alpha);
        if (raw_bytes <= jxl_profiles[i].max_raw_bytes && width_ok && alpha_ok) {
            return &jxl_profiles[i];
        }
    }
    return &jxl_profiles[n - 1U];
}

rot_image_format rot_picture_format(const char *path, rot_image_format format, const rot_row_source *source) {
    if (path != NULL && strcmp(path, "-") == 0) {
        return ROT_FMT_PNG;
    }
    if (format == ROT_FMT_PNG || format == ROT_FMT_JXL) {
        return format;
    }
    if (path != NULL) {
        if (has_suffix_ci(path, ".png")) {
            return ROT_FMT_PNG;
        }
        if (has_suffix_ci(path, ".jxl")) {
            return ROT_FMT_JXL;
        }
    }
    if (source == NULL || source->width == 0U || source->height == 0U) {
        return ROT_FMT_PNG;
    }
    return (select_jxl_profile(source)->effort >= 5) ? ROT_FMT_JXL : ROT_FMT_PNG;
}

static rot_status resolve_format(const char *path, rot_image_format requested, const rot_row_source *source,
                                 rot_image_format *out) {
    if (requested != ROT_FMT_AUTO && requested != ROT_FMT_PNG && requested != ROT_FMT_JXL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (strcmp(path, "-") == 0 && requested == ROT_FMT_JXL) {
        return ROT_ERR_UNSUPPORTED;
    }
    *out = rot_picture_format(path, requested, source);
    return ROT_OK;
}

static rot_status create_temp_file(const char *final_path, char **out_tmp_path, FILE **out_fp) {
    const char *slash = strrchr(final_path, '/');
    size_t dir_len = 0;
    const char *dir = ".";
    if (slash == final_path) {
        dir = "/";
        dir_len = 1U;
    } else if (slash != NULL) {
        dir = final_path;
        dir_len = (size_t)(slash - final_path);
    } else {
        dir_len = 1U;
    }

    const char *stem = (dir_len == 1U && dir[0] == '/') ? ".rotulus-XXXXXX" : "/.rotulus-XXXXXX";
    size_t stem_len = strlen(stem);
    char *tmpl = malloc(dir_len + stem_len + 1U);
    if (tmpl == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    memcpy(tmpl, dir, dir_len);
    memcpy(tmpl + dir_len, stem, stem_len + 1U);

    int fd = mkstemp(tmpl);
    if (fd < 0) {
        free(tmpl);
        return ROT_ERR_IO;
    }
    FILE *fp = fdopen(fd, "w+b");
    if (fp == NULL) {
        close(fd);
        (void)unlink(tmpl);
        free(tmpl);
        return ROT_ERR_IO;
    }
    *out_tmp_path = tmpl;
    *out_fp = fp;
    return ROT_OK;
}

static void pack_rgb_row(const uint8_t *rgba, uint8_t *rgb, uint32_t width, bool composite_white) {
    if (!composite_white) {
        for (uint32_t x = 0; x < width; ++x) {
            rgb[(size_t)x * 3U + 0U] = rgba[(size_t)x * 4U + 0U];
            rgb[(size_t)x * 3U + 1U] = rgba[(size_t)x * 4U + 1U];
            rgb[(size_t)x * 3U + 2U] = rgba[(size_t)x * 4U + 2U];
        }
        return;
    }
    for (uint32_t x = 0; x < width; ++x) {
        uint8_t a = rgba[(size_t)x * 4U + 3U];
        if (a == 255U) {
            rgb[(size_t)x * 3U + 0U] = rgba[(size_t)x * 4U + 0U];
            rgb[(size_t)x * 3U + 1U] = rgba[(size_t)x * 4U + 1U];
            rgb[(size_t)x * 3U + 2U] = rgba[(size_t)x * 4U + 2U];
        } else if (a == 0U) {
            rgb[(size_t)x * 3U + 0U] = 255U;
            rgb[(size_t)x * 3U + 1U] = 255U;
            rgb[(size_t)x * 3U + 2U] = 255U;
        } else {
            uint32_t inv = 255U - (uint32_t)a;
            rgb[(size_t)x * 3U + 0U] = (uint8_t)(((uint32_t)rgba[(size_t)x * 4U + 0U] * a + 255U * inv + 127U) / 255U);
            rgb[(size_t)x * 3U + 1U] = (uint8_t)(((uint32_t)rgba[(size_t)x * 4U + 1U] * a + 255U * inv + 127U) / 255U);
            rgb[(size_t)x * 3U + 2U] = (uint8_t)(((uint32_t)rgba[(size_t)x * 4U + 2U] * a + 255U * inv + 127U) / 255U);
        }
    }
}

static uint32_t pick_band_rows(uint32_t width, uint32_t max_rows) {
    size_t row_bytes = (size_t)width * 4U;
    uint32_t rows = (row_bytes >= PNG_BAND_TARGET_BYTES) ? 1U : (uint32_t)(PNG_BAND_TARGET_BYTES / row_bytes);
    if (rows > 64U) {
        rows = 64U;
    }
    if (rows > max_rows) {
        rows = max_rows;
    }
    return (rows == 0U) ? 1U : rows;
}

static rot_status write_png_rows(png_structp png, png_infop info, FILE *fp, png_write_ctx *ctx, uint32_t band_rows) {
    const rot_row_source *src = ctx->source;
    bool write_rgba = src->has_unseen && !ctx->composite_white;
    size_t rgba_stride = (size_t)src->width * 4U;

    if (setjmp(png_jmpbuf(png))) {
        return (ctx->status != ROT_OK) ? ctx->status : ROT_ERR_IO;
    }

    png_init_io(png, fp);
    png_set_compression_level(png, PNG_COMPRESSION_LEVEL);
    png_set_filter(png, PNG_FILTER_TYPE_BASE, PNG_FILTER_SUB);
    png_set_IHDR(png, info, src->width, ctx->height, 8, write_rgba ? PNG_COLOR_TYPE_RGBA : PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);

    uint32_t done = 0;
    while (done < ctx->height) {
        uint32_t n = (ctx->height - done < band_rows) ? (ctx->height - done) : band_rows;
        rot_status st = src->read(src->context, ctx->y0 + done, n, ctx->rgba_band, rgba_stride);
        if (st != ROT_OK) {
            ctx->status = st;
            return st;
        }
        for (uint32_t i = 0; i < n; ++i) {
            uint8_t *row_rgba = ctx->rgba_band + (size_t)i * rgba_stride;
            if (write_rgba) {
                png_write_row(png, row_rgba);
            } else {
                pack_rgb_row(row_rgba, ctx->rgb_row, src->width, ctx->composite_white && src->has_unseen);
                png_write_row(png, ctx->rgb_row);
            }
        }
        done += n;
    }
    png_write_end(png, NULL);
    return ROT_OK;
}

static rot_status write_png_to_stream(FILE *fp, const rot_row_source *source, uint32_t y0, uint32_t height,
                                      bool composite_white) {
    uint32_t band_rows = pick_band_rows(source->width, height);
    size_t rgba_stride = (size_t)source->width * 4U;
    bool write_rgba = source->has_unseen && !composite_white;

    png_write_ctx ctx = {
        .source = source,
        .y0 = y0,
        .height = height,
        .composite_white = composite_white,
        .rgba_band = malloc((size_t)band_rows * rgba_stride),
        .rgb_row = write_rgba ? NULL : malloc((size_t)source->width * 3U),
        .status = ROT_OK,
    };
    if (ctx.rgba_band == NULL || (!write_rgba && ctx.rgb_row == NULL)) {
        free(ctx.rgba_band);
        free(ctx.rgb_row);
        return ROT_ERR_NO_MEMORY;
    }

    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, png_silent_error, png_silent_warning);
    if (png == NULL) {
        free(ctx.rgba_band);
        free(ctx.rgb_row);
        return ROT_ERR_NO_MEMORY;
    }
    png_infop info = png_create_info_struct(png);
    if (info == NULL) {
        png_destroy_write_struct(&png, NULL);
        free(ctx.rgba_band);
        free(ctx.rgb_row);
        return ROT_ERR_NO_MEMORY;
    }

    rot_status st = write_png_rows(png, info, fp, &ctx, band_rows);
    png_destroy_write_struct(&png, &info);
    free(ctx.rgba_band);
    free(ctx.rgb_row);
    return st;
}

rot_status rot_writer_png_band(const char *path, const rot_row_source *source, uint32_t y0, uint32_t height,
                               bool composite_white) {
    if (path == NULL || path[0] == '\0' || source == NULL || source->read == NULL || source->width == 0U ||
        height == 0U || y0 > source->height || height > source->height - y0) {
        return ROT_ERR_INVALID_ARG;
    }
    if (source->width > UINT32_MAX / 4U) {
        return ROT_ERR_OVERFLOW;
    }

    if (strcmp(path, "-") == 0) {
        (void)fflush(stdout);
        int dup_fd = dup(STDOUT_FILENO);
        if (dup_fd < 0) {
            return ROT_ERR_IO;
        }
        FILE *fp = fdopen(dup_fd, "wb");
        if (fp == NULL) {
            close(dup_fd);
            return ROT_ERR_IO;
        }
        rot_status st = write_png_to_stream(fp, source, y0, height, composite_white);
        if (fclose(fp) != 0 && st == ROT_OK) {
            st = ROT_ERR_IO;
        }
        return st;
    }

    char *tmp_path = NULL;
    FILE *fp = NULL;
    rot_status st = create_temp_file(path, &tmp_path, &fp);
    if (st != ROT_OK) {
        return st;
    }
    st = write_png_to_stream(fp, source, y0, height, composite_white);
    if (fclose(fp) != 0 && st == ROT_OK) {
        st = ROT_ERR_IO;
    }
    if (st != ROT_OK || rename(tmp_path, path) != 0) {
        (void)unlink(tmp_path);
        free(tmp_path);
        return (st != ROT_OK) ? st : ROT_ERR_IO;
    }
    free(tmp_path);
    return ROT_OK;
}

static uint32_t resolve_jxl_threads(uint32_t profile_threads) {
    if (profile_threads <= 1U) {
        return 1U;
    }
    long nproc = sysconf(_SC_NPROCESSORS_ONLN);
    uint32_t half = (nproc >= 2L) ? (uint32_t)(nproc / 2L) : 1U;
    return (profile_threads < half) ? profile_threads : half;
}

static void *jxl_mm_alloc(void *opaque, size_t size) {
    (void)opaque;
    if (size == 0U) {
        size = 1U;
    }
    if (size > SIZE_MAX - JXL_MM_HDR_BYTES) {
        return NULL;
    }
    size_t total = size + JXL_MM_HDR_BYTES;
    if (size >= JXL_MM_MMAP_THRESHOLD) {
        void *p = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            return NULL;
        }
        jxl_alloc_hdr hdr = {.total = total, .is_mmap = true};
        memcpy(p, &hdr, sizeof hdr);
        return (uint8_t *)p + JXL_MM_HDR_BYTES;
    }
    void *p = malloc(total);
    if (p == NULL) {
        return NULL;
    }
    jxl_alloc_hdr hdr = {.total = total, .is_mmap = false};
    memcpy(p, &hdr, sizeof hdr);
    return (uint8_t *)p + JXL_MM_HDR_BYTES;
}

static void jxl_mm_free(void *opaque, void *address) {
    (void)opaque;
    if (address == NULL) {
        return;
    }
    uint8_t *base = (uint8_t *)address - JXL_MM_HDR_BYTES;
    jxl_alloc_hdr hdr = {0};
    memcpy(&hdr, base, sizeof hdr);
    if (hdr.is_mmap) {
        (void)munmap(base, hdr.total);
    } else {
        free(base);
    }
}

static JxlMemoryManager jxl_memory_manager(void) {
    return (JxlMemoryManager){
        .opaque = NULL,
        .alloc = jxl_mm_alloc,
        .free = jxl_mm_free,
    };
}

static void *jxl_out_get_buffer(void *opaque, size_t *size) {
    jxl_out_ctx *o = opaque;
    if (o->failed) {
        *size = 0;
        return NULL;
    }
    size_t want = JXL_OUT_BYTES;
    if (want > o->cap) {
        uint8_t *grown = realloc(o->buf, want);
        if (grown == NULL) {
            o->failed = true;
            *size = 0;
            return NULL;
        }
        o->buf = grown;
        o->cap = want;
    }
    *size = want;
    return o->buf;
}

static void jxl_out_release_buffer(void *opaque, size_t written) {
    jxl_out_ctx *o = opaque;
    if (written > 0U && !o->failed) {
        if (fwrite(o->buf, 1U, written, o->fp) != written) {
            o->failed = true;
        }
    }
}

static void jxl_out_seek(void *opaque, uint64_t pos) {
    jxl_out_ctx *o = opaque;
    if (!o->failed && fseeko(o->fp, (off_t)pos, SEEK_SET) != 0) {
        o->failed = true;
    }
}

static void jxl_out_set_finalized(void *opaque, uint64_t pos) {
    (void)opaque;
    (void)pos;
}

static void jxl_chunk_pixel_format(void *opaque, JxlPixelFormat *fmt) {
    const jxl_chunk_ctx *ctx = opaque;
    fmt->num_channels = ctx->source->has_unseen ? 4U : 3U;
    fmt->data_type = JXL_TYPE_UINT8;
    fmt->endianness = JXL_NATIVE_ENDIAN;
    fmt->align = 0U;
}

static const void *jxl_chunk_get_color(void *opaque, size_t xpos, size_t ypos, size_t xsize, size_t ysize,
                                       size_t *row_offset) {
    jxl_chunk_ctx *ctx = opaque;
    const rot_row_source *src = ctx->source;
    uint32_t ch = src->has_unseen ? 4U : 3U;
    if (xsize > SIZE_MAX / ch) {
        pthread_mutex_lock(&ctx->mu);
        if (ctx->status == ROT_OK) {
            ctx->status = ROT_ERR_OVERFLOW;
        }
        pthread_mutex_unlock(&ctx->mu);
        return NULL;
    }
    size_t dst_stride = xsize * ch;
    if (ysize > 0U && dst_stride > SIZE_MAX / ysize) {
        pthread_mutex_lock(&ctx->mu);
        if (ctx->status == ROT_OK) {
            ctx->status = ROT_ERR_OVERFLOW;
        }
        pthread_mutex_unlock(&ctx->mu);
        return NULL;
    }
    uint8_t *buf = jxl_mm_alloc(NULL, dst_stride * ysize);
    if (buf == NULL) {
        pthread_mutex_lock(&ctx->mu);
        if (ctx->status == ROT_OK) {
            ctx->status = ROT_ERR_NO_MEMORY;
        }
        pthread_mutex_unlock(&ctx->mu);
        return NULL;
    }

    size_t src_stride = (size_t)src->width * 4U;
    pthread_mutex_lock(&ctx->mu);
    if (ctx->status != ROT_OK) {
        pthread_mutex_unlock(&ctx->mu);
        jxl_mm_free(NULL, buf);
        return NULL;
    }
    size_t done = 0;
    while (done < ysize) {
        uint32_t n = (ysize - done < ctx->band_rows) ? (uint32_t)(ysize - done) : ctx->band_rows;
        rot_status st = src->read(src->context, (uint32_t)(ypos + done), n, ctx->rgba_band, src_stride);
        if (st != ROT_OK) {
            ctx->status = st;
            pthread_mutex_unlock(&ctx->mu);
            jxl_mm_free(NULL, buf);
            return NULL;
        }
        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t *s = ctx->rgba_band + (size_t)i * src_stride + xpos * 4U;
            uint8_t *d = buf + (done + i) * dst_stride;
            if (src->has_unseen) {
                memcpy(d, s, xsize * 4U);
            } else {
                pack_rgb_row(s, d, (uint32_t)xsize, false);
            }
        }
        done += n;
    }
    pthread_mutex_unlock(&ctx->mu);
    *row_offset = dst_stride;
    return buf;
}

static void jxl_chunk_release(void *opaque, const void *buf) {
    (void)opaque;
    jxl_mm_free(NULL, (void *)(uintptr_t)buf);
}

static rot_status configure_jxl_encoder(JxlEncoder *enc, const rot_row_source *source, const jxl_profile *prof,
                                        JxlEncoderFrameSettings **out_fs) {
    uint64_t pixels = (uint64_t)source->width * (uint64_t)source->height;
    if (source->width > JXL_LEVEL5_MAX_DIM || source->height > JXL_LEVEL5_MAX_DIM || pixels > JXL_LEVEL5_MAX_PIXELS) {
        if (JxlEncoderSetCodestreamLevel(enc, 10) != JXL_ENC_SUCCESS) {
            return ROT_ERR_UNSUPPORTED;
        }
    }

    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = source->width;
    info.ysize = source->height;
    info.bits_per_sample = 8;
    info.uses_original_profile = JXL_TRUE;
    info.num_color_channels = 3;
    info.num_extra_channels = source->has_unseen ? 1 : 0;
    info.alpha_bits = source->has_unseen ? 8 : 0;
    if (JxlEncoderSetBasicInfo(enc, &info) != JXL_ENC_SUCCESS) {
        return ROT_ERR_IO;
    }

    JxlColorEncoding ce;
    JxlColorEncodingSetToSRGB(&ce, JXL_FALSE);
    if (JxlEncoderSetColorEncoding(enc, &ce) != JXL_ENC_SUCCESS) {
        return ROT_ERR_IO;
    }

    JxlEncoderFrameSettings *fs = JxlEncoderFrameSettingsCreate(enc, NULL);
    if (fs == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    if (JxlEncoderSetFrameLossless(fs, JXL_TRUE) != JXL_ENC_SUCCESS ||
        JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_EFFORT, prof->effort) != JXL_ENC_SUCCESS ||
        JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_BUFFERING, prof->buffering) != JXL_ENC_SUCCESS ||
        JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_OUTPUT_MODE, prof->output_mode) != JXL_ENC_SUCCESS ||
        JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_MODULAR_GROUP_SIZE, prof->group_size) !=
            JXL_ENC_SUCCESS ||
        JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_PATCHES, 0) != JXL_ENC_SUCCESS) {
        return ROT_ERR_IO;
    }
    *out_fs = fs;
    return ROT_OK;
}

static rot_status encode_jxl_to_stream(FILE *fp, const rot_row_source *source) {
    const jxl_profile *prof = select_jxl_profile(source);
    uint32_t threads = resolve_jxl_threads(prof->max_threads);
    uint32_t band_rows = pick_band_rows(source->width, source->height);
    if (band_rows > 16U) {
        band_rows = 16U;
    }
    uint8_t *rgba_band = malloc((size_t)band_rows * (size_t)source->width * 4U);
    if (rgba_band == NULL) {
        return ROT_ERR_NO_MEMORY;
    }

    JxlMemoryManager mm = jxl_memory_manager();
    JxlEncoder *enc = JxlEncoderCreate(&mm);
    if (enc == NULL) {
        free(rgba_band);
        return ROT_ERR_NO_MEMORY;
    }

    void *runner = NULL;
    jxl_out_ctx out_ctx = {.fp = fp};
    jxl_chunk_ctx chunk_ctx = {
        .source = source,
        .rgba_band = rgba_band,
        .band_rows = band_rows,
        .status = ROT_OK,
        .mu = PTHREAD_MUTEX_INITIALIZER,
    };
    rot_status st = ROT_OK;
    if (threads > 1U) {
        runner = JxlThreadParallelRunnerCreate(&mm, threads);
        if (runner == NULL) {
            st = ROT_ERR_NO_MEMORY;
            goto cleanup;
        }
        if (JxlEncoderSetParallelRunner(enc, JxlThreadParallelRunner, runner) != JXL_ENC_SUCCESS) {
            st = ROT_ERR_IO;
            goto cleanup;
        }
    }

    struct JxlEncoderOutputProcessor proc = {
        .opaque = &out_ctx,
        .get_buffer = jxl_out_get_buffer,
        .release_buffer = jxl_out_release_buffer,
        .seek = jxl_out_seek,
        .set_finalized_position = jxl_out_set_finalized,
    };
    JxlEncoderFrameSettings *fs = NULL;
    if (JxlEncoderSetOutputProcessor(enc, proc) != JXL_ENC_SUCCESS) {
        st = ROT_ERR_IO;
        goto cleanup;
    }
    st = configure_jxl_encoder(enc, source, prof, &fs);
    if (st != ROT_OK) {
        goto cleanup;
    }

    struct JxlChunkedFrameInputSource input = {
        .opaque = &chunk_ctx,
        .get_color_channels_pixel_format = jxl_chunk_pixel_format,
        .get_color_channel_data_at = jxl_chunk_get_color,
        .release_buffer = jxl_chunk_release,
    };
    if (JxlEncoderAddChunkedFrame(fs, JXL_TRUE, input) != JXL_ENC_SUCCESS ||
        JxlEncoderFlushInput(enc) != JXL_ENC_SUCCESS || out_ctx.failed) {
        st = (chunk_ctx.status != ROT_OK) ? chunk_ctx.status : ROT_ERR_IO;
    }

cleanup:
    JxlEncoderDestroy(enc);
    if (runner != NULL) {
        JxlThreadParallelRunnerDestroy(runner);
    }
    pthread_mutex_destroy(&chunk_ctx.mu);
    free(out_ctx.buf);
    free(rgba_band);
    return st;
}

static rot_status write_jxl_atomic(const char *path, const rot_row_source *source) {
    char *tmp_path = NULL;
    FILE *fp = NULL;
    rot_status st = create_temp_file(path, &tmp_path, &fp);
    if (st != ROT_OK) {
        return st;
    }
    st = encode_jxl_to_stream(fp, source);
    if (fclose(fp) != 0 && st == ROT_OK) {
        st = ROT_ERR_IO;
    }
    if (st != ROT_OK || rename(tmp_path, path) != 0) {
        (void)unlink(tmp_path);
        free(tmp_path);
        return (st != ROT_OK) ? st : ROT_ERR_IO;
    }
    free(tmp_path);
    return ROT_OK;
}

rot_status rot_picture_write(const char *path, rot_image_format format, const rot_row_source *source) {
    if (path == NULL || path[0] == '\0' || source == NULL || source->read == NULL || source->width == 0U ||
        source->height == 0U) {
        return ROT_ERR_INVALID_ARG;
    }
    if (source->width > UINT32_MAX / 4U) {
        return ROT_ERR_OVERFLOW;
    }

    rot_image_format resolved = ROT_FMT_PNG;
    rot_status st = resolve_format(path, format, source, &resolved);
    if (st != ROT_OK) {
        return st;
    }
    if (resolved == ROT_FMT_PNG) {
        return rot_writer_png_band(path, source, 0U, source->height, false);
    }
    return write_jxl_atomic(path, source);
}
