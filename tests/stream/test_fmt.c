#define _GNU_SOURCE

#include "../work_count.h"
#include "overlay_geom.h"
#include "screen_stream_fmt.h"

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wayland-client-protocol.h>

static void test_endpoint_geometry_spanning_seam(void) {
    const rot_pixel_grid grid = {.scale_x = 1.5, .scale_y = 1.5};
    rot_rect region = {.x = 1277, .y = 10, .width = 6U, .height = 20U};
    uint32_t dst_w = 0U;
    uint32_t dst_h = 0U;
    bool ok = rot_stream_region_pixels(region, &grid, &dst_w, &dst_h);
    assert(ok && dst_w == 9U && dst_h == 30U);

    rot_slot_geom left = {0};
    rot_slot_geom right = {0};
    ok = rot_stream_compute_slot_geom(region, 0, 0, 1280, 720, 1920U, 1080U, &grid, &left);
    assert(ok);
    ok = rot_stream_compute_slot_geom(region, 1280, 0, 1280, 720, 1920U, 1080U, &grid, &right);
    assert(ok);

    assert(left.src_x0 == 1916 && left.dst_x0 == 0 && left.slice_w == 4U);
    assert(right.src_x0 == 0 && right.dst_x0 == 4 && right.slice_w == 5U);
    assert((uint32_t)left.dst_x0 + left.slice_w == (uint32_t)right.dst_x0);
    assert((uint32_t)right.dst_x0 + right.slice_w == dst_w);
    assert((uint32_t)left.src_x0 + left.slice_w <= 1920U);
    assert((uint32_t)right.src_x0 + right.slice_w <= 1920U);
}

static void test_endpoint_geometry_edge_zero_copy(void) {
    const rot_pixel_grid grid = {.scale_x = 1.5, .scale_y = 1.5};
    rot_rect region = {.x = 1, .y = 0, .width = 1279U, .height = 720U};
    uint32_t dst_w = 0U;
    uint32_t dst_h = 0U;
    bool ok = rot_stream_region_pixels(region, &grid, &dst_w, &dst_h);
    assert(ok && dst_w == 1918U && dst_h == 1080U);

    rot_slot_geom g = {0};
    ok = rot_stream_compute_slot_geom(region, 0, 0, 1280, 720, 1920U, 1080U, &grid, &g);
    assert(ok);
    assert(g.src_x0 == 2 && g.src_y0 == 0);
    assert(g.dst_x0 == 0 && g.dst_y0 == 0);
    assert(g.slice_w == dst_w && g.slice_h == dst_h);
    assert((uint64_t)g.src_x0 + (uint64_t)dst_w == 1920U);
}

static void test_endpoint_geometry_negative_and_invalid(void) {
    const rot_pixel_grid grid = {.x = -1280, .y = -720, .scale_x = 1.5, .scale_y = 1.5};
    rot_rect neg = {.x = -3, .y = -3, .width = 6U, .height = 6U};
    uint32_t dst_w = 0U;
    uint32_t dst_h = 0U;
    bool ok = rot_stream_region_pixels(neg, &grid, &dst_w, &dst_h);
    assert(ok && dst_w == 9U && dst_h == 9U);

    rot_slot_geom left = {0};
    rot_slot_geom right = {0};
    ok = rot_stream_compute_slot_geom(neg, -1280, -720, 1280, 720, 1920U, 1080U, &grid, &left);
    assert(ok);
    ok = rot_stream_compute_slot_geom(neg, 0, -720, 1280, 720, 1920U, 1080U, &grid, &right);
    assert(ok);
    assert(left.dst_x0 == 0 && left.slice_w == 4U);
    assert(right.dst_x0 == 4 && right.slice_w == 5U);

    const rot_pixel_grid unit = {.scale_x = 1.0, .scale_y = 1.0};
    const rot_pixel_grid zero = {0};
    const rot_pixel_grid nan_grid = {.scale_x = NAN, .scale_y = NAN};
    const rot_pixel_grid twice = {.scale_x = 2.0, .scale_y = 2.0};
    uint32_t bad_w = 0U;
    uint32_t bad_h = 0U;
    assert(!rot_stream_region_pixels((rot_rect){.x = 0, .y = 0, .width = 0U, .height = 10U}, &unit, &bad_w, &bad_h));
    assert(!rot_stream_region_pixels((rot_rect){.x = 0, .y = 0, .width = 10U, .height = 10U}, &zero, &bad_w, &bad_h));
    assert(
        !rot_stream_region_pixels((rot_rect){.x = 0, .y = 0, .width = 10U, .height = 10U}, &nan_grid, &bad_w, &bad_h));
    assert(!rot_stream_region_pixels((rot_rect){.x = 0, .y = 0, .width = UINT32_MAX, .height = 10U}, &twice, &bad_w,
                                     &bad_h));
}

/* The pixels of an output are the same wherever the layout puts it. */
static void test_geometry_ignores_the_position(void) {
    static const struct {
        int32_t logical;
        uint32_t pixels;
    } sizes[] = {{1280, 1920U}, {2048, 2560U}, {1600, 1760U}, {2400, 2560U}, {960, 1920U}, {911, 1366U}};
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
        const int32_t size = sizes[i].logical;
        const uint32_t pixels = sizes[i].pixels;
        const double scale = (double)pixels / (double)size;
        for (int32_t local = 95; local < 115; ++local) {
            rot_slot_geom home = {0};
            for (int32_t at = -size - 7; at <= size + 7; at += 7) {
                const rot_pixel_grid grid = {.x = at, .y = at, .scale_x = scale, .scale_y = scale};
                rot_rect region = {.x = at + local, .y = at + local, .width = 321U, .height = 241U};
                uint32_t w = 0U;
                uint32_t h = 0U;
                rot_slot_geom g = {0};
                assert(rot_stream_region_pixels(region, &grid, &w, &h));
                assert(rot_stream_compute_slot_geom(region, at, at, size, size, pixels, pixels, &grid, &g));
                assert(g.slice_w == w && g.slice_h == h && g.dst_x0 == 0 && g.dst_y0 == 0);
                home = at == -size - 7 ? g : home;
                assert(memcmp(&g, &home, sizeof g) == 0);

                /* Every way to round the edges of what is asked for gives the same pixels, and they hold the slice. */
                rot_grab got = rot_stream_grab(&g, size, size, pixels, pixels);
                const double from = (double)got.x * scale;
                const double to = (double)(got.x + got.w) * scale;
                assert(floor(from + 1e-6) >= ceil(from - 1e-6) && floor(to + 1e-6) >= ceil(to - 1e-6));
                assert(got.px == (uint32_t)llround(from) && got.px + got.pw == (uint32_t)llround(to));
                assert(got.px <= (uint32_t)g.src_x0 && got.px + got.pw >= (uint32_t)g.src_x0 + g.slice_w);
                assert(got.px + got.pw <= pixels && (size == 911 || got.w < 321 + 40));
            }
        }
    }

    const rot_pixel_grid grid = {.x = 1, .scale_x = 1.5, .scale_y = 1.5};
    rot_slot_geom g = {0};
    assert(rot_stream_compute_slot_geom((rot_rect){.x = 102, .y = 50, .width = 321U, .height = 241U}, 1, 0, 1280, 720,
                                        1920U, 1080U, &grid, &g));
    assert(g.src_x0 == 152 && g.slice_w == 481U && g.src_y0 == 75 && g.slice_h == 362U);
}

/* A second output half a pixel off the grid of the first still fills every row of the picture. */
static void test_geometry_of_a_shifted_neighbour(void) {
    const rot_pixel_grid grid = {.scale_x = 1.5, .scale_y = 1.5};
    for (int32_t y = 101; y < 140; ++y) {
        for (uint32_t height = 1U; height < 9U; ++height) {
            rot_rect region = {.x = 1277, .y = y, .width = 6U, .height = height};
            uint32_t w = 0U;
            uint32_t h = 0U;
            rot_slot_geom left = {0};
            rot_slot_geom right = {0};
            assert(rot_stream_region_pixels(region, &grid, &w, &h));
            assert(rot_stream_compute_slot_geom(region, 0, 0, 1280, 720, 1920U, 1080U, &grid, &left));
            assert(rot_stream_compute_slot_geom(region, 1280, 101, 1280, 720, 1920U, 1080U, &grid, &right));
            assert(left.dst_x0 == 0 && (uint32_t)right.dst_x0 == left.slice_w && left.slice_w + right.slice_w == w);
            assert(left.dst_y0 == 0 && right.dst_y0 == 0 && left.slice_h == h && right.slice_h == h);
            /* Nothing outside of what the region covers there, not even in part. */
            int32_t top = (y - 101) * 3;
            int32_t bottom = top + (int32_t)height * 3;
            assert(right.src_y0 >= top / 2 && right.src_y0 + (int32_t)h <= (bottom + 1) / 2);
            rot_grab got = rot_stream_grab(&right, 1280, 720, 1920U, 1080U);
            assert(got.py <= (uint32_t)right.src_y0 && got.py + got.ph >= (uint32_t)right.src_y0 + h);
        }
    }
}

/* Beside a sharper output one of scale 1 is stretched, and the slices still meet without a gap. */
static void test_geometry_of_mixed_scales(void) {
    const rot_pixel_grid grid = {.scale_x = 1.25, .scale_y = 1.25};
    for (int32_t x = 1900; x < 1910; ++x) {
        rot_rect region = {.x = x, .y = 101, .width = 401U, .height = 303U};
        uint32_t w = 0U;
        uint32_t h = 0U;
        rot_slot_geom left = {0};
        rot_slot_geom right = {0};
        assert(rot_stream_region_pixels(region, &grid, &w, &h));
        assert(rot_stream_compute_slot_geom(region, 0, 0, 2048, 1152, 2560U, 1440U, &grid, &left));
        assert(rot_stream_compute_slot_geom(region, 2048, 0, 2560, 1440, 2560U, 1440U, &grid, &right));
        assert(left.src_w == left.slice_w && left.src_h == left.slice_h && left.slice_h == h);
        assert(left.dst_x0 == 0 && (uint32_t)right.dst_x0 == left.slice_w && left.slice_w + right.slice_w == w);
        assert(right.dst_y0 == 0 && right.slice_h == h);
        assert(right.src_x0 == 0 && right.src_y0 == 101 && right.src_h == 303U);
        assert(right.src_w == 401U - (uint32_t)(2048 - x));
        rot_grab got = rot_stream_grab(&right, 2560, 1440, 2560U, 1440U);
        assert(got.px == 0U && got.py == 101U && got.pw == right.src_w && got.ph == 303U);
    }
    /* Flat colours stay as they are, and nothing outside the row is read. */
    uint8_t row[2 * 4], out[5 * 4];
    memset(row, 255, 4);
    memset(row + 4, 7, 4);
    rot_stretch_row(row, row, 77U, 2U, 5U, out);
    assert(out[0] == 255U && out[3] == 255U && out[16] == 7U && out[8] == 131U);
    assert(rot_stretch_at(0U, 5U, 2U) == 0U && rot_stretch_at(4U, 5U, 2U) == 256U);
}

/* Two outputs of nominally the same scale, whose logical sizes round apart. */
static void test_geometry_of_a_neighbour_with_another_ratio(void) {
    const rot_pixel_grid grid = {.scale_x = 1920.0 / 1097.0, .scale_y = 1080.0 / 617.0};
    const double own = 720.0 / 411.0;
    for (int32_t y = 1; y < 360; ++y) {
        rot_slot_geom g = {0};
        assert(rot_stream_compute_slot_geom((rot_rect){.x = 1070, .y = y + 1, .width = 50U, .height = 43U}, 1097, 1,
                                            731, 411, 1280U, 720U, &grid, &g));
        assert(g.src_y0 >= (int32_t)floor(y * own) && g.src_y0 + (int32_t)g.slice_h <= (int32_t)ceil((y + 43) * own));
    }
}

static void test_transforms_and_damage_overflow(void) {
    uint32_t bw = 16U;
    uint32_t bh = 10U;
    rot_damage_rect dmg = {.x = 3, .y = 2, .w = 5, .h = 4};

    for (int32_t tr = WL_OUTPUT_TRANSFORM_NORMAL; tr <= WL_OUTPUT_TRANSFORM_FLIPPED_270; ++tr) {
        bool swap = rot_transform_swaps_axes(tr);
        uint32_t uw = swap ? bh : bw;
        uint32_t uh = swap ? bw : bh;

        int64_t ox0 = 0;
        int64_t oy0 = 0;
        int64_t ox1 = 0;
        int64_t oy1 = 0;
        rot_transform_damage_to_upright(dmg, bw, bh, tr, &ox0, &oy0, &ox1, &oy1);
        assert(ox0 >= 0 && oy0 >= 0 && ox1 <= (int64_t)uw && oy1 <= (int64_t)uh);
        assert((ox1 - ox0) * (oy1 - oy0) == (int64_t)dmg.w * (int64_t)dmg.h);

        for (uint32_t uy = 0U; uy < uh; ++uy) {
            for (uint32_t ux = 0U; ux < uw; ++ux) {
                uint32_t sx = 0U;
                uint32_t sy = 0U;
                rot_transform_inverse_pixel(ux, uy, bw, bh, tr, &sx, &sy);
                assert(sx < bw && sy < bh);
                bool in_src = (int32_t)sx >= dmg.x && (int32_t)sx < dmg.x + dmg.w && (int32_t)sy >= dmg.y &&
                              (int32_t)sy < dmg.y + dmg.h;
                bool in_up = (int64_t)ux >= ox0 && (int64_t)ux < ox1 && (int64_t)uy >= oy0 && (int64_t)uy < oy1;
                assert(in_src == in_up);
            }
        }

        rot_damage_rect huge = {.x = 4, .y = 2, .w = INT32_MAX, .h = INT32_MAX};
        rot_transform_damage_to_upright(huge, bw, bh, tr, &ox0, &oy0, &ox1, &oy1);
        assert(ox0 >= 0 && oy0 >= 0 && ox1 <= (int64_t)uw && oy1 <= (int64_t)uh);
        assert((ox1 - ox0) * (oy1 - oy0) == (int64_t)(bw - 4U) * (int64_t)(bh - 2U));

        rot_damage_rect full = {.x = 0, .y = 0, .w = INT32_MAX, .h = INT32_MAX};
        rot_transform_damage_to_upright(full, bw, bh, tr, &ox0, &oy0, &ox1, &oy1);
        assert(ox0 == 0 && oy0 == 0 && ox1 == (int64_t)uw && oy1 == (int64_t)uh);
    }
}

static void test_sdr_8_and_10bit_formats(void) {
    rot_color_desc sdr = {.tf = ROT_COLOR_TF_SRGB, .primaries = ROT_COLOR_PRIM_BT709};
    uint8_t dst[8] = {0};

    const uint8_t xrgb[8] = {10, 20, 30, 0, 40, 50, 60, 128};
    rot_shm_convert_row(xrgb, 2U, WL_SHM_FORMAT_XRGB8888, sdr, dst);
    assert(dst[0] == 30 && dst[1] == 20 && dst[2] == 10 && dst[3] == 255);
    assert(dst[4] == 60 && dst[5] == 50 && dst[6] == 40 && dst[7] == 255);

    rot_shm_convert_row(xrgb, 2U, WL_SHM_FORMAT_ARGB8888, sdr, dst);
    assert(dst[0] == 30 && dst[1] == 20 && dst[2] == 10 && dst[3] == 255);

    const uint8_t xbgr[4] = {11, 22, 33, 44};
    rot_shm_convert_row(xbgr, 1U, WL_SHM_FORMAT_XBGR8888, sdr, dst);
    assert(dst[0] == 11 && dst[1] == 22 && dst[2] == 33 && dst[3] == 255);
    rot_shm_convert_row(xbgr, 1U, WL_SHM_FORMAT_ABGR8888, sdr, dst);
    assert(dst[0] == 11 && dst[1] == 22 && dst[2] == 33 && dst[3] == 255);

    const uint8_t rgbx[4] = {99, 30, 20, 10};
    rot_shm_convert_row(rgbx, 1U, WL_SHM_FORMAT_RGBX8888, sdr, dst);
    assert(dst[0] == 10 && dst[1] == 20 && dst[2] == 30 && dst[3] == 255);
    rot_shm_convert_row(rgbx, 1U, WL_SHM_FORMAT_RGBA8888, sdr, dst);
    assert(dst[0] == 10 && dst[1] == 20 && dst[2] == 30 && dst[3] == 255);

    const uint8_t bgrx[4] = {99, 10, 20, 30};
    rot_shm_convert_row(bgrx, 1U, WL_SHM_FORMAT_BGRX8888, sdr, dst);
    assert(dst[0] == 10 && dst[1] == 20 && dst[2] == 30 && dst[3] == 255);
    rot_shm_convert_row(bgrx, 1U, WL_SHM_FORMAT_BGRA8888, sdr, dst);
    assert(dst[0] == 10 && dst[1] == 20 && dst[2] == 30 && dst[3] == 255);

    const uint8_t rgb24[6] = {30, 20, 10, 60, 50, 40};
    rot_shm_convert_row(rgb24, 2U, WL_SHM_FORMAT_RGB888, sdr, dst);
    assert(dst[0] == 10 && dst[1] == 20 && dst[2] == 30 && dst[3] == 255);
    assert(dst[4] == 40 && dst[5] == 50 && dst[6] == 60 && dst[7] == 255);

    rot_shm_convert_row(rgb24, 2U, WL_SHM_FORMAT_BGR888, sdr, dst);
    assert(dst[0] == 30 && dst[1] == 20 && dst[2] == 10 && dst[3] == 255);
    assert(dst[4] == 60 && dst[5] == 50 && dst[6] == 40 && dst[7] == 255);

    /* 10-bit rounding: (3*255+511)/1023 = 1, (511*255+511)/1023 = 127, (512*255+511)/1023 = 128, 1023 -> 255. */
    uint32_t p_xrgb10[2] = {
        (3U << 20U) | (511U << 10U) | 512U,
        (1023U << 20U) | (0U << 10U) | 2U,
    };
    uint8_t raw10[8];
    memcpy(raw10, p_xrgb10, sizeof raw10);
    rot_shm_convert_row(raw10, 2U, WL_SHM_FORMAT_XRGB2101010, sdr, dst);
    assert(dst[0] == 1 && dst[1] == 127 && dst[2] == 128 && dst[3] == 255);
    assert(dst[4] == 255 && dst[5] == 0 && dst[6] == 0 && dst[7] == 255);
    rot_shm_convert_row(raw10, 2U, WL_SHM_FORMAT_ARGB2101010, sdr, dst);
    assert(dst[0] == 1 && dst[1] == 127 && dst[2] == 128 && dst[3] == 255);

    uint32_t p_xbgr10 = (512U << 20U) | (511U << 10U) | 3U;
    memcpy(raw10, &p_xbgr10, 4U);
    rot_shm_convert_row(raw10, 1U, WL_SHM_FORMAT_XBGR2101010, sdr, dst);
    assert(dst[0] == 1 && dst[1] == 127 && dst[2] == 128 && dst[3] == 255);
    rot_shm_convert_row(raw10, 1U, WL_SHM_FORMAT_ABGR2101010, sdr, dst);
    assert(dst[0] == 1 && dst[1] == 127 && dst[2] == 128 && dst[3] == 255);
}

static void test_16bit_int_and_fp16(void) {
    rot_color_desc sdr = {.tf = ROT_COLOR_TF_SRGB, .primaries = ROT_COLOR_PRIM_BT709};
    uint8_t dst[8] = {0};

    uint16_t u16_px[8] = {0U, 128U, 129U, 65535U, 32767U, 32768U, 65535U, 0U};
    uint8_t raw16[16];
    memcpy(raw16, u16_px, sizeof raw16);
    rot_shm_convert_row(raw16, 2U, WL_SHM_FORMAT_ABGR16161616, sdr, dst);
    assert(dst[0] == 0 && dst[1] == 0 && dst[2] == 1 && dst[3] == 255);
    assert(dst[4] == 127 && dst[5] == 128 && dst[6] == 255 && dst[7] == 255);
    rot_shm_convert_row(raw16, 2U, WL_SHM_FORMAT_XBGR16161616, sdr, dst);
    assert(dst[0] == 0 && dst[1] == 0 && dst[2] == 1 && dst[3] == 255);
    assert(dst[4] == 127 && dst[5] == 128 && dst[6] == 255 && dst[7] == 255);

    assert(rot_fp16_to_float(0x0000U) == 0.0f);
    assert(rot_fp16_to_float(0x8000U) == 0.0f);
    assert(fabsf(rot_fp16_to_float(0x3C00U) - 1.0f) < 1e-6f);
    assert(fabsf(rot_fp16_to_float(0x3800U) - 0.5f) < 1e-6f);
    assert(fabsf(rot_fp16_to_float(0xC000U) - (-2.0f)) < 1e-6f);
    assert(fabsf(rot_fp16_to_float(0x7BFFU) - 65504.0f) < 1e-2f);
    assert(fabsf(rot_fp16_to_float(0x0001U) - ldexpf(1.0f, -24)) < 1e-12f);
    assert(fabsf(rot_fp16_to_float(0x03FFU) - ldexpf(1023.0f, -24)) < 1e-10f);
    assert(isinf(rot_fp16_to_float(0x7C00U)) && rot_fp16_to_float(0x7C00U) > 0.0f);
    assert(isinf(rot_fp16_to_float(0xFC00U)) && rot_fp16_to_float(0xFC00U) < 0.0f);
    assert(isnan(rot_fp16_to_float(0x7E00U)));

    /* Pixel 0: 0.0, 0.5, 1.0; Pixel 1: -1.0 (clamped 0), NaN (clamped 0), +Inf (clamped 255). */
    uint16_t fp16_px[8] = {0x0000U, 0x3800U, 0x3C00U, 0x3C00U, 0xBC00U, 0x7E00U, 0x7C00U, 0x3C00U};
    memcpy(raw16, fp16_px, sizeof raw16);
    rot_shm_convert_row(raw16, 2U, WL_SHM_FORMAT_ABGR16161616F, sdr, dst);
    assert(dst[0] == 0 && dst[1] == 128 && dst[2] == 255 && dst[3] == 255);
    assert(dst[4] == 0 && dst[5] == 0 && dst[6] == 255 && dst[7] == 255);
    rot_shm_convert_row(raw16, 2U, WL_SHM_FORMAT_XBGR16161616F, sdr, dst);
    assert(dst[0] == 0 && dst[1] == 128 && dst[2] == 255 && dst[3] == 255);
    assert(dst[4] == 0 && dst[5] == 0 && dst[6] == 255 && dst[7] == 255);

    assert(!rot_shm_format_is_direct(WL_SHM_FORMAT_ABGR16161616));
    assert(!rot_shm_format_is_direct(WL_SHM_FORMAT_ABGR16161616F));
    assert(rot_shm_format_bpp(WL_SHM_FORMAT_ABGR16161616) == 8U);
    assert(rot_shm_format_bpp(WL_SHM_FORMAT_ABGR16161616F) == 8U);
    assert(rot_shm_format_rank_for_color(WL_SHM_FORMAT_XBGR16161616F,
                                         (rot_color_desc){.tf = ROT_COLOR_TF_PQ, .primaries = ROT_COLOR_PRIM_BT2020}) <
           rot_shm_format_rank_for_color(WL_SHM_FORMAT_XRGB8888,
                                         (rot_color_desc){.tf = ROT_COLOR_TF_PQ, .primaries = ROT_COLOR_PRIM_BT2020}));
}

static void test_hdr_tone_mapping(void) {
    uint8_t px[4] = {0};

    /* scRGB linear: black=0, mid-gray 0.18->118, SDR white 1.0 preserved brightly, HDR highlights monotonic. */
    rot_color_desc lin = {.tf = ROT_COLOR_TF_LINEAR, .primaries = ROT_COLOR_PRIM_BT709};
    rot_hdr_rgb_to_srgb8(0.0f, 0.0f, 0.0f, lin, px);
    assert(px[0] == 0 && px[1] == 0 && px[2] == 0 && px[3] == 255);
    rot_hdr_rgb_to_srgb8(0.18f, 0.18f, 0.18f, lin, px);
    assert(px[0] == px[1] && px[1] == px[2] && px[0] >= 117 && px[0] <= 119);
    rot_hdr_rgb_to_srgb8(1.0f, 1.0f, 1.0f, lin, px);
    uint8_t sdr_white = px[0];
    assert(px[0] == px[1] && px[1] == px[2] && sdr_white >= 240 && sdr_white <= 250);
    rot_hdr_rgb_to_srgb8(4.0f, 4.0f, 4.0f, lin, px);
    uint8_t hdr_4x = px[0];
    rot_hdr_rgb_to_srgb8(20.0f, 20.0f, 20.0f, lin, px);
    uint8_t hdr_20x = px[0];
    assert(hdr_4x > sdr_white && hdr_20x >= hdr_4x);

    /* PQ (ST 2084): 203 nits reference white (~0.580689 PQ code) matches SDR white, 1000..10000 nits roll off. */
    rot_color_desc pq = {.tf = ROT_COLOR_TF_PQ, .primaries = ROT_COLOR_PRIM_BT2020};
    rot_hdr_rgb_to_srgb8(0.0f, 0.0f, 0.0f, pq, px);
    assert(px[0] == 0 && px[1] == 0 && px[2] == 0);
    rot_hdr_rgb_to_srgb8(0.580689f, 0.580689f, 0.580689f, pq, px);
    assert(px[0] == px[1] && px[1] == px[2]);
    assert(abs((int)px[0] - (int)sdr_white) <= 1);
    rot_hdr_rgb_to_srgb8(0.7518f, 0.7518f, 0.7518f, pq, px); /* ~1000 nits */
    uint8_t pq_1k = px[0];
    assert(px[0] == px[1] && px[1] == px[2] && pq_1k > sdr_white);
    rot_hdr_rgb_to_srgb8(1.0f, 1.0f, 1.0f, pq, px); /* 10000 nits */
    assert(px[0] == px[1] && px[1] == px[2] && px[0] >= pq_1k);

    /* HLG (ARIB STD-B67): 75% signal = 203 nits SDR white, 100% = 1000 nits highlight. */
    rot_color_desc hlg = {.tf = ROT_COLOR_TF_HLG, .primaries = ROT_COLOR_PRIM_BT2020};
    rot_hdr_rgb_to_srgb8(0.0f, 0.0f, 0.0f, hlg, px);
    assert(px[0] == 0 && px[1] == 0 && px[2] == 0);
    rot_hdr_rgb_to_srgb8(0.75f, 0.75f, 0.75f, hlg, px);
    assert(px[0] == px[1] && px[1] == px[2]);
    assert(abs((int)px[0] - (int)sdr_white) <= 1);
    rot_hdr_rgb_to_srgb8(1.0f, 1.0f, 1.0f, hlg, px);
    assert(px[0] == px[1] && px[1] == px[2] && px[0] > sdr_white);

    /* BT.2020 -> BT.709 primaries: neutral stays neutral, primaries stay dominant without hue inversion. */
    rot_color_desc bt2020_lin = {.tf = ROT_COLOR_TF_LINEAR, .primaries = ROT_COLOR_PRIM_BT2020};
    rot_hdr_rgb_to_srgb8(0.5f, 0.5f, 0.5f, bt2020_lin, px);
    assert(px[0] == px[1] && px[1] == px[2] && px[0] >= 187 && px[0] <= 189);
    rot_hdr_rgb_to_srgb8(0.5f, 0.05f, 0.05f, bt2020_lin, px);
    assert(px[0] > px[1] && px[0] > px[2]);
    rot_hdr_rgb_to_srgb8(0.05f, 0.5f, 0.05f, bt2020_lin, px);
    assert(px[1] > px[0] && px[1] > px[2]);
    rot_hdr_rgb_to_srgb8(0.05f, 0.05f, 0.5f, bt2020_lin, px);
    assert(px[2] > px[0] && px[2] > px[1]);

    /* End-to-end FP16 HDR row conversion through rot_shm_convert_row. */
    uint16_t hdr_fp16[4] = {0x3C00U, 0x3C00U, 0x3C00U, 0x3C00U}; /* (1.0, 1.0, 1.0) linear */
    uint8_t raw[8];
    memcpy(raw, hdr_fp16, sizeof raw);
    rot_shm_convert_row(raw, 1U, WL_SHM_FORMAT_ABGR16161616F, lin, px);
    assert(px[0] == sdr_white && px[1] == sdr_white && px[2] == sdr_white && px[3] == 255);
}

static float reference_linear(float e, rot_color_tf tf) {
    if (tf == ROT_COLOR_TF_SRGB) {
        return e <= 0.04045f ? e / 12.92f : powf((e + 0.055f) / 1.055f, 2.4f);
    }
    if (tf == ROT_COLOR_TF_PQ) {
        float ep = powf(e, 1.0f / (2523.0f / 32.0f));
        float num = ep - 3424.0f / 4096.0f;
        float den = 2413.0f / 128.0f - 2392.0f / 128.0f * ep;
        return (e <= 0.0f || num <= 0.0f) ? 0.0f : 10000.0f * powf(num / den, 1.0f / (2610.0f / 16384.0f)) / 203.0f;
    }
    if (tf == ROT_COLOR_TF_HLG) {
        return e <= 0.5f ? (e * e) / 3.0f : (expf((e - 0.55991073f) / 0.17883277f) + 0.28466892f) / 12.0f;
    }
    return e;
}

/* The tone curve written out, for signals from 0 up to but not including 1. */
static void reference_pixel(const float signal[3], rot_color_desc color, uint8_t dst[4]) {
    float v[3];
    for (size_t k = 0; k < 3U; ++k) {
        v[k] = reference_linear(signal[k], color.tf);
    }
    bool wide = color.primaries == ROT_COLOR_PRIM_BT2020;
    if (color.tf == ROT_COLOR_TF_HLG) {
        float ys = wide ? (0.2627f * v[0] + 0.6780f * v[1] + 0.0593f * v[2])
                        : (0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2]);
        float gain = ys > 0.0f ? powf(ys, 0.2f) * (1000.0f / 203.0f) : 0.0f;
        for (size_t k = 0; k < 3U; ++k) {
            v[k] *= gain;
        }
    }
    if (wide) {
        float r = 1.6604910f * v[0] - 0.5876411f * v[1] - 0.0728499f * v[2];
        float g = -0.1245505f * v[0] + 1.1328999f * v[1] - 0.0083494f * v[2];
        float b = -0.0181508f * v[0] - 0.1005789f * v[1] + 1.1187297f * v[2];
        v[0] = r > 0.0f ? r : 0.0f;
        v[1] = g > 0.0f ? g : 0.0f;
        v[2] = b > 0.0f ? b : 0.0f;
    }
    float peak = fmaxf(v[0], fmaxf(v[1], v[2]));
    if (peak > 0.8f) {
        float excess = peak - 0.8f;
        float scale = (0.8f + 0.2f * (excess / (excess + 0.2f))) / peak;
        for (size_t k = 0; k < 3U; ++k) {
            v[k] *= scale;
        }
    }
    for (size_t k = 0; k < 3U; ++k) {
        float c = v[k];
        float e = c >= 1.0f ? 1.0f : c <= 0.0031308f ? 12.92f * c : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
        dst[k] = e >= 1.0f ? 255U : (uint8_t)(e * 255.0f + 0.5f);
    }
    dst[3] = 255U;
}

/* Tables and whole chunks give the byte that the written-out curve gives, for every curve and length of row. */
static void test_rows_match_the_curves(void) {
    enum { COUNT = 200, ROUNDS = 60 };
    uint32_t seed = 7U;
    for (uint32_t round = 0; round < ROUNDS; ++round) {
        rot_color_desc color = {.tf = (rot_color_tf)(round % ROT_COLOR_TF_COUNT),
                                .primaries = (rot_color_primaries)(round / ROT_COLOR_TF_COUNT % ROT_COLOR_PRIM_COUNT)};
        uint32_t raw[COUNT];
        uint8_t expected[COUNT * 4];
        uint8_t got[COUNT * 4];
        for (uint32_t i = 0; i < COUNT; ++i) {
            seed = seed * 1664525U + 1013904223U;
            /* The second half repeats the first, so that some chunks equal the one before. */
            raw[i] = i >= COUNT / 2 ? raw[i % 8U] : (round % 3U == 0U ? (seed >> 12U) & 0x3FFU : seed >> 2U);
            uint32_t ch[3] = {(raw[i] >> 20U) & 0x3FFU, (raw[i] >> 10U) & 0x3FFU, raw[i] & 0x3FFU};
            float signal[3];
            for (size_t k = 0; k < 3U; ++k) {
                signal[k] = (float)ch[k] * (1.0f / 1023.0f);
                expected[i * 4U + k] = (uint8_t)((ch[k] * 255U + 511U) / 1023U);
            }
            expected[i * 4U + 3U] = 255U;
            if (!rot_color_desc_is_sdr(color) && ch[0] < 1023U && ch[1] < 1023U && ch[2] < 1023U) {
                reference_pixel(signal, color, expected + (size_t)i * 4U);
            } else if (!rot_color_desc_is_sdr(color)) {
                raw[i] = 0U;
                reference_pixel((float[3]){0.0f, 0.0f, 0.0f}, color, expected + (size_t)i * 4U);
            }
        }
        uint32_t count = COUNT - round;
        rot_shm_convert_row((const uint8_t *)raw, count, WL_SHM_FORMAT_XRGB2101010, color, got);
        assert(memcmp(got, expected, (size_t)count * 4U) == 0);

        /* The same row backwards, with a stranger between any two of its pixels. */
        uint32_t apart[COUNT * 2];
        memset(apart, 0x55, sizeof apart);
        for (uint32_t i = 0; i < count; ++i) {
            apart[(size_t)(count - 1U - i) * 2U] = raw[i];
        }
        const uint8_t *last = (const uint8_t *)(apart + (size_t)(count - 1U) * 2U);
        memset(got, 0, sizeof got);
        rot_shm_convert_line(last, -8, count, WL_SHM_FORMAT_XRGB2101010, color, got);
        assert(memcmp(got, expected, (size_t)count * 4U) == 0);
    }
}

/* An HDR row goes through tables, not through powf, which would take several hundred instructions a pixel. */
static void test_hdr_row_work(void) {
    enum { COUNT = 1920, ROWS = 20 };
    static uint32_t raw[COUNT];
    static uint8_t rgba[COUNT * 4];
    for (uint32_t i = 0; i < COUNT; ++i) {
        raw[i] = i * 2654435761U;
    }
    rot_color_desc pq = {.tf = ROT_COLOR_TF_PQ, .primaries = ROT_COLOR_PRIM_BT2020};
    rot_shm_convert_row((const uint8_t *)raw, COUNT, WL_SHM_FORMAT_XRGB2101010, pq, rgba);
    int counter = work_counter_open();
    work_start(counter);
    for (int row = 0; row < ROWS; ++row) {
        rot_shm_convert_row((const uint8_t *)raw, COUNT, WL_SHM_FORMAT_XRGB2101010, pq, rgba);
    }
    double work = work_stop(counter) / (COUNT * ROWS);
    printf("instructions an HDR pixel: %.1f%s\n", work, counter < 0 ? " (not counted here)" : "");
    assert(work <= 150.0);
    if (counter >= 0) {
        close(counter);
    }
}

static void test_overlay_clip_spanning(void) {
    rot_rect region = {.x = 1100, .y = 100, .width = 400U, .height = 200U};
    rot_overlay_rect strips[ROT_OVERLAY_STRIP_COUNT];
    bool ok = rot_overlay_compute_rects(region, 4U, strips);
    assert(ok);

    /* Monitor A [0, 0, 1280, 720] gets top, bottom, left; right does not intersect. */
    rot_overlay_rect loc = {0};
    assert(rot_overlay_clip_rect(strips[0], 0, 0, 1280U, 720U, &loc));
    assert(loc.x == 1095 && loc.y == 95 && loc.width == 185 && loc.height == 4);
    assert(rot_overlay_clip_rect(strips[2], 0, 0, 1280U, 720U, &loc));
    assert(loc.x == 1095 && loc.y == 99 && loc.width == 4 && loc.height == 202);
    assert(!rot_overlay_clip_rect(strips[3], 0, 0, 1280U, 720U, &loc));

    /* Monitor B [1280, 0, 1280, 720] gets top, bottom, right in local coords; left does not intersect. */
    assert(rot_overlay_clip_rect(strips[0], 1280, 0, 1280U, 720U, &loc));
    assert(loc.x == 0 && loc.y == 95 && loc.width == 225 && loc.height == 4);
    assert(!rot_overlay_clip_rect(strips[2], 1280, 0, 1280U, 720U, &loc));
    assert(rot_overlay_clip_rect(strips[3], 1280, 0, 1280U, 720U, &loc));
    assert(loc.x == 221 && loc.y == 99 && loc.width == 4 && loc.height == 202);
}

int main(void) {
    test_endpoint_geometry_spanning_seam();
    test_endpoint_geometry_edge_zero_copy();
    test_endpoint_geometry_negative_and_invalid();
    test_geometry_ignores_the_position();
    test_geometry_of_a_shifted_neighbour();
    test_geometry_of_mixed_scales();
    test_geometry_of_a_neighbour_with_another_ratio();
    test_transforms_and_damage_overflow();
    test_sdr_8_and_10bit_formats();
    test_16bit_int_and_fp16();
    test_hdr_tone_mapping();
    test_rows_match_the_curves();
    test_hdr_row_work();
    test_overlay_clip_spanning();
    puts("PASS test_fmt");
    return 0;
}
