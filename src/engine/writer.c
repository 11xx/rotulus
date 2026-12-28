#define _GNU_SOURCE

#include "engine/writer.h"
#include "engine/jxl_encode.h"
#include "engine/png_encode.h"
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
#include <titellus.h>
#include <unistd.h>

/* titellus makes much smaller files, but holds the whole page and more, above all for one with a very long side. Other
 * pages are written as they are read. */
enum {
    TITELLUS_MAX_PIXELS = 32 * 1024 * 1024,
    TITELLUS_MAX_SIDE = 65536,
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
    return rot_jxl_fits(source->width, source->height) ? ROT_FMT_JXL : ROT_FMT_PNG;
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

void rot_writer_pack_rgb(const uint8_t *rgba, uint8_t *rgb, size_t pixels) {
    /* The two spare bytes of every eight-byte store are overwritten by the next one. */
    for (; pixels > 2U; pixels -= 2U, rgba += 8, rgb += 6) {
        uint64_t v;
        memcpy(&v, rgba, sizeof v);
        v = (v & UINT64_C(0xFFFFFF)) | ((v >> 8U) & UINT64_C(0xFFFFFF000000));
        memcpy(rgb, &v, sizeof v);
    }
    for (; pixels > 0U; --pixels, rgba += 4, rgb += 3) {
        memmove(rgb, rgba, 3U);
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

    rot_png_job job = {
        .source = source,
        .y0 = y0,
        .height = height,
        .composite_white = composite_white,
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
        rot_status st = rot_png_encode(fp, &job);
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
    st = rot_png_encode(fp, &job);
    return commit_temp_file(fp, tmp_path, path, st, cancelled, cancel_ctx);
}

rot_status rot_writer_png_band(const char *path, const rot_row_source *source, uint32_t y0, uint32_t height,
                               bool composite_white) {
    return rot_writer_png_band_cancel(path, source, y0, height, composite_white, NULL, NULL);
}

typedef struct jxl_stream {
    const rot_row_source *source;
    FILE *fp;
    rot_status status; /* of the first call that failed */
    rot_cancel_fn cancelled;
    void *cancel_ctx;
    pthread_mutex_t asking; /* titellus asks from any of its threads, the caller answers one at a time */
} jxl_stream;

static bool ask_cancelled(void *context) {
    jxl_stream *stream = context;
    pthread_mutex_lock(&stream->asking);
    const bool cancelled = stream->cancelled(stream->cancel_ctx);
    pthread_mutex_unlock(&stream->asking);
    return cancelled;
}

static bool read_jxl_rows(void *context, uint32_t y, uint32_t rows, uint8_t *pixels, size_t stride) {
    jxl_stream *stream = context;
    stream->status = stream->source->read(stream->source->context, y, rows, pixels, stride);
    return stream->status == ROT_OK;
}

static bool write_jxl_bytes(void *context, const uint8_t *data, size_t size) {
    jxl_stream *stream = context;
    if (fwrite(data, 1U, size, stream->fp) != size) {
        stream->status = rot_writer_status_from_errno(errno);
    }
    return stream->status == ROT_OK;
}

static rot_status write_with_titellus(FILE *fp, const rot_row_source *source, rot_cancel_fn cancelled,
                                      void *cancel_ctx) {
    jxl_stream stream = {
        .source = source,
        .fp = fp,
        .cancelled = cancelled,
        .cancel_ctx = cancel_ctx,
        .asking = PTHREAD_MUTEX_INITIALIZER,
    };
    const titellus_rows rows = {
        .read = read_jxl_rows,
        .context = &stream,
        .width = source->width,
        .height = source->height,
        .layout = source->has_unseen ? TITELLUS_RGBA : TITELLUS_RGBX,
    };
    const titellus_options options = {
        .cancelled = cancelled != NULL ? ask_cancelled : NULL,
        .cancel_context = &stream,
    };
    const titellus_sink sink = {.write = write_jxl_bytes, .context = &stream};
    const titellus_status status = titellus_write_rows(&rows, &options, &sink);
    pthread_mutex_destroy(&stream.asking);
    switch (status) {
    case TITELLUS_OK:
        return ROT_OK;
    case TITELLUS_CANCELLED:
        return ROT_ERR_CANCELLED;
    case TITELLUS_NO_MEMORY:
        return ROT_ERR_NO_MEMORY;
    case TITELLUS_TOO_LARGE:
        return ROT_ERR_OVERFLOW;
    default:
        return (stream.status != ROT_OK) ? stream.status : ROT_ERR_IO;
    }
}

static bool suits_titellus(const rot_row_source *source) {
    return (uint64_t)source->width * source->height <= TITELLUS_MAX_PIXELS && source->width <= TITELLUS_MAX_SIDE &&
           source->height <= TITELLUS_MAX_SIDE;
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
    if (suits_titellus(source)) {
        st = write_with_titellus(fp, source, cancelled, cancel_ctx);
    } else {
        st = rot_jxl_encode(fp, &(rot_jxl_job){.source = source, .cancelled = cancelled, .cancel_ctx = cancel_ctx});
    }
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
