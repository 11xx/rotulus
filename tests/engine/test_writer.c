#define _POSIX_C_SOURCE 200809L

#include "engine/writer.h"

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <jxl/encode.h>
#include <png.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__SANITIZE_ADDRESS__)
#define ROT_UNDER_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ROT_UNDER_ASAN 1
#else
#define ROT_UNDER_ASAN 0
#endif
#else
#define ROT_UNDER_ASAN 0
#endif

typedef struct mem_source {
    uint32_t width;
    uint32_t height;
    const uint8_t *rgba;
    uint32_t fail_at_row;
    bool should_fail;
} mem_source;

typedef struct gen_source {
    uint32_t width;
    uint32_t height;
    bool has_unseen;
} gen_source;

static rot_status mem_read(void *ctx, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    const mem_source *m = ctx;
    if (m->should_fail && y + rows > m->fail_at_row) {
        return ROT_ERR_CANCELLED;
    }
    size_t row_bytes = (size_t)m->width * 4U;
    for (uint32_t i = 0; i < rows; ++i) {
        memcpy(rgba + (size_t)i * stride, m->rgba + (size_t)(y + i) * row_bytes, row_bytes);
    }
    return ROT_OK;
}

static rot_status gen_read(void *ctx, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    const gen_source *g = ctx;
    size_t row_bytes = (size_t)g->width * 4U;
    for (uint32_t r = 0; r < rows; ++r) {
        uint32_t gy = y + r;
        uint8_t *dst = rgba + (size_t)r * stride;
        uint32_t line_y = gy % 24U;
        memset(dst, 255, row_bytes);
        if (line_y >= 6U && line_y < 14U && g->width > 48U) {
            uint32_t span = 32U + ((gy * 37U) % (g->width - 48U));
            for (uint32_t x = 16U; x < 16U + span; x += 32U) {
                dst[(size_t)x * 4U + 0U] = 32U;
                dst[(size_t)x * 4U + 1U] = 34U;
                dst[(size_t)x * 4U + 2U] = 40U;
            }
        }
        if (g->has_unseen && (gy & 63U) == 0U) {
            dst[0] = 0U;
            dst[1] = 0U;
            dst[2] = 0U;
            dst[3] = 0U;
        }
    }
    return ROT_OK;
}

static void make_work_dir(char *buf, size_t cap) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    char base[1024];
    if (xdg != NULL && xdg[0] != '\0') {
        assert(snprintf(base, sizeof base, "%s/rotulus", xdg) < (int)sizeof base);
    } else if (home != NULL && home[0] != '\0') {
        assert(snprintf(base, sizeof base, "%s/.cache/rotulus", home) < (int)sizeof base);
    } else {
        assert(snprintf(base, sizeof base, "/tmp/rotulus") < (int)sizeof base);
    }
    for (size_t i = 1U; base[i] != '\0'; ++i) {
        if (base[i] == '/') {
            base[i] = '\0';
            (void)mkdir(base, 0755);
            base[i] = '/';
        }
    }
    (void)mkdir(base, 0755);
    assert(snprintf(buf, cap, "%s/test-writer-XXXXXX", base) < (int)cap);
    assert(mkdtemp(buf) != NULL);
}

static void remove_dir_contents(const char *dir) {
    DIR *dp = opendir(dir);
    if (dp == NULL) {
        return;
    }
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        char child[2048];
        assert(snprintf(child, sizeof child, "%s/%s", dir, de->d_name) < (int)sizeof child);
        struct stat sb;
        if (lstat(child, &sb) == 0 && S_ISDIR(sb.st_mode)) {
            remove_dir_contents(child);
            (void)rmdir(child);
        } else {
            (void)unlink(child);
        }
    }
    closedir(dp);
}

static size_t count_dir_entries(const char *dir) {
    DIR *dp = opendir(dir);
    assert(dp != NULL);
    size_t n = 0;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") != 0 && strcmp(de->d_name, "..") != 0) {
            n += 1U;
        }
    }
    closedir(dp);
    return n;
}

static uint8_t *make_pattern(uint32_t w, uint32_t h, bool with_unseen) {
    uint8_t *buf = malloc((size_t)w * h * 4U);
    assert(buf != NULL);
    uint32_t state = 0x12345678U;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            state = state * 1664525U + 1013904223U;
            size_t off = ((size_t)y * w + x) * 4U;
            bool unseen = with_unseen && (((x + y * 3U) % 11U) == 0U);
            if (unseen) {
                buf[off + 0U] = 0U;
                buf[off + 1U] = 0U;
                buf[off + 2U] = 0U;
                buf[off + 3U] = 0U;
            } else {
                buf[off + 0U] = (uint8_t)((x * 7U + y * 3U) & 255U);
                buf[off + 1U] = (uint8_t)((state >> 24U) & 255U);
                buf[off + 2U] = (uint8_t)((x ^ (y * 5U)) & 255U);
                buf[off + 3U] = 255U;
            }
        }
    }
    return buf;
}

static void assert_picture_matches(const char *path, uint32_t w, uint32_t h, const uint8_t *expected,
                                   bool expected_unseen) {
    rot_picture *pic = NULL;
    rot_row_source src = {0};
    assert(rot_picture_open(path, &pic, &src) == ROT_OK);
    assert(pic != NULL);
    assert(src.width == w);
    assert(src.height == h);
    assert(src.has_unseen == expected_unseen);

    size_t row_bytes = (size_t)w * 4U;
    size_t padded_stride = row_bytes + 12U;
    uint8_t *got = malloc((size_t)h * row_bytes);
    uint8_t *one = malloc(padded_stride);
    assert(got != NULL && one != NULL);

    /* Read backwards one row at a time with padded stride, then bulk forward. */
    for (uint32_t i = h; i-- > 0U;) {
        assert(src.read(src.context, i, 1U, one, padded_stride) == ROT_OK);
        assert(memcmp(one, expected + (size_t)i * row_bytes, row_bytes) == 0);
    }
    assert(src.read(src.context, 0U, h, got, row_bytes) == ROT_OK);
    assert(memcmp(got, expected, (size_t)h * row_bytes) == 0);

    free(one);
    free(got);
    rot_picture_close(pic);
}

static int inspect_png_color_type(const char *path) {
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(png);
    assert(png != NULL && info != NULL);
    assert(!setjmp(png_jmpbuf(png)));
    png_init_io(png, fp);
    png_read_info(png, info);
    int ct = png_get_color_type(png, info);
    png_destroy_read_struct(&png, &info, NULL);
    fclose(fp);
    return ct;
}

static void test_format_selection(const char *dir) {
    rot_row_source small_rgb = {.width = 900U, .height = 291U, .has_unseen = false};
    rot_row_source small_rgba = {.width = 900U, .height = 291U, .has_unseen = true};
    rot_row_source med_rgb = {.width = 900U, .height = 20390U, .has_unseen = false};
    rot_row_source narrow_rgba = {.width = 900U, .height = 4096U, .has_unseen = true};
    rot_row_source wide_rgba = {.width = 1200U, .height = 1000U, .has_unseen = true};
    rot_row_source huge_rgb = {.width = 2500U, .height = 31457U, .has_unseen = false};

    assert(rot_picture_format(NULL, ROT_FMT_AUTO, &small_rgb) == ROT_FMT_JXL);
    assert(rot_picture_format(NULL, ROT_FMT_AUTO, &small_rgba) == ROT_FMT_JXL);
    assert(rot_picture_format(NULL, ROT_FMT_AUTO, &med_rgb) == ROT_FMT_JXL);
    assert(rot_picture_format(NULL, ROT_FMT_AUTO, &narrow_rgba) == ROT_FMT_JXL);
    assert(rot_picture_format(NULL, ROT_FMT_AUTO, &wide_rgba) == ROT_FMT_JXL);
    assert(rot_picture_format(NULL, ROT_FMT_AUTO, &huge_rgb) == ROT_FMT_JXL);

    assert(rot_picture_format("page.jxl", ROT_FMT_AUTO, &huge_rgb) == ROT_FMT_JXL);
    assert(rot_picture_format("page.jxl", ROT_FMT_AUTO, &wide_rgba) == ROT_FMT_JXL);
    assert(rot_picture_format("page.out", ROT_FMT_JXL, &huge_rgb) == ROT_FMT_JXL);
    assert(rot_picture_format("page.png", ROT_FMT_AUTO, &small_rgb) == ROT_FMT_PNG);
    assert(rot_picture_format("-", ROT_FMT_AUTO, &small_rgb) == ROT_FMT_PNG);

    rot_row_source wide = {.width = 65536U, .height = 100U};
    rot_row_source too_wide = {.width = 65537U, .height = 100U};
    rot_row_source too_large = {.width = 65536U, .height = 4000000U};
    assert(rot_picture_format(NULL, ROT_FMT_AUTO, &wide) == ROT_FMT_JXL);
    assert(rot_picture_format(NULL, ROT_FMT_AUTO, &too_wide) == ROT_FMT_PNG);
    assert(rot_picture_format(NULL, ROT_FMT_AUTO, &too_large) == ROT_FMT_PNG);

    /* Extensionless ROT_FMT_AUTO actually writes JXL, which opens again at any width. */
    gen_source gs_jxl = {.width = 200U, .height = 200U, .has_unseen = false};
    rot_row_source rs_jxl = {.width = 200U, .height = 200U, .has_unseen = false, .context = &gs_jxl, .read = gen_read};
    char path[2048];
    assert(snprintf(path, sizeof path, "%s/auto_jxl", dir) < (int)sizeof path);
    assert(rot_picture_write(path, ROT_FMT_AUTO, &rs_jxl) == ROT_OK);
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    uint8_t sig[8] = {0};
    assert(fread(sig, 1U, 8U, fp) == 8U);
    fclose(fp);
    assert(png_sig_cmp(sig, 0U, 8U) != 0);

    static const uint32_t widths[] = {65537U, 300000U, 1000000U};
    static const rot_image_format formats[] = {ROT_FMT_JXL, ROT_FMT_PNG};
    for (size_t i = 0; i < 6U; ++i) {
        const uint32_t w = widths[i / 2U];
        uint8_t *px = make_pattern(w, 3U, true);
        mem_source ms = {.width = w, .height = 3U, .rgba = px};
        rot_row_source rs = {.width = w, .height = 3U, .has_unseen = true, .context = &ms, .read = mem_read};
        assert(snprintf(path, sizeof path, "%s/wide", dir) < (int)sizeof path);
        assert(rot_picture_write(path, formats[i % 2U], &rs) == ROT_OK);
        assert_picture_matches(path, w, 3U, px, true);
        free(px);
    }
}

typedef enum jxl_kind {
    JXL_LOSSLESS = 0,
    JXL_LOSSY,
    JXL_LINEAR, /* lossless, in linear light */
    JXL_ALPHA, /* lossless, half transparent */
    JXL_MULTIPLIED, /* the same, with colours multiplied by alpha */
} jxl_kind;

static void write_center_first_jxl(const char *path, uint32_t w, uint32_t h, jxl_kind kind) {
    const bool lossless = kind != JXL_LOSSY;
    const uint32_t channels = kind >= JXL_ALPHA ? 4U : 3U;
    JxlEncoder *enc = JxlEncoderCreate(NULL);
    assert(enc != NULL);
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = w;
    info.ysize = h;
    info.bits_per_sample = 8;
    info.uses_original_profile = lossless;
    info.num_color_channels = 3;
    info.num_extra_channels = channels - 3U;
    info.alpha_bits = channels == 4U ? 8U : 0U;
    info.alpha_premultiplied = kind == JXL_MULTIPLIED;
    assert(JxlEncoderSetBasicInfo(enc, &info) == JXL_ENC_SUCCESS);
    JxlColorEncoding ce;
    if (kind == JXL_LINEAR) {
        JxlColorEncodingSetToLinearSRGB(&ce, JXL_FALSE);
    } else {
        JxlColorEncodingSetToSRGB(&ce, JXL_FALSE);
    }
    assert(JxlEncoderSetColorEncoding(enc, &ce) == JXL_ENC_SUCCESS);

    JxlEncoderFrameSettings *fs = JxlEncoderFrameSettingsCreate(enc, NULL);
    assert(JxlEncoderSetFrameLossless(fs, lossless) == JXL_ENC_SUCCESS);
    assert(JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_EFFORT, 1) == JXL_ENC_SUCCESS);
    assert(JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_MODULAR_GROUP_SIZE, 0) == JXL_ENC_SUCCESS);
    assert(JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_GROUP_ORDER, 1) == JXL_ENC_SUCCESS);

    uint8_t *rgb = malloc((size_t)w * h * channels);
    assert(rgb != NULL);
    memset(rgb, 128, (size_t)w * h * channels);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            size_t off = ((size_t)y * w + x) * channels;
            rgb[off + 0U] = (uint8_t)((x + y) & 255U);
            rgb[off + 1U] = (uint8_t)((y * 3U) & 255U);
            rgb[off + 2U] = (uint8_t)((x * 5U) & 255U);
        }
    }
    JxlPixelFormat fmt = {.num_channels = channels, .data_type = JXL_TYPE_UINT8, .endianness = JXL_NATIVE_ENDIAN};
    assert(JxlEncoderAddImageFrame(fs, &fmt, rgb, (size_t)w * h * channels) == JXL_ENC_SUCCESS);
    free(rgb);
    JxlEncoderCloseInput(enc);

    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    uint8_t out[65536];
    JxlEncoderStatus st = JXL_ENC_NEED_MORE_OUTPUT;
    while (st == JXL_ENC_NEED_MORE_OUTPUT) {
        uint8_t *next = out;
        size_t avail = sizeof out;
        st = JxlEncoderProcessOutput(enc, &next, &avail);
        size_t produced = (size_t)(next - out);
        if (produced > 0U) {
            assert(fwrite(out, 1U, produced, fp) == produced);
        }
    }
    assert(st == JXL_ENC_SUCCESS);
    assert(fclose(fp) == 0);
    JxlEncoderDestroy(enc);
}

static void test_spilled_center_first_jxl(const char *dir) {
    /* 1600x2800 = 17.9 MB raw RGBA (> 16 MiB spill threshold) with center-first group order. */
    uint32_t w = 1600U;
    uint32_t h = 2800U;
    char path[2048];
    assert(snprintf(path, sizeof path, "%s/center_spill.jxl", dir) < (int)sizeof path);
    rot_picture *pic = NULL;
    rot_row_source src = {0};
    write_center_first_jxl(path, w, h, JXL_LOSSLESS);
    assert(rot_picture_open(path, &pic, &src) == ROT_OK);
    assert(src.width == w && src.height == h && !src.has_unseen);

    uint8_t *row = malloc((size_t)w * 4U);
    assert(row != NULL);
    const uint32_t probe[] = {0U, 127U, 128U, 1400U, 2799U};
    for (size_t k = 0; k < sizeof probe / sizeof *probe; ++k) {
        uint32_t y = probe[k];
        assert(src.read(src.context, y, 1U, row, (size_t)w * 4U) == ROT_OK);
        for (uint32_t x = 0; x < w; ++x) {
            assert(row[(size_t)x * 4U + 0U] == (uint8_t)((x + y) & 255U));
            assert(row[(size_t)x * 4U + 1U] == (uint8_t)((y * 3U) & 255U));
            assert(row[(size_t)x * 4U + 2U] == (uint8_t)((x * 5U) & 255U));
            assert(row[(size_t)x * 4U + 3U] == 255U);
        }
    }
    free(row);
    rot_picture_close(pic);
    (void)unlink(path);
}

/* The answer is the same for a picture that fits in memory and for one that does not. */
static void test_foreign_jxl(const char *dir) {
    static const uint32_t sizes[][2] = {{300U, 200U}, {1600U, 2800U}};
    static const uint8_t container[] = {
        0, 0, 0, 12, 'J', 'X', 'L', ' ', 13,  10,  0x87, 10, /* signature */
        0, 0, 0, 20, 'f', 't', 'y', 'p', 'j', 'x', 'l',  ' ', 0, 0, 0, 0, 'j', 'x', 'l', ' ',
    };
    static const uint8_t cut_box[] = {0, 0, 0, 56, 'f', 'r', 'e', 'e', 1, 2, 3}; /* promises 48 bytes */
    char path[2048];
    assert(snprintf(path, sizeof path, "%s/foreign.jxl", dir) < (int)sizeof path);
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        rot_picture *pic = NULL;
        rot_row_source src = {0};
        write_center_first_jxl(path, sizes[i][0], sizes[i][1], JXL_LOSSY);
        assert(rot_picture_open(path, &pic, &src) == ROT_ERR_UNSUPPORTED && pic == NULL);
        write_center_first_jxl(path, sizes[i][0], sizes[i][1], JXL_LINEAR);
        assert(rot_picture_open(path, &pic, &src) == ROT_ERR_UNSUPPORTED && pic == NULL);

        write_center_first_jxl(path, sizes[i][0], sizes[i][1], JXL_MULTIPLIED);
        assert(rot_picture_open(path, &pic, &src) == ROT_ERR_UNSUPPORTED && pic == NULL);
        write_center_first_jxl(path, sizes[i][0], sizes[i][1], JXL_ALPHA);
        assert(rot_picture_open(path, &pic, &src) == ROT_OK && src.has_unseen);
        rot_picture_close(pic);
        pic = NULL;

        write_center_first_jxl(path, sizes[i][0], sizes[i][1], JXL_LOSSLESS);
        struct stat st = {0};
        assert(stat(path, &st) == 0);
        const size_t size = (size_t)st.st_size;
        uint8_t *stream = malloc(size);
        FILE *fp = fopen(path, "rb");
        assert(stream != NULL && fp != NULL && fread(stream, 1U, size, fp) == size && fclose(fp) == 0);
        const uint32_t boxed = (uint32_t)size + 8U;
        const uint8_t head[8] = {(uint8_t)(boxed >> 24U),
                                 (uint8_t)(boxed >> 16U),
                                 (uint8_t)(boxed >> 8U),
                                 (uint8_t)boxed,
                                 'j',
                                 'x',
                                 'l',
                                 'c'};
        fp = fopen(path, "wb");
        assert(fp != NULL && fwrite(container, 1U, sizeof container, fp) == sizeof container);
        assert(fwrite(head, 1U, sizeof head, fp) == sizeof head && fwrite(stream, 1U, size, fp) == size);
        assert(fwrite(cut_box, 1U, sizeof cut_box, fp) == sizeof cut_box && fclose(fp) == 0);
        free(stream);
        assert(rot_picture_open(path, &pic, &src) == ROT_OK && src.width == sizes[i][0]);
        rot_picture_close(pic);
    }
    (void)unlink(path);
}

static void test_roundtrips_and_edges(const char *dir) {
    const uint32_t dims[][2] = {{137U, 89U}, {1U, 1U}, {1U, 65U}, {65U, 1U}, {257U, 19U}};
    const rot_image_format fmts[] = {ROT_FMT_PNG, ROT_FMT_JXL};
    const char *exts[] = {"png", "jxl"};

    for (size_t d = 0; d < sizeof dims / sizeof *dims; ++d) {
        uint32_t w = dims[d][0];
        uint32_t h = dims[d][1];
        for (int unseen = 0; unseen <= 1; ++unseen) {
            uint8_t *px = make_pattern(w, h, unseen != 0);
            bool any_transparent = false;
            for (size_t i = 0; i < (size_t)w * h; ++i) {
                if (px[i * 4U + 3U] != 255U) {
                    any_transparent = true;
                }
            }
            mem_source ms = {.width = w, .height = h, .rgba = px};
            rot_row_source rs = {
                .width = w,
                .height = h,
                .has_unseen = unseen != 0,
                .context = &ms,
                .read = mem_read,
            };
            for (size_t f = 0; f < 2U; ++f) {
                char path[2048];
                assert(snprintf(path, sizeof path, "%s/rt_%ux%u_u%d.%s", dir, w, h, unseen, exts[f]) <
                       (int)sizeof path);
                assert(rot_picture_write(path, fmts[f], &rs) == ROT_OK);
                if (fmts[f] == ROT_FMT_PNG) {
                    int ct = inspect_png_color_type(path);
                    assert(ct == (unseen ? PNG_COLOR_TYPE_RGBA : PNG_COLOR_TYPE_RGB));
                }
                assert_picture_matches(path, w, h, px, any_transparent);
            }
            free(px);
        }
    }

    /* "-" writes PNG to stdout and rejects explicit JXL. */
    uint8_t *px = make_pattern(37U, 29U, false);
    mem_source ms = {.width = 37U, .height = 29U, .rgba = px};
    rot_row_source rs = {.width = 37U, .height = 29U, .has_unseen = false, .context = &ms, .read = mem_read};
    assert(rot_picture_write("-", ROT_FMT_JXL, &rs) == ROT_ERR_UNSUPPORTED);

    char out_path[2048];
    assert(snprintf(out_path, sizeof out_path, "%s/stdout.png", dir) < (int)sizeof out_path);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        int fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        assert(fd >= 0);
        assert(dup2(fd, STDOUT_FILENO) == STDOUT_FILENO);
        close(fd);
        rot_status st = rot_picture_write("-", ROT_FMT_AUTO, &rs);
        _exit(st == ROT_OK ? 0 : 1);
    }
    int wstatus = 0;
    assert(waitpid(pid, &wstatus, 0) == pid);
    assert(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);
    assert_picture_matches(out_path, 37U, 29U, px, false);
    free(px);
}

static void test_failing_source_leaves_no_file(const char *dir) {
    char sub[2048];
    assert(snprintf(sub, sizeof sub, "%s/atomic", dir) < (int)sizeof sub);
    assert(mkdir(sub, 0755) == 0);

    uint8_t *px = make_pattern(128U, 200U, false);
    mem_source ms = {.width = 128U, .height = 200U, .rgba = px, .fail_at_row = 90U, .should_fail = true};
    rot_row_source rs = {.width = 128U, .height = 200U, .has_unseen = false, .context = &ms, .read = mem_read};

    char png_path[2048];
    char jxl_path[2048];
    assert(snprintf(png_path, sizeof png_path, "%s/half.png", sub) < (int)sizeof png_path);
    assert(snprintf(jxl_path, sizeof jxl_path, "%s/half.jxl", sub) < (int)sizeof jxl_path);

    assert(rot_picture_write(png_path, ROT_FMT_PNG, &rs) == ROT_ERR_CANCELLED);
    assert(rot_picture_write(jxl_path, ROT_FMT_JXL, &rs) == ROT_ERR_CANCELLED);
    assert(access(png_path, F_OK) != 0);
    assert(access(jxl_path, F_OK) != 0);
    assert(count_dir_entries(sub) == 0U);

    /* An existing file at destination stays intact when writing fails halfway. */
    FILE *fp = fopen(png_path, "wb");
    assert(fp != NULL);
    assert(fwrite("keep", 1U, 4U, fp) == 4U);
    assert(fclose(fp) == 0);
    assert(rot_picture_write(png_path, ROT_FMT_PNG, &rs) == ROT_ERR_CANCELLED);
    char check[8] = {0};
    fp = fopen(png_path, "rb");
    assert(fp != NULL);
    assert(fread(check, 1U, sizeof check, fp) == 4U);
    assert(fclose(fp) == 0);
    assert(memcmp(check, "keep", 4U) == 0);
    assert(count_dir_entries(sub) == 1U);
    free(px);
}

static void write_custom_png(const char *path, uint32_t w, uint32_t h, int color_type, int bit_depth, int interlace,
                             bool with_trns, uint8_t *expected_rgba) {
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(png);
    assert(png != NULL && info != NULL);
    assert(!setjmp(png_jmpbuf(png)));
    png_init_io(png, fp);
    png_set_IHDR(png, info, w, h, bit_depth, color_type, interlace, PNG_COMPRESSION_TYPE_DEFAULT,
                 PNG_FILTER_TYPE_DEFAULT);

    png_color pal[4] = {{10, 20, 30}, {200, 40, 50}, {30, 180, 60}, {240, 230, 220}};
    png_byte pal_alpha[4] = {0, 128, 255, 255};
    if (color_type == PNG_COLOR_TYPE_PALETTE) {
        png_set_PLTE(png, info, pal, 4);
        if (with_trns) {
            png_set_tRNS(png, info, pal_alpha, 4, NULL);
        }
    }
    png_write_info(png, info);

    size_t rowbytes = png_get_rowbytes(png, info);
    uint8_t *buf = calloc(h, rowbytes);
    png_bytep *rows = calloc(h, sizeof *rows);
    assert(buf != NULL && rows != NULL);

    for (uint32_t y = 0; y < h; ++y) {
        rows[y] = buf + (size_t)y * rowbytes;
        for (uint32_t x = 0; x < w; ++x) {
            size_t eo = ((size_t)y * w + x) * 4U;
            if (color_type == PNG_COLOR_TYPE_PALETTE) {
                uint8_t idx = (uint8_t)((x + y) & 3U);
                rows[y][x] = idx;
                expected_rgba[eo + 0U] = pal[idx].red;
                expected_rgba[eo + 1U] = pal[idx].green;
                expected_rgba[eo + 2U] = pal[idx].blue;
                expected_rgba[eo + 3U] = with_trns ? pal_alpha[idx] : 255U;
            } else if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth == 8) {
                uint8_t v = (uint8_t)((x * 5U + y * 11U) & 255U);
                rows[y][x] = v;
                expected_rgba[eo + 0U] = v;
                expected_rgba[eo + 1U] = v;
                expected_rgba[eo + 2U] = v;
                expected_rgba[eo + 3U] = 255U;
            } else if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth == 1) {
                uint8_t bit = (uint8_t)((x ^ y) & 1U);
                if (bit) {
                    rows[y][x / 8U] |= (uint8_t)(0x80U >> (x & 7U));
                }
                uint8_t v = bit ? 255U : 0U;
                expected_rgba[eo + 0U] = v;
                expected_rgba[eo + 1U] = v;
                expected_rgba[eo + 2U] = v;
                expected_rgba[eo + 3U] = 255U;
            } else if (color_type == PNG_COLOR_TYPE_RGB && bit_depth == 16) {
                uint8_t r = (uint8_t)((x * 3U) & 255U);
                uint8_t g = (uint8_t)((y * 7U) & 255U);
                uint8_t b = (uint8_t)((x + y) & 255U);
                rows[y][(size_t)x * 6U + 0U] = r;
                rows[y][(size_t)x * 6U + 1U] = r;
                rows[y][(size_t)x * 6U + 2U] = g;
                rows[y][(size_t)x * 6U + 3U] = g;
                rows[y][(size_t)x * 6U + 4U] = b;
                rows[y][(size_t)x * 6U + 5U] = b;
                expected_rgba[eo + 0U] = r;
                expected_rgba[eo + 1U] = g;
                expected_rgba[eo + 2U] = b;
                expected_rgba[eo + 3U] = 255U;
            }
        }
    }

    png_write_image(png, rows);
    png_write_end(png, NULL);
    png_destroy_write_struct(&png, &info);
    free(rows);
    free(buf);
    fclose(fp);
}

static void test_external_png_variants_and_spill(const char *dir) {
    uint32_t w = 53U;
    uint32_t h = 41U;
    uint8_t *exp = malloc((size_t)w * h * 4U);
    assert(exp != NULL);
    char path[2048];

    assert(snprintf(path, sizeof path, "%s/pal.png", dir) < (int)sizeof path);
    write_custom_png(path, w, h, PNG_COLOR_TYPE_PALETTE, 8, PNG_INTERLACE_NONE, false, exp);
    assert_picture_matches(path, w, h, exp, false);

    assert(snprintf(path, sizeof path, "%s/pal_trns_adam7.png", dir) < (int)sizeof path);
    write_custom_png(path, w, h, PNG_COLOR_TYPE_PALETTE, 8, PNG_INTERLACE_ADAM7, true, exp);
    assert_picture_matches(path, w, h, exp, true);

    assert(snprintf(path, sizeof path, "%s/gray8.png", dir) < (int)sizeof path);
    write_custom_png(path, w, h, PNG_COLOR_TYPE_GRAY, 8, PNG_INTERLACE_NONE, false, exp);
    assert_picture_matches(path, w, h, exp, false);

    assert(snprintf(path, sizeof path, "%s/gray1_adam7.png", dir) < (int)sizeof path);
    write_custom_png(path, w, h, PNG_COLOR_TYPE_GRAY, 1, PNG_INTERLACE_ADAM7, false, exp);
    assert_picture_matches(path, w, h, exp, false);

    assert(snprintf(path, sizeof path, "%s/rgb16_adam7.png", dir) < (int)sizeof path);
    write_custom_png(path, w, h, PNG_COLOR_TYPE_RGB, 16, PNG_INTERLACE_ADAM7, false, exp);
    assert_picture_matches(path, w, h, exp, false);
    free(exp);
}

/* A strip that cannot be looked at, as when a disk fails. */
static char g_hidden_path[2100];

extern int __real_lstat(const char *path, struct stat *sb);
int __wrap_lstat(const char *path, struct stat *sb);
int __wrap_lstat(const char *path, struct stat *sb) {
    if (g_hidden_path[0] != '\0' && strcmp(path, g_hidden_path) == 0) {
        errno = EIO;
        return -1;
    }
    return __real_lstat(path, sb);
}

static bool g_cancel_flag = false;
static uint32_t g_cancel_calls = 0;

static bool cancel_after_one(void) {
    g_cancel_calls += 1U;
    return g_cancel_flag || g_cancel_calls > 1U;
}

static uint8_t *make_text_page(uint32_t w, uint32_t h, bool dark, bool dividers, bool unseen_band) {
    uint8_t *px = malloc((size_t)w * h * 4U);
    assert(px != NULL);
    uint8_t bg = dark ? 24U : 248U;
    uint8_t fg = dark ? 225U : 20U;
    for (size_t i = 0; i < (size_t)w * h; ++i) {
        px[i * 4U + 0U] = bg;
        px[i * 4U + 1U] = bg;
        px[i * 4U + 2U] = bg;
        px[i * 4U + 3U] = 255U;
    }
    uint32_t state = 1234567U;
    for (uint32_t band = 20U; band + 24U < h; band += 52U) {
        for (uint32_t y = band; y < band + 22U; ++y) {
            uint8_t *row = px + (size_t)y * w * 4U;
            for (uint32_t x = 24U; x + 24U < w; ++x) {
                state = state * 1664525U + 1013904223U;
                if (((state >> 24U) & 7U) == 0U) {
                    row[(size_t)x * 4U + 0U] = fg;
                    row[(size_t)x * 4U + 1U] = fg;
                    row[(size_t)x * 4U + 2U] = fg;
                }
            }
        }
    }
    if (dividers && w > 220U) {
        for (uint32_t y = 0; y < h; ++y) {
            uint8_t *row = px + (size_t)y * w * 4U;
            uint32_t xs[2] = {12U, w / 2U};
            for (size_t k = 0; k < 2U; ++k) {
                row[(size_t)xs[k] * 4U + 0U] = 80U;
                row[(size_t)xs[k] * 4U + 1U] = 80U;
                row[(size_t)xs[k] * 4U + 2U] = 80U;
            }
        }
    }
    if (unseen_band) {
        for (uint32_t y = 0; y < 12U && y < h; ++y) {
            uint8_t *row = px + (size_t)y * w * 4U;
            for (uint32_t x = 30U; x < 50U && x < w; ++x) {
                row[(size_t)x * 4U + 0U] = 0U;
                row[(size_t)x * 4U + 1U] = 0U;
                row[(size_t)x * 4U + 2U] = 0U;
                row[(size_t)x * 4U + 3U] = 0U;
            }
        }
    }
    return px;
}

static void test_strips_fallback_and_cancel(const char *dir) {
    /* Dense noise triggers overlap fallback at min max_height=64. */
    uint8_t *dense = make_pattern(120U, 240U, false);
    mem_source dms = {.width = 120U, .height = 240U, .rgba = dense};
    rot_row_source drs = {.width = 120U, .height = 240U, .has_unseen = false, .context = &dms, .read = mem_read};
    char sdir3[2048];
    assert(snprintf(sdir3, sizeof sdir3, "%s/strips3", dir) < (int)sizeof sdir3);
    rot_strip_config dcfg = {.directory = sdir3, .max_height = 64U};
    rot_strip *strips = NULL;
    size_t count = 0;
    assert(rot_strips_write(&drs, &dcfg, &strips, &count) == ROT_OK);
    assert(count >= 4U);
    assert(strips[0].cut_kind == ROT_CUT_OVERLAP);
    assert(strips[0].y_end - strips[1].y_start == 16U);
    assert(strips[count - 1U].cut_kind == ROT_CUT_END);
    rot_strips_free(strips);
    rot_strips_free(NULL);

    /* Cancellation between strips cleans up partial strip files. */
    char sdir4[2048];
    assert(snprintf(sdir4, sizeof sdir4, "%s/strips4", dir) < (int)sizeof sdir4);
    g_cancel_flag = false;
    g_cancel_calls = 0;
    rot_strip_config ccfg = {.directory = sdir4, .max_height = 64U, .cancelled = cancel_after_one};
    rot_strip *untouched = (rot_strip *)(uintptr_t)0x1;
    size_t untouched_count = 99U;
    assert(rot_strips_write(&drs, &ccfg, &untouched, &untouched_count) == ROT_ERR_CANCELLED);
    assert(untouched == (rot_strip *)(uintptr_t)0x1 && untouched_count == 99U);
    assert(count_dir_entries(sdir4) == 0U);

    /* Invalid configs rejected cleanly. */
    rot_strip_config bad = {.directory = sdir4, .max_height = 63U};
    assert(rot_strips_write(&drs, &bad, &strips, &count) == ROT_ERR_INVALID_ARG);
    const rot_row_range overlap_keep[] = {{.y0 = 0U, .y1 = 100U}, {.y0 = 90U, .y1 = 150U}};
    rot_strip_config bad_keep = {.directory = sdir4, .max_height = 64U, .keep = overlap_keep, .keep_count = 2U};
    assert(rot_strips_write(&drs, &bad_keep, &strips, &count) == ROT_ERR_INVALID_ARG);
    free(dense);
}

static void write_bytes(const char *path, const uint8_t *data, size_t len) {
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    if (len > 0U) {
        assert(fwrite(data, 1U, len, fp) == len);
    }
    assert(fclose(fp) == 0);
}

static rot_status write_test_record(void *context, const char *path, const rot_strip *strips, size_t count) {
    const char *text = context;
    if (text == NULL) {
        return ROT_ERR_NO_SPACE;
    }
    assert(count > 0U && strips[count - 1U].index == count);
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL && fputs(text, fp) >= 0 && fclose(fp) == 0);
    return ROT_OK;
}

static void assert_file_text(const char *dir, const char *name, const char *expected) {
    char path[2100];
    char text[64] = {0};
    assert(snprintf(path, sizeof path, "%s/%s", dir, name) < (int)sizeof path);
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    size_t n = fread(text, 1U, sizeof text - 1U, fp);
    assert(fclose(fp) == 0 && n == strlen(expected) && strcmp(text, expected) == 0);
}

/* Until a set is complete, record and all, the one before it is whole. */
static void test_strips_keep_earlier_set(const char *dir) {
    uint8_t *px = make_pattern(64U, 256U, false);
    mem_source ms = {.width = 64U, .height = 256U, .rgba = px};
    rot_row_source rs = {.width = 64U, .height = 256U, .has_unseen = false, .context = &ms, .read = mem_read};
    char sdir[2048];
    assert(snprintf(sdir, sizeof sdir, "%s/strips5", dir) < (int)sizeof sdir);
    assert(mkdir(sdir, 0755) == 0);
    const char *names[] = {"strip-0001.png", "strip-0002.png", "set.json"};
    char path[3][2100];
    for (size_t i = 0; i < 3U; ++i) {
        assert(snprintf(path[i], sizeof path[i], "%s/%s", sdir, names[i]) < (int)sizeof path[i]);
        write_bytes(path[i], (const uint8_t *)names[i], strlen(names[i]));
    }
    char blocked[2100];
    assert(snprintf(blocked, sizeof blocked, "%s/strip-0003.png", sdir) < (int)sizeof blocked);
    char new_record[] = "new";
    rot_strip_config cfg = {
        .directory = sdir, .max_height = 64U, .record = "set.json", .write_record = write_test_record};
    rot_strip *strips = NULL;
    size_t count = 0;

    for (int fault = 0; fault < 3; ++fault) {
        rot_status expected = ROT_ERR_IO;
        cfg.record_context = new_record;
        cfg.cancelled = NULL;
        if (fault == 0) {
            assert(mkdir(blocked, 0755) == 0);
        } else if (fault == 1) {
            cfg.record_context = NULL;
            expected = ROT_ERR_NO_SPACE;
        } else {
            g_cancel_flag = false;
            g_cancel_calls = 0;
            cfg.cancelled = cancel_after_one;
            expected = ROT_ERR_CANCELLED;
        }
        assert(rot_strips_write(&rs, &cfg, &strips, &count) == expected);
        assert(count_dir_entries(sdir) == (fault == 0 ? 4U : 3U));
        for (size_t i = 0; i < 3U; ++i) {
            assert_file_text(sdir, names[i], names[i]);
        }
        (void)rmdir(blocked);
    }

    cfg.record_context = new_record;
    cfg.cancelled = NULL;
    assert(rot_strips_write(&rs, &cfg, &strips, &count) == ROT_OK);
    assert(count >= 4U && count_dir_entries(sdir) == count + 1U);
    assert_file_text(sdir, "set.json", "new");
    assert_picture_matches(path[0], 64U, strips[0].y_end, px, false);
    rot_strips_free(strips);

    /* One that cannot be told from a missing strip would end the count, and those behind it would stay. */
    const size_t entries = count_dir_entries(sdir);
    memcpy(g_hidden_path, path[1], sizeof g_hidden_path);
    cfg.max_height = 256U;
    assert(rot_strips_write(&rs, &cfg, &strips, &count) == ROT_ERR_IO && count_dir_entries(sdir) == entries);
    g_hidden_path[0] = '\0';
    cfg.max_height = 64U;

    /* A shorter set leaves no strip of the longer one, and waits while another writer replaces its own. */
    int fd = open(sdir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    assert(fd >= 0 && flock(fd, LOCK_EX) == 0);
    fflush(NULL);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        char next_record[] = "next";
        close(fd);
        cfg.record_context = next_record;
        cfg.max_height = 256U;
        _exit(rot_strips_write(&rs, &cfg, &strips, &count) == ROT_OK && count == 1U ? 0 : 1);
    }
    const struct timespec pause = {.tv_nsec = 200000000};
    nanosleep(&pause, NULL);
    assert_file_text(sdir, "set.json", "new");
    int status = 0;
    assert(waitpid(pid, &status, WNOHANG) == 0);
    close(fd);
    assert(waitpid(pid, &status, 0) == pid && status == 0);
    assert_file_text(sdir, "set.json", "next");
    assert(count_dir_entries(sdir) == 2U);
    free(px);
}

static void test_strips(const char *dir) {
    /* Text page with static vertical dividers and unseen pixels -> blank_row cuts, unseen -> white. */
    uint32_t w = 400U;
    uint32_t h = 960U;
    uint8_t *px = make_text_page(w, h, false, true, true);
    mem_source ms = {.width = w, .height = h, .rgba = px};
    rot_row_source rs = {.width = w, .height = h, .has_unseen = true, .context = &ms, .read = mem_read};

    char sdir1[2048];
    assert(snprintf(sdir1, sizeof sdir1, "%s/strips1", dir) < (int)sizeof sdir1);
    rot_strip_config cfg = {.directory = sdir1, .max_height = 350U};
    rot_strip *strips = NULL;
    size_t count = 0;
    assert(rot_strips_write(&rs, &cfg, &strips, &count) == ROT_OK);
    assert(count >= 3U);
    for (size_t i = 0; i < count; ++i) {
        assert(strips[i].index == (uint32_t)(i + 1U));
        assert(strips[i].y_end > strips[i].y_start);
        assert(strips[i].y_end - strips[i].y_start <= 350U);
        if (i + 1U < count) {
            assert(strips[i].cut_kind == ROT_CUT_BLANK_ROW);
            assert(strips[i].y_end == strips[i + 1U].y_start);
        } else {
            assert(strips[i].cut_kind == ROT_CUT_END);
            assert(strips[i].y_end == h);
        }
    }
    char spath[2048];
    assert(snprintf(spath, sizeof spath, "%s/strip-0001.png", sdir1) < (int)sizeof spath);
    assert(inspect_png_color_type(spath) == PNG_COLOR_TYPE_RGB);
    rot_picture *spic = NULL;
    rot_row_source ssrc = {0};
    assert(rot_picture_open(spath, &spic, &ssrc) == ROT_OK);
    assert(ssrc.height == strips[0].y_end - strips[0].y_start && !ssrc.has_unseen);
    uint8_t *row0 = malloc((size_t)w * 4U);
    assert(row0 != NULL);
    assert(ssrc.read(ssrc.context, 0U, 1U, row0, (size_t)w * 4U) == ROT_OK);
    for (uint32_t x = 30U; x < 50U; ++x) {
        assert(row0[(size_t)x * 4U + 0U] == 255U && row0[(size_t)x * 4U + 1U] == 255U &&
               row0[(size_t)x * 4U + 2U] == 255U && row0[(size_t)x * 4U + 3U] == 255U);
    }
    free(row0);
    rot_picture_close(spic);
    free(strips);

    /* Ranges in keep (excluding gap bars): range boundaries end with blank_row except the very last strip. */
    char sdir2[2048];
    assert(snprintf(sdir2, sizeof sdir2, "%s/strips2", dir) < (int)sizeof sdir2);
    const rot_row_range keep[] = {{.y0 = 0U, .y1 = 180U}, {.y0 = 240U, .y1 = 700U}, {.y0 = 760U, .y1 = 920U}};
    rot_strip_config kcfg = {.directory = sdir2, .max_height = 300U, .keep = keep, .keep_count = 3U};
    strips = NULL;
    count = 0;
    assert(rot_strips_write(&rs, &kcfg, &strips, &count) == ROT_OK);
    assert(count == 4U);
    assert(strips[0].y_start == 0U && strips[0].y_end == 180U && strips[0].cut_kind == ROT_CUT_BLANK_ROW);
    assert(strips[1].y_start == 240U && strips[1].y_end < 700U && strips[1].cut_kind == ROT_CUT_BLANK_ROW);
    assert(strips[2].y_start == strips[1].y_end && strips[2].y_end == 700U && strips[2].cut_kind == ROT_CUT_BLANK_ROW);
    assert(strips[3].y_start == 760U && strips[3].y_end == 920U && strips[3].cut_kind == ROT_CUT_END);
    assert(snprintf(spath, sizeof spath, "%s/strip-0004.png", sdir2) < (int)sizeof spath);
    assert_picture_matches(spath, w, 160U, px + (size_t)760U * w * 4U, false);
    free(strips);
    free(px);

    /* Dark-mode text page cuts cleanly at blank rows too. */
    uint8_t *dark = make_text_page(w, h, true, true, false);
    mem_source dark_ms = {.width = w, .height = h, .rgba = dark};
    rot_row_source dark_rs = {.width = w, .height = h, .has_unseen = false, .context = &dark_ms, .read = mem_read};
    char sdir_dark[2048];
    assert(snprintf(sdir_dark, sizeof sdir_dark, "%s/strips_dark", dir) < (int)sizeof sdir_dark);
    rot_strip_config dark_cfg = {.directory = sdir_dark, .max_height = 350U};
    assert(rot_strips_write(&dark_rs, &dark_cfg, &strips, &count) == ROT_OK);
    assert(count >= 3U && strips[0].cut_kind == ROT_CUT_BLANK_ROW && strips[count - 1U].cut_kind == ROT_CUT_END);
    free(strips);
    free(dark);

    test_strips_fallback_and_cancel(dir);
    test_strips_keep_earlier_set(dir);
}

static void test_malformed_files(const char *dir) {
    rot_picture *pic = (rot_picture *)(uintptr_t)0x1;
    rot_row_source src = {.width = 77U};
    char path[2048];

    assert(snprintf(path, sizeof path, "%s/missing.png", dir) < (int)sizeof path);
    assert(rot_picture_open(path, &pic, &src) == ROT_ERR_IO);
    assert(pic == (rot_picture *)(uintptr_t)0x1 && src.width == 77U);

    assert(snprintf(path, sizeof path, "%s/empty.bin", dir) < (int)sizeof path);
    write_bytes(path, NULL, 0U);
    assert(rot_picture_open(path, &pic, &src) != ROT_OK);

    const uint8_t junk[] = "not an image file at all";
    assert(snprintf(path, sizeof path, "%s/junk.bin", dir) < (int)sizeof path);
    write_bytes(path, junk, sizeof junk);
    assert(rot_picture_open(path, &pic, &src) == ROT_ERR_UNSUPPORTED);

    /* Truncated PNG and JXL. */
    uint8_t *px = make_pattern(64U, 64U, false);
    mem_source ms = {.width = 64U, .height = 64U, .rgba = px};
    rot_row_source rs = {.width = 64U, .height = 64U, .has_unseen = false, .context = &ms, .read = mem_read};

    const char *exts[] = {"png", "jxl"};
    const rot_image_format fmts[] = {ROT_FMT_PNG, ROT_FMT_JXL};
    for (size_t f = 0; f < 2U; ++f) {
        char good[2048];
        char trunc[2048];
        assert(snprintf(good, sizeof good, "%s/good.%s", dir, exts[f]) < (int)sizeof good);
        assert(snprintf(trunc, sizeof trunc, "%s/trunc.%s", dir, exts[f]) < (int)sizeof trunc);
        assert(rot_picture_write(good, fmts[f], &rs) == ROT_OK);

        FILE *fp = fopen(good, "rb");
        assert(fp != NULL);
        assert(fseek(fp, 0, SEEK_END) == 0);
        long sz = ftell(fp);
        assert(sz > 32);
        rewind(fp);
        size_t half = (size_t)(sz / 2);
        uint8_t *raw = malloc(half);
        assert(raw != NULL);
        assert(fread(raw, 1U, half, fp) == half);
        fclose(fp);
        write_bytes(trunc, raw, half);
        free(raw);

        assert(rot_picture_open(trunc, &pic, &src) != ROT_OK);
        assert(pic == (rot_picture *)(uintptr_t)0x1 && src.width == 77U);
    }
    free(px);
}

static pid_t spawn_peak_memory(const char *path, rot_image_format fmt, uint32_t w, uint32_t h, long max_rss_kb,
                               bool verify_open) {
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        gen_source gs = {.width = w, .height = h, .has_unseen = false};
        rot_row_source rs = {.width = w, .height = h, .has_unseen = false, .context = &gs, .read = gen_read};
        rot_status st = rot_picture_write(path, fmt, &rs);
        if (st != ROT_OK) {
            fprintf(stderr, "write failed for %ux%u fmt=%d: %s\n", w, h, (int)fmt, rot_status_name(st));
            _exit(2);
        }
        if (verify_open) {
            rot_picture *pic = NULL;
            rot_row_source opened = {0};
            st = rot_picture_open(path, &pic, &opened);
            if (st != ROT_OK || opened.width != w || opened.height != h) {
                fprintf(stderr, "open failed for %ux%u fmt=%d: %s\n", w, h, (int)fmt, rot_status_name(st));
                _exit(4);
            }
            uint8_t *want = malloc((size_t)w * 4U);
            uint8_t *got = malloc((size_t)w * 4U);
            assert(want != NULL && got != NULL);
            const uint32_t probe_rows[] = {h - 1U, 0U, h / 2U, 17U, h - 77U};
            for (size_t k = 0; k < sizeof probe_rows / sizeof *probe_rows; ++k) {
                assert(gen_read(&gs, probe_rows[k], 1U, want, (size_t)w * 4U) == ROT_OK);
                assert(opened.read(opened.context, probe_rows[k], 1U, got, (size_t)w * 4U) == ROT_OK);
                assert(memcmp(want, got, (size_t)w * 4U) == 0);
            }
            free(want);
            free(got);
            rot_picture_close(pic);
        }
        if (!ROT_UNDER_ASAN) {
            struct rusage ru;
            assert(getrusage(RUSAGE_SELF, &ru) == 0);
            if (ru.ru_maxrss > max_rss_kb) {
                fprintf(stderr, "RSS exceeded for %ux%u fmt=%d: %ld KB > %ld KB\n", w, h, (int)fmt, ru.ru_maxrss,
                        max_rss_kb);
                _exit(3);
            }
        }
        _exit(0);
    }
    return pid;
}

static void wait_child_ok(pid_t pid, const char *path) {
    int wstatus = 0;
    assert(waitpid(pid, &wstatus, 0) == pid);
    assert(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);
    (void)unlink(path);
}

static void test_peak_memory(const char *dir) {
    /* A JPEG XL file takes the same however long the page is. A PNG leaves 40 MiB for the live page under 100 MiB. */
    long cap_kb = 60L * 1024L;
    long jxl_cap_kb = 300L * 1024L;
    char p1[2048];
    char p2[2048];
    char p3[2048];
    char p4[2048];

    /* Balance the seven forked checks across two lanes (at most two children active at once). */
    assert(snprintf(p1, sizeof p1, "%s/mem_900x28000.jxl", dir) < (int)sizeof p1);
    assert(snprintf(p2, sizeof p2, "%s/mem_2500x40000.jxl", dir) < (int)sizeof p2);
    pid_t lane_a = spawn_peak_memory(p1, ROT_FMT_JXL, 900U, 28000U, jxl_cap_kb, false);
    pid_t lane_b = spawn_peak_memory(p2, ROT_FMT_JXL, 2500U, 40000U, jxl_cap_kb, false);
    wait_child_ok(lane_a, p1);

    assert(snprintf(p1, sizeof p1, "%s/mem_900x40000.jxl", dir) < (int)sizeof p1);
    lane_a = spawn_peak_memory(p1, ROT_FMT_JXL, 900U, 40000U, jxl_cap_kb, false);
    wait_child_ok(lane_a, p1);

    assert(snprintf(p3, sizeof p3, "%s/mem_900x5000.jxl", dir) < (int)sizeof p3);
    lane_a = spawn_peak_memory(p3, ROT_FMT_JXL, 900U, 5000U, 80L * 1024L, true);
    wait_child_ok(lane_b, p2);

    assert(snprintf(p4, sizeof p4, "%s/mem_2500x40000.png", dir) < (int)sizeof p4);
    lane_b = spawn_peak_memory(p4, ROT_FMT_PNG, 2500U, 40000U, cap_kb, false);
    wait_child_ok(lane_a, p3);

    assert(snprintf(p1, sizeof p1, "%s/mem_900x28000.png", dir) < (int)sizeof p1);
    lane_a = spawn_peak_memory(p1, ROT_FMT_PNG, 900U, 28000U, cap_kb, false);
    wait_child_ok(lane_a, p1);

    assert(snprintf(p3, sizeof p3, "%s/mem_900x5000.png", dir) < (int)sizeof p3);
    lane_a = spawn_peak_memory(p3, ROT_FMT_PNG, 900U, 5000U, cap_kb, true);
    wait_child_ok(lane_a, p3);
    wait_child_ok(lane_b, p4);
}

static void write_jxl_with_large_box(const char *path, uint32_t w, uint32_t h, const uint8_t *rgba) {
    JxlEncoder *enc = JxlEncoderCreate(NULL);
    assert(enc != NULL);
    assert(JxlEncoderUseBoxes(enc) == JXL_ENC_SUCCESS);

    size_t box_sz = 100U * 1024U;
    uint8_t *box = malloc(box_sz);
    assert(box != NULL);
    memset(box, 'X', box_sz);
    assert(JxlEncoderAddBox(enc, "xml ", box, box_sz, JXL_FALSE) == JXL_ENC_SUCCESS);
    free(box);

    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = w;
    info.ysize = h;
    info.bits_per_sample = 8;
    info.uses_original_profile = JXL_TRUE;
    info.num_color_channels = 3;
    assert(JxlEncoderSetBasicInfo(enc, &info) == JXL_ENC_SUCCESS);
    JxlColorEncoding ce;
    JxlColorEncodingSetToSRGB(&ce, JXL_FALSE);
    assert(JxlEncoderSetColorEncoding(enc, &ce) == JXL_ENC_SUCCESS);

    JxlEncoderFrameSettings *fs = JxlEncoderFrameSettingsCreate(enc, NULL);
    assert(JxlEncoderSetFrameLossless(fs, JXL_TRUE) == JXL_ENC_SUCCESS);
    assert(JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_EFFORT, 1) == JXL_ENC_SUCCESS);

    uint8_t *rgb = malloc((size_t)w * h * 3U);
    assert(rgb != NULL);
    for (size_t i = 0; i < (size_t)w * h; ++i) {
        rgb[i * 3U + 0U] = rgba[i * 4U + 0U];
        rgb[i * 3U + 1U] = rgba[i * 4U + 1U];
        rgb[i * 3U + 2U] = rgba[i * 4U + 2U];
    }
    JxlPixelFormat fmt = {.num_channels = 3U, .data_type = JXL_TYPE_UINT8, .endianness = JXL_NATIVE_ENDIAN};
    assert(JxlEncoderAddImageFrame(fs, &fmt, rgb, (size_t)w * h * 3U) == JXL_ENC_SUCCESS);
    free(rgb);
    JxlEncoderCloseInput(enc);

    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    uint8_t out[65536];
    JxlEncoderStatus st = JXL_ENC_NEED_MORE_OUTPUT;
    while (st == JXL_ENC_NEED_MORE_OUTPUT) {
        uint8_t *next = out;
        size_t avail = sizeof out;
        st = JxlEncoderProcessOutput(enc, &next, &avail);
        size_t produced = (size_t)(next - out);
        if (produced > 0U) {
            assert(fwrite(out, 1U, produced, fp) == produced);
        }
    }
    assert(st == JXL_ENC_SUCCESS);
    assert(fclose(fp) == 0);
    JxlEncoderDestroy(enc);
}

static void test_jxl_large_box_and_limits(const char *dir) {
    /* >64 KiB container metadata box before the codestream must decode cleanly. */
    uint32_t w = 64U;
    uint32_t h = 48U;
    uint8_t *px = make_pattern(w, h, false);
    char box_path[2048];
    assert(snprintf(box_path, sizeof box_path, "%s/large_box.jxl", dir) < (int)sizeof box_path);
    write_jxl_with_large_box(box_path, w, h, px);
    assert_picture_matches(box_path, w, h, px, false);
    (void)unlink(box_path);
    free(px);

    /* Huge JXL header (>4000000 width) must be rejected cleanly with ROT_ERR_OVERFLOW. */
    uint32_t huge_w = 4000001U;
    char huge_jxl[2048];
    assert(snprintf(huge_jxl, sizeof huge_jxl, "%s/huge_hdr.jxl", dir) < (int)sizeof huge_jxl);
    JxlEncoder *enc = JxlEncoderCreate(NULL);
    assert(enc != NULL);
    assert(JxlEncoderSetCodestreamLevel(enc, 10) == JXL_ENC_SUCCESS);
    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = huge_w;
    info.ysize = 1U;
    info.bits_per_sample = 8;
    info.uses_original_profile = JXL_TRUE;
    info.num_color_channels = 3;
    assert(JxlEncoderSetBasicInfo(enc, &info) == JXL_ENC_SUCCESS);
    JxlColorEncoding ce;
    JxlColorEncodingSetToSRGB(&ce, JXL_FALSE);
    assert(JxlEncoderSetColorEncoding(enc, &ce) == JXL_ENC_SUCCESS);
    JxlEncoderFrameSettings *fs = JxlEncoderFrameSettingsCreate(enc, NULL);
    assert(JxlEncoderSetFrameLossless(fs, JXL_TRUE) == JXL_ENC_SUCCESS);
    assert(JxlEncoderFrameSettingsSetOption(fs, JXL_ENC_FRAME_SETTING_EFFORT, 1) == JXL_ENC_SUCCESS);
    uint8_t *rgb = calloc(huge_w, 3U);
    assert(rgb != NULL);
    JxlPixelFormat fmt = {.num_channels = 3U, .data_type = JXL_TYPE_UINT8, .endianness = JXL_NATIVE_ENDIAN};
    assert(JxlEncoderAddImageFrame(fs, &fmt, rgb, (size_t)huge_w * 3U) == JXL_ENC_SUCCESS);
    free(rgb);
    JxlEncoderCloseInput(enc);
    FILE *fp = fopen(huge_jxl, "wb");
    assert(fp != NULL);
    uint8_t out[65536];
    JxlEncoderStatus st = JXL_ENC_NEED_MORE_OUTPUT;
    while (st == JXL_ENC_NEED_MORE_OUTPUT) {
        uint8_t *next = out;
        size_t avail = sizeof out;
        st = JxlEncoderProcessOutput(enc, &next, &avail);
        size_t produced = (size_t)(next - out);
        if (produced > 0U) {
            assert(fwrite(out, 1U, produced, fp) == produced);
        }
    }
    assert(st == JXL_ENC_SUCCESS);
    assert(fclose(fp) == 0);
    JxlEncoderDestroy(enc);

    rot_picture *pic = NULL;
    rot_row_source src = {0};
    assert(rot_picture_open(huge_jxl, &pic, &src) == ROT_ERR_OVERFLOW);
    assert(pic == NULL);
    (void)unlink(huge_jxl);
}

static void test_spilled_adam7_png(const char *dir) {
    /* 2048x2100 RGBA = 17.2 MiB (> 16 MiB spill threshold) with Adam7 interlacing. */
    uint32_t w = 2048U;
    uint32_t h = 2100U;
    char path[2048];
    assert(snprintf(path, sizeof path, "%s/spill_adam7.png", dir) < (int)sizeof path);

    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(png);
    assert(png != NULL && info != NULL);
    assert(!setjmp(png_jmpbuf(png)));
    png_init_io(png, fp);
    png_set_compression_level(png, 1);
    png_set_IHDR(png, info, w, h, 8, PNG_COLOR_TYPE_GRAY, PNG_INTERLACE_ADAM7, PNG_COMPRESSION_TYPE_DEFAULT,
                 PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);

    uint8_t *buf = malloc((size_t)w * h);
    png_bytep *rows = malloc((size_t)h * sizeof *rows);
    assert(buf != NULL && rows != NULL);
    for (uint32_t y = 0; y < h; ++y) {
        rows[y] = buf + (size_t)y * w;
        for (uint32_t x = 0; x < w; ++x) {
            rows[y][x] = (uint8_t)((x * 3U + y * 5U) & 255U);
        }
    }
    png_write_image(png, rows);
    png_write_end(png, NULL);
    png_destroy_write_struct(&png, &info);
    fclose(fp);
    free(rows);
    free(buf);

    rot_picture *pic = NULL;
    rot_row_source src = {0};
    assert(rot_picture_open(path, &pic, &src) == ROT_OK);
    assert(src.width == w && src.height == h && !src.has_unseen);

    uint8_t *got = malloc((size_t)w * 4U);
    assert(got != NULL);
    const uint32_t probe[] = {0U, 1U, 7U, 255U, 1024U, 2099U};
    for (size_t k = 0; k < sizeof probe / sizeof *probe; ++k) {
        uint32_t y = probe[k];
        assert(src.read(src.context, y, 1U, got, (size_t)w * 4U) == ROT_OK);
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t expect = (uint8_t)((x * 3U + y * 5U) & 255U);
            assert(got[(size_t)x * 4U + 0U] == expect && got[(size_t)x * 4U + 1U] == expect &&
                   got[(size_t)x * 4U + 2U] == expect && got[(size_t)x * 4U + 3U] == 255U);
        }
    }
    free(got);
    rot_picture_close(pic);
    (void)unlink(path);
}

typedef struct cancel_after_reads_ctx {
    uint32_t width;
    uint32_t height;
    const uint8_t *rgba;
    uint32_t rows_read;
    bool armed;
    bool cancel_now;
} cancel_after_reads_ctx;

static rot_status cancel_ctx_read(void *opaque, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    cancel_after_reads_ctx *c = opaque;
    size_t row_bytes = (size_t)c->width * 4U;
    for (uint32_t i = 0; i < rows; ++i) {
        memcpy(rgba + (size_t)i * stride, c->rgba + (size_t)(y + i) * row_bytes, row_bytes);
    }
    c->rows_read += rows;
    if (c->armed && y + rows >= c->height) {
        c->cancel_now = true;
    }
    return ROT_OK;
}

static bool cancel_ctx_poll(void *opaque) {
    const cancel_after_reads_ctx *c = opaque;
    return c->cancel_now;
}

static void test_write_cancel_preserves_target(const char *dir) {
    char sub[2048];
    assert(snprintf(sub, sizeof sub, "%s/cancel_dir", dir) < (int)sizeof sub);
    assert(mkdir(sub, 0755) == 0);

    uint32_t w = 128U;
    uint32_t h = 128U;
    uint8_t *px = make_pattern(w, h, false);
    const char *exts[2] = {"png", "jxl"};
    const rot_image_format fmts[2] = {ROT_FMT_PNG, ROT_FMT_JXL};

    for (size_t f = 0; f < 2U; ++f) {
        char path[2048];
        assert(snprintf(path, sizeof path, "%s/target.%s", sub, exts[f]) < (int)sizeof path);
        write_bytes(path, (const uint8_t *)"ORIGINAL", 8U);

        /* Arm cancellation right after the final row is read so the pre-rename check aborts. */
        cancel_after_reads_ctx cctx = {.width = w, .height = h, .rgba = px, .armed = true};
        rot_row_source rs = {.width = w, .height = h, .has_unseen = false, .context = &cctx, .read = cancel_ctx_read};
        assert(rot_picture_write_cancel(path, fmts[f], &rs, cancel_ctx_poll, &cctx) == ROT_ERR_CANCELLED);

        FILE *fp = fopen(path, "rb");
        assert(fp != NULL);
        char got[16] = {0};
        assert(fread(got, 1U, sizeof got, fp) == 8U);
        fclose(fp);
        assert(memcmp(got, "ORIGINAL", 8U) == 0);
        (void)unlink(path);
    }
    assert(count_dir_entries(sub) == 0U);
    free(px);
}

typedef struct lone_poll {
    gen_source rows;
    atomic_int inside;
    atomic_int asked;
    atomic_bool overlapped;
} lone_poll;

static bool poll_alone(void *opaque) {
    lone_poll *poll = opaque;
    if (atomic_fetch_add(&poll->inside, 1) != 0) {
        atomic_store(&poll->overlapped, true);
    }
    atomic_fetch_add(&poll->asked, 1);
    const struct timespec moment = {.tv_nsec = 200000};
    (void)nanosleep(&moment, NULL);
    atomic_fetch_sub(&poll->inside, 1);
    return false;
}

/* A caller's cancel function need not be safe to run twice at once, however many threads write the picture. */
static void test_cancel_is_asked_by_one_thread_at_a_time(const char *dir) {
    lone_poll poll = {.rows = {.width = 2560U, .height = 1440U}};
    rot_row_source rs = {.width = 2560U, .height = 1440U, .context = &poll.rows, .read = gen_read};
    char path[2048];
    assert(snprintf(path, sizeof path, "%s/polled.jxl", dir) < (int)sizeof path);
    assert(rot_picture_write_cancel(path, ROT_FMT_JXL, &rs, poll_alone, &poll) == ROT_OK);
    assert(atomic_load(&poll.asked) > 2 && !atomic_load(&poll.overlapped));
    (void)unlink(path);
}

static void test_jxl_band_cache_efficiency(const char *dir) {
    uint32_t w = 1024U;
    uint32_t h = 256U;
    uint8_t *px = make_pattern(w, h, false);
    cancel_after_reads_ctx cctx = {.width = w, .height = h, .rgba = px};
    rot_row_source rs = {.width = w, .height = h, .has_unseen = false, .context = &cctx, .read = cancel_ctx_read};

    char path[2048];
    assert(snprintf(path, sizeof path, "%s/band_cache.jxl", dir) < (int)sizeof path);
    assert(rot_picture_write(path, ROT_FMT_JXL, &rs) == ROT_OK);
    /* Without band caching, 8 horizontal 128px tiles would read 8 * 256 = 2048 rows. */
    assert(cctx.rows_read <= h * 2U);
    assert_picture_matches(path, w, h, px, false);
    (void)unlink(path);
    free(px);
}

static void test_permissions_and_enospc(const char *dir) {
    /* Verify output permissions respect umask (not stuck at 0600). */
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        umask(0022);
        uint8_t *px = make_pattern(64U, 64U, false);
        mem_source ms = {.width = 64U, .height = 64U, .rgba = px};
        rot_row_source rs = {.width = 64U, .height = 64U, .has_unseen = false, .context = &ms, .read = mem_read};
        char p_png[2048];
        char p_jxl[2048];
        assert(snprintf(p_png, sizeof p_png, "%s/perm.png", dir) < (int)sizeof p_png);
        assert(snprintf(p_jxl, sizeof p_jxl, "%s/perm.jxl", dir) < (int)sizeof p_jxl);
        assert(rot_picture_write(p_png, ROT_FMT_PNG, &rs) == ROT_OK);
        assert(rot_picture_write(p_jxl, ROT_FMT_JXL, &rs) == ROT_OK);
        struct stat sb_png;
        struct stat sb_jxl;
        assert(stat(p_png, &sb_png) == 0 && (sb_png.st_mode & 0777) == 0644);
        assert(stat(p_jxl, &sb_jxl) == 0 && (sb_jxl.st_mode & 0777) == 0644);
        (void)unlink(p_png);
        (void)unlink(p_jxl);

        /* A private mask holds with a single descriptor left, too. */
        umask(0077);
        int next = dup(STDERR_FILENO);
        assert(next >= 0 && close(next) == 0);
        struct rlimit few = {.rlim_cur = (rlim_t)next + 1U, .rlim_max = (rlim_t)next + 1U};
        assert(setrlimit(RLIMIT_NOFILE, &few) == 0);
        assert(rot_picture_write(p_png, ROT_FMT_PNG, &rs) == ROT_OK);
        assert(stat(p_png, &sb_png) == 0 && (sb_png.st_mode & 0777) == 0600);
        (void)unlink(p_png);
        free(px);
        _exit(0);
    }
    int wstatus = 0;
    assert(waitpid(pid, &wstatus, 0) == pid);
    assert(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);

    /* Verify EFBIG/ENOSPC write failure returns ROT_ERR_NO_SPACE and leaves zero temp files. */
    char sub[2048];
    assert(snprintf(sub, sizeof sub, "%s/nospace", dir) < (int)sizeof sub);
    assert(mkdir(sub, 0755) == 0);
    pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        signal(SIGXFSZ, SIG_IGN);
        struct rlimit rl = {.rlim_cur = 4096U, .rlim_max = 4096U};
        assert(setrlimit(RLIMIT_FSIZE, &rl) == 0);
        uint8_t *px = make_pattern(256U, 256U, false);
        mem_source ms = {.width = 256U, .height = 256U, .rgba = px};
        rot_row_source rs = {.width = 256U, .height = 256U, .has_unseen = false, .context = &ms, .read = mem_read};
        char p_png[2048];
        char p_jxl[2048];
        assert(snprintf(p_png, sizeof p_png, "%s/full.png", sub) < (int)sizeof p_png);
        assert(snprintf(p_jxl, sizeof p_jxl, "%s/full.jxl", sub) < (int)sizeof p_jxl);
        assert(rot_picture_write(p_png, ROT_FMT_PNG, &rs) == ROT_ERR_NO_SPACE);
        assert(rot_picture_write(p_jxl, ROT_FMT_JXL, &rs) == ROT_ERR_NO_SPACE);
        free(px);
        _exit(0);
    }
    assert(waitpid(pid, &wstatus, 0) == pid);
    assert(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);
    assert(count_dir_entries(sub) == 0U);
}

int main(void) {
    char dir[1024];
    make_work_dir(dir, sizeof dir);

    test_peak_memory(dir);
    test_format_selection(dir);
    test_roundtrips_and_edges(dir);
    test_failing_source_leaves_no_file(dir);
    test_external_png_variants_and_spill(dir);
    test_spilled_center_first_jxl(dir);
    test_foreign_jxl(dir);
    test_jxl_large_box_and_limits(dir);
    test_spilled_adam7_png(dir);
    test_write_cancel_preserves_target(dir);
    test_cancel_is_asked_by_one_thread_at_a_time(dir);
    test_jxl_band_cache_efficiency(dir);
    test_permissions_and_enospc(dir);
    test_strips(dir);
    test_malformed_files(dir);

    remove_dir_contents(dir);
    (void)rmdir(dir);
    return 0;
}
