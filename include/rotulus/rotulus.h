#ifndef ROTULUS_ROTULUS_H
#define ROTULUS_ROTULUS_H

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Standing rules for the rotulus public API:
 * - All images are tightly packed 4-byte RGBA8888 (stride >= width * 4).
 * - Out-parameters are non-null, come last, and remain unchanged on failure.
 * - Borrowed pointers stay valid only for the duration of the call.
 * - All rot_*_free / rot_*_close functions accept NULL safely.
 * - No global mutable state; all state lives in caller-owned or handle objects.
 */

typedef enum rot_status {
    ROT_OK = 0,
    ROT_ERR_INVALID_ARG,
    ROT_ERR_NO_MEMORY,
    ROT_ERR_OVERFLOW,
    ROT_ERR_IO,
    ROT_ERR_WAYLAND,
    ROT_ERR_UNSUPPORTED,
    ROT_ERR_MIXED_SCALE,
    ROT_ERR_CANCELLED,
    ROT_ERR_EMPTY,
} rot_status;

enum {
    ROT_STATUS_COUNT = ROT_ERR_EMPTY + 1,
};

typedef enum rot_cut_kind {
    ROT_CUT_BLANK_ROW = 0,
    ROT_CUT_OVERLAP,
    ROT_CUT_END,
} rot_cut_kind;

enum {
    ROT_CUT_KIND_COUNT = ROT_CUT_END + 1,
};

typedef enum rot_image_format {
    ROT_FMT_AUTO = 0,
    ROT_FMT_PNG,
    ROT_FMT_JXL,
} rot_image_format;

typedef struct rot_rect {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
} rot_rect;

typedef struct rot_box {
    int32_t x0;
    int32_t y0;
    int32_t x1;
    int32_t y1; /* exclusive */
} rot_box;

typedef struct rot_image {
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint8_t *rgba;
} rot_image;

/* Four bytes a pixel as a compositor hands them over: R, G, B, unused or B, G, R, unused. Always borrowed. */
typedef struct rot_frame {
    uint32_t width;
    uint32_t height;
    size_t stride;
    const uint8_t *pixels;
    bool bgr;
} rot_frame;

typedef struct rot_strip {
    uint32_t index;
    uint32_t y_start;
    uint32_t y_end;
    rot_cut_kind cut_kind;
} rot_strip;

const char *rot_status_name(rot_status status);
const char *rot_cut_kind_name(rot_cut_kind kind);

rot_status rot_image_alloc(uint32_t width, uint32_t height, rot_image *out);
void rot_image_free(rot_image *img);
rot_status rot_image_copy(const rot_image *src, rot_image *out);
rot_status rot_png_read(const char *path, rot_image *out);

#ifdef __cplusplus
}
#endif

#endif
