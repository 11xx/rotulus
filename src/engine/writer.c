#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include "engine/writer.h"
#include "engine/jxl_encode.h"
#include "engine/png_encode.h"
#include "engine/writer_internal.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    JXL_MM_MMAP_THRESHOLD = 256 * 1024,
    JXL_MM_HDR_BYTES = 64,
    AUTO_JXL_SMALL_PIXELS = 512 * 1024,
    AUTO_JXL_MAX_PIXELS = 32 * 1024 * 1024,
    AUTO_JXL_UNSEEN_WIDTH = 960,
};

typedef struct jxl_alloc_hdr {
    size_t total;
    bool is_mmap;
} jxl_alloc_hdr;
static_assert(sizeof(jxl_alloc_hdr) <= JXL_MM_HDR_BYTES, "jxl_alloc_hdr fits in 64-byte header prefix");

rot_status rot_writer_status_from_errno(int err) {
    if (err == ENOSPC || err == EDQUOT || err == EFBIG) {
        return ROT_ERR_NO_SPACE;
    }
    return ROT_ERR_IO;
}

static mode_t current_file_mode(void) {
    mode_t mask = 0022;
    FILE *fp = fopen("/proc/self/status", "r");
    if (fp != NULL) {
        char line[128];
        while (fgets(line, sizeof line, fp) != NULL) {
            if (strncmp(line, "Umask:", 6U) == 0) {
                char *end = NULL;
                unsigned long val = strtoul(line + 6, &end, 8);
                if (end != line + 6 && val <= 0777UL) {
                    mask = (mode_t)val;
                }
                break;
            }
        }
        fclose(fp);
    }
    return (mode_t)(0666 & ~mask);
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

/* Pages that JPEG XL is chosen for when the caller leaves it open. */
static bool suits_jxl(const rot_row_source *source) {
    const uint64_t pixels = (uint64_t)source->width * source->height;
    return pixels <= AUTO_JXL_SMALL_PIXELS ||
           (pixels <= AUTO_JXL_MAX_PIXELS && (!source->has_unseen || source->width <= AUTO_JXL_UNSEEN_WIDTH));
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
    return suits_jxl(source) ? ROT_FMT_JXL : ROT_FMT_PNG;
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
        int err = errno;
        free(tmpl);
        return rot_writer_status_from_errno(err);
    }
    (void)fchmod(fd, current_file_mode());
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

void *rot_writer_jxl_alloc(void *opaque, size_t size) {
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

void rot_writer_jxl_free(void *opaque, void *address) {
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
    st = rot_jxl_encode(fp, &(rot_jxl_job){.source = source, .cancelled = cancelled, .cancel_ctx = cancel_ctx});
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
