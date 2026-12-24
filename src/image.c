#define _POSIX_C_SOURCE 200809L

#include "rotulus/rotulus.h"

#include <errno.h>
#include <fcntl.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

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
    if (out == NULL || width == 0 || height == 0) {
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
    uint8_t *buf = calloc(1, total);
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

static void unpack_pixel(const uint8_t *p, rot_pixel_format fmt, uint8_t dst[4]) {
    switch (fmt) {
    case ROT_PIX_RGBA8888:
        dst[0] = p[0];
        dst[1] = p[1];
        dst[2] = p[2];
        dst[3] = p[3];
        return;
    case ROT_PIX_ARGB8888:
        /* Little-endian WL_SHM_FORMAT_ARGB8888 stores B, G, R, A in memory. */
        dst[0] = p[2];
        dst[1] = p[1];
        dst[2] = p[0];
        dst[3] = p[3];
        return;
    case ROT_PIX_XRGB8888:
        dst[0] = p[2];
        dst[1] = p[1];
        dst[2] = p[0];
        dst[3] = 255;
        return;
    case ROT_PIX_ABGR8888:
        dst[0] = p[0];
        dst[1] = p[1];
        dst[2] = p[2];
        dst[3] = p[3];
        return;
    case ROT_PIX_XBGR8888:
        dst[0] = p[0];
        dst[1] = p[1];
        dst[2] = p[2];
        dst[3] = 255;
        return;
    case ROT_PIX_RGB888:
        dst[0] = p[0];
        dst[1] = p[1];
        dst[2] = p[2];
        dst[3] = 255;
        return;
    case ROT_PIX_BGR888:
        dst[0] = p[2];
        dst[1] = p[1];
        dst[2] = p[0];
        dst[3] = 255;
        return;
    }
}

static void map_transform(uint32_t x, uint32_t y, uint32_t w, uint32_t h, int32_t transform, uint32_t *out_x,
                          uint32_t *out_y) {
    /* wl_output_transform values 0..7 map rotated/flipped buffers to upright. */
    switch (transform) {
    case 1: /* 90 */
        *out_x = y;
        *out_y = w - 1U - x;
        return;
    case 2: /* 180 */
        *out_x = w - 1U - x;
        *out_y = h - 1U - y;
        return;
    case 3: /* 270 */
        *out_x = h - 1U - y;
        *out_y = x;
        return;
    case 4: /* flipped */
        *out_x = w - 1U - x;
        *out_y = y;
        return;
    case 5: /* flipped 90 */
        *out_x = y;
        *out_y = x;
        return;
    case 6: /* flipped 180 */
        *out_x = x;
        *out_y = h - 1U - y;
        return;
    case 7: /* flipped 270 */
        *out_x = h - 1U - y;
        *out_y = w - 1U - x;
        return;
    default:
        *out_x = x;
        *out_y = y;
        return;
    }
}

rot_status rot_image_convert_buffer(const uint8_t *src, uint32_t src_width, uint32_t src_height, uint32_t src_stride,
                                    rot_pixel_format fmt, bool y_invert, int32_t wl_transform, rot_image *out) {
    if (src == NULL || out == NULL || src_width == 0 || src_height == 0) {
        return ROT_ERR_INVALID_ARG;
    }
    uint32_t bpp = (fmt == ROT_PIX_RGB888 || fmt == ROT_PIX_BGR888) ? 3U : 4U;
    if ((size_t)src_stride < (size_t)src_width * bpp) {
        return ROT_ERR_INVALID_ARG;
    }
    bool swap_axes = (wl_transform == 1 || wl_transform == 3 || wl_transform == 5 || wl_transform == 7);
    uint32_t dst_w = swap_axes ? src_height : src_width;
    uint32_t dst_h = swap_axes ? src_width : src_height;

    rot_image dst = {0};
    rot_status st = rot_image_alloc(dst_w, dst_h, &dst);
    if (st != ROT_OK) {
        return st;
    }
    for (uint32_t sy = 0; sy < src_height; ++sy) {
        uint32_t src_row = y_invert ? (src_height - 1U - sy) : sy;
        const uint8_t *row_ptr = src + (size_t)src_row * src_stride;
        for (uint32_t sx = 0; sx < src_width; ++sx) {
            uint32_t dx = 0;
            uint32_t dy = 0;
            map_transform(sx, sy, src_width, src_height, wl_transform, &dx, &dy);
            uint8_t *dp = dst.rgba + (size_t)dy * dst.stride + (size_t)dx * 4U;
            unpack_pixel(row_ptr + (size_t)sx * bpp, fmt, dp);
        }
    }
    *out = dst;
    return ROT_OK;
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

static rot_status write_png_stream(FILE *fp, const rot_image *img) {
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (png == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    png_infop info = png_create_info_struct(png);
    if (info == NULL) {
        png_destroy_write_struct(&png, NULL);
        return ROT_ERR_NO_MEMORY;
    }
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        return ROT_ERR_IO;
    }
    png_init_io(png, fp);
    png_set_compression_level(png, 3);
    png_set_IHDR(png, info, img->width, img->height, 8, PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    for (uint32_t y = 0; y < img->height; ++y) {
        png_bytep row = (png_bytep)(img->rgba + (size_t)y * img->stride);
        png_write_row(png, row);
    }
    png_write_end(png, NULL);
    png_destroy_write_struct(&png, &info);
    return ROT_OK;
}

rot_status rot_png_write(const char *path, const rot_image *img) {
    if (path == NULL || img == NULL || img->rgba == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        return ROT_ERR_IO;
    }
    rot_status st = write_png_stream(fp, img);
    if (fclose(fp) != 0 && st == ROT_OK) {
        st = ROT_ERR_IO;
    }
    return st;
}

rot_status rot_png_write_fd(int fd, const rot_image *img) {
    if (fd < 0 || img == NULL || img->rgba == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    int dup_fd = dup(fd);
    if (dup_fd < 0) {
        return ROT_ERR_IO;
    }
    FILE *fp = fdopen(dup_fd, "wb");
    if (fp == NULL) {
        close(dup_fd);
        return ROT_ERR_IO;
    }
    rot_status st = write_png_stream(fp, img);
    if (fclose(fp) != 0 && st == ROT_OK) {
        st = ROT_ERR_IO;
    }
    return st;
}

bool rot_cjxl_available(void) {
    const char *path_env = getenv("PATH");
    if (path_env == NULL) {
        return false;
    }
    char *copy = strdup(path_env);
    if (copy == NULL) {
        return false;
    }
    bool found = false;
    char *saveptr = NULL;
    for (char *dir = strtok_r(copy, ":", &saveptr); dir != NULL; dir = strtok_r(NULL, ":", &saveptr)) {
        char candidate[4096];
        int n = snprintf(candidate, sizeof candidate, "%s/cjxl", dir);
        if (n > 0 && (size_t)n < sizeof candidate && access(candidate, X_OK) == 0) {
            found = true;
            break;
        }
    }
    free(copy);
    return found;
}

static rot_status write_jxl(const char *path, const rot_image *img) {
    char dir_tmpl[4096];
    int n = snprintf(dir_tmpl, sizeof dir_tmpl, "%s.rotulus-XXXXXX", path);
    if (n <= 0 || (size_t)n >= sizeof dir_tmpl) {
        return ROT_ERR_INVALID_ARG;
    }
    if (mkdtemp(dir_tmpl) == NULL) {
        return ROT_ERR_IO;
    }
    char png_path[4096];
    int m = snprintf(png_path, sizeof png_path, "%s/frame.png", dir_tmpl);
    if (m <= 0 || (size_t)m >= sizeof png_path) {
        rmdir(dir_tmpl);
        return ROT_ERR_INVALID_ARG;
    }
    rot_status st = rot_png_write(png_path, img);
    if (st != ROT_OK) {
        unlink(png_path);
        rmdir(dir_tmpl);
        return st;
    }
    pid_t pid = fork();
    if (pid < 0) {
        unlink(png_path);
        rmdir(dir_tmpl);
        return ROT_ERR_IO;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execlp("cjxl", "cjxl", "--quiet", "-d", "0", "-e", "5", png_path, path, (char *)NULL);
        _exit(127);
    }
    int wstatus = 0;
    while (waitpid(pid, &wstatus, 0) < 0) {
        if (errno != EINTR) {
            unlink(png_path);
            rmdir(dir_tmpl);
            return ROT_ERR_IO;
        }
    }
    unlink(png_path);
    rmdir(dir_tmpl);
    if (!WIFEXITED(wstatus) || WEXITSTATUS(wstatus) != 0) {
        return ROT_ERR_IO;
    }
    return ROT_OK;
}

static bool ends_with(const char *s, const char *suffix) {
    size_t len = strlen(s);
    size_t n = strlen(suffix);
    return len > n && strcmp(s + len - n, suffix) == 0;
}

rot_image_format rot_image_resolve_format(rot_image_format fmt, const char *path) {
    if (path != NULL && strcmp(path, "-") == 0) {
        return ROT_FMT_PNG;
    }
    if (fmt != ROT_FMT_AUTO) {
        return fmt;
    }
    if (path != NULL && ends_with(path, ".png")) {
        return ROT_FMT_PNG;
    }
    if (path != NULL && ends_with(path, ".jxl")) {
        return ROT_FMT_JXL;
    }
    return rot_cjxl_available() ? ROT_FMT_JXL : ROT_FMT_PNG;
}

rot_status rot_image_write(const char *path, const rot_image *img, rot_image_format fmt) {
    if (path == NULL || img == NULL || img->rgba == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (strcmp(path, "-") == 0) {
        return rot_png_write_fd(STDOUT_FILENO, img);
    }
    if (rot_image_resolve_format(fmt, path) == ROT_FMT_JXL) {
        return write_jxl(path, img);
    }
    return rot_png_write(path, img);
}
