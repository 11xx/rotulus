#define _GNU_SOURCE

#include "engine/writer.h"
#include "engine/writer_internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pthread.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <titellus-convert.h>
#include <unistd.h>

enum {
    /* What titellus may take. By default it holds pages of up to 64 Mi pixels whole, and asking the system for so much
     * memory takes longer than the writing. */
    WRITER_MEMORY = 256 * 1024 * 1024,
    WIDE_PAGE = 32768, /* A thread holds hundreds of rows, so that wider pages get only one. */
    JXL_WIDEST = 65536, /* unless the caller asks for the format, since the memory grows with the width */
    JXL_GROUP = 256, /* pixels a side */
    JXL_MAX_SECTIONS = 65536, /* libjxl opens no file with more */
    JXL_MAX_SIDE = 1 << 30,
};

rot_status rot_writer_status_from_errno(int err) {
    if (err == ENOSPC || err == EDQUOT || err == EFBIG) {
        return ROT_ERR_NO_SPACE;
    }
    return ROT_ERR_IO;
}

/* mkostemp with the mode of an ordinary file. The umask is left to the kernel, because it cannot be read reliably. */
static int create_unique_file(char *path) {
    static const char letters[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    char *tail = path + strlen(path) - 6;
    for (int tries = 0; tries < 100; ++tries) {
        uint8_t noise[6];
        if (getrandom(noise, sizeof noise, 0) != (ssize_t)sizeof noise) {
            return -1;
        }
        for (size_t i = 0; i < sizeof noise; ++i) {
            tail[i] = letters[noise[i] % (sizeof letters - 1U)];
        }
        int fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
        if (fd >= 0 || errno != EEXIST) {
            return fd;
        }
    }
    return -1;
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

static uint64_t jxl_group_count(uint32_t width, uint32_t height, uint32_t side) {
    return ((uint64_t)width + side - 1U) / side * (((uint64_t)height + side - 1U) / side);
}

/* True if the format, and the readers in use, can hold a picture of this size. */
static bool fits_jxl(uint32_t width, uint32_t height) {
    return width <= JXL_MAX_SIDE && height <= JXL_MAX_SIDE &&
           jxl_group_count(width, height, JXL_GROUP) + jxl_group_count(width, height, JXL_GROUP * 8U) + 2U <=
               JXL_MAX_SECTIONS;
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
    return source->width <= JXL_WIDEST && fits_jxl(source->width, source->height) ? ROT_FMT_JXL : ROT_FMT_PNG;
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

    int fd = create_unique_file(tmpl);
    if (fd < 0) {
        int err = errno;
        free(tmpl);
        return rot_writer_status_from_errno(err);
    }
    FILE *fp = fdopen(fd, "w+b");
    if (fp == NULL) {
        int err = errno;
        close(fd);
        (void)unlink(tmpl);
        free(tmpl);
        return rot_writer_status_from_errno(err);
    }
    *out_tmp_path = tmpl;
    *out_fp = fp;
    return ROT_OK;
}

static rot_status commit_temp_file(FILE *fp, char *tmp_path, const char *final_path, rot_status st,
                                   rot_cancel_fn cancelled, void *cancel_ctx) {
    if (fclose(fp) != 0 && st == ROT_OK) {
        st = rot_writer_status_from_errno(errno);
    }
    if (st == ROT_OK && cancelled != NULL && cancelled(cancel_ctx)) {
        st = ROT_ERR_CANCELLED;
    }
    if (st != ROT_OK || rename(tmp_path, final_path) != 0) {
        int err = errno;
        (void)unlink(tmp_path);
        free(tmp_path);
        return (st != ROT_OK) ? st : rot_writer_status_from_errno(err);
    }
    free(tmp_path);
    return ROT_OK;
}

/* Rows of a picture on their way to titellus, and what it makes of them on its way to a file. */
typedef struct titellus_job {
    const rot_row_source *source;
    uint32_t y0;
    uint32_t height;
    bool composite_white; /* blend alpha over white instead of storing it */
    uint32_t threads; /* 0 for as many as help */
    FILE *fp;
    /* titellus reads and writes in different threads at the same time, so each has a status of its own. */
    rot_status read, written;
    rot_cancel_fn cancelled;
    void *cancel_ctx;
    pthread_mutex_t asking; /* titellus asks from any of its threads, the caller answers one at a time */
} titellus_job;

static bool ask_cancelled(void *context) {
    titellus_job *job = context;
    pthread_mutex_lock(&job->asking);
    const bool cancelled = job->cancelled(job->cancel_ctx);
    pthread_mutex_unlock(&job->asking);
    return cancelled;
}

static void blend_over_white(uint8_t *rgba, size_t pixels) {
    for (size_t x = 0; x < pixels; ++x) {
        const uint32_t a = rgba[x * 4U + 3U];
        for (size_t c = 0; c < 3U; ++c) {
            rgba[x * 4U + c] = (uint8_t)((rgba[x * 4U + c] * a + 255U * (255U - a) + 127U) / 255U);
        }
    }
}

static bool give_rows(void *context, uint32_t y, uint32_t rows, uint8_t *pixels, size_t stride) {
    titellus_job *job = context;
    job->read = job->source->read(job->source->context, job->y0 + y, rows, pixels, stride);
    for (uint32_t i = 0; job->read == ROT_OK && job->composite_white && i < rows; ++i) {
        blend_over_white(pixels + i * stride, job->source->width);
    }
    return job->read == ROT_OK;
}

static bool take_bytes(void *context, const uint8_t *data, size_t size) {
    titellus_job *job = context;
    if (fwrite(data, 1U, size, job->fp) != size) {
        job->written = rot_writer_status_from_errno(errno);
    }
    return job->written == ROT_OK;
}

typedef titellus_status (*titellus_writer)(const titellus_rows *rows, const titellus_options *options,
                                           const titellus_sink *sink);

static rot_status write_with_titellus(titellus_job *job, titellus_writer writer) {
    if (pthread_mutex_init(&job->asking, NULL) != 0) {
        return ROT_ERR_NO_MEMORY;
    }
    const titellus_rows rows = {
        .read = give_rows,
        .context = job,
        .width = job->source->width,
        .height = job->height,
        .layout = (job->source->has_unseen && !job->composite_white) ? TITELLUS_RGBA : TITELLUS_RGBX,
    };
    const titellus_options options = {
        .cancelled = job->cancelled != NULL ? ask_cancelled : NULL,
        .cancel_context = job,
        .memory = WRITER_MEMORY,
        .threads = job->threads,
    };
    const titellus_sink sink = {.write = take_bytes, .context = job};
    const titellus_status status = writer(&rows, &options, &sink);
    pthread_mutex_destroy(&job->asking);
    switch (status) {
    case TITELLUS_OK:
        return ROT_OK;
    case TITELLUS_CANCELLED:
        return ROT_ERR_CANCELLED;
    case TITELLUS_NO_MEMORY:
        return ROT_ERR_NO_MEMORY;
    case TITELLUS_TOO_LARGE:
        return ROT_ERR_OVERFLOW;
    case TITELLUS_SOURCE_FAILED:
        return job->read;
    case TITELLUS_SINK_FAILED:
        return job->written;
    default:
        return ROT_ERR_IO;
    }
}

rot_status rot_writer_png_band_cancel(const char *path, const rot_row_source *source, uint32_t y0, uint32_t height,
                                      bool composite_white, rot_cancel_fn cancelled, void *cancel_ctx) {
    if (path == NULL || path[0] == '\0' || source == NULL || source->read == NULL || source->width == 0U ||
        height == 0U || y0 > source->height || height > source->height - y0) {
        return ROT_ERR_INVALID_ARG;
    }
    if (source->width > UINT32_MAX / 4U) {
        return ROT_ERR_OVERFLOW;
    }
    if (cancelled != NULL && cancelled(cancel_ctx)) {
        return ROT_ERR_CANCELLED;
    }

    titellus_job job = {
        .source = source,
        .y0 = y0,
        .height = height,
        .composite_white = composite_white && source->has_unseen,
        .cancelled = cancelled,
        .cancel_ctx = cancel_ctx,
    };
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
        job.fp = fp;
        rot_status st = write_with_titellus(&job, titellus_write_png);
        if (fclose(fp) != 0 && st == ROT_OK) {
            st = rot_writer_status_from_errno(errno);
        }
        return st;
    }

    char *tmp_path = NULL;
    FILE *fp = NULL;
    rot_status st = create_temp_file(path, &tmp_path, &fp);
    if (st != ROT_OK) {
        return st;
    }
    job.fp = fp;
    st = write_with_titellus(&job, titellus_write_png);
    return commit_temp_file(fp, tmp_path, path, st, cancelled, cancel_ctx);
}

rot_status rot_writer_png_band(const char *path, const rot_row_source *source, uint32_t y0, uint32_t height,
                               bool composite_white) {
    return rot_writer_png_band_cancel(path, source, y0, height, composite_white, NULL, NULL);
}

static rot_status write_jxl_atomic(const char *path, const rot_row_source *source, rot_cancel_fn cancelled,
                                   void *cancel_ctx) {
    if (cancelled != NULL && cancelled(cancel_ctx)) {
        return ROT_ERR_CANCELLED;
    }
    char *tmp_path = NULL;
    FILE *fp = NULL;
    rot_status st = create_temp_file(path, &tmp_path, &fp);
    if (st != ROT_OK) {
        return st;
    }
    titellus_job job = {
        .source = source,
        .height = source->height,
        .threads = source->width > WIDE_PAGE ? 1U : 0U,
        .fp = fp,
        .cancelled = cancelled,
        .cancel_ctx = cancel_ctx,
    };
    st = write_with_titellus(&job, titellus_write_rows);
    return commit_temp_file(fp, tmp_path, path, st, cancelled, cancel_ctx);
}

rot_status rot_picture_write_cancel(const char *path, rot_image_format format, const rot_row_source *source,
                                    rot_cancel_fn cancelled, void *cancel_ctx) {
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
        return rot_writer_png_band_cancel(path, source, 0U, source->height, false, cancelled, cancel_ctx);
    }
    return write_jxl_atomic(path, source, cancelled, cancel_ctx);
}

rot_status rot_picture_write(const char *path, rot_image_format format, const rot_row_source *source) {
    return rot_picture_write_cancel(path, format, source, NULL, NULL);
}
