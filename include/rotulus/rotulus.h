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
 * Standing rules for rotulus public API:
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

typedef enum rot_pixel_format {
    ROT_PIX_RGBA8888 = 0,
    ROT_PIX_ARGB8888,
    ROT_PIX_XRGB8888,
    ROT_PIX_ABGR8888,
    ROT_PIX_XBGR8888,
    ROT_PIX_RGB888,
    ROT_PIX_BGR888,
} rot_pixel_format;

typedef struct rot_rect {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
} rot_rect;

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

typedef struct rot_gap {
    uint32_t after_y;
    uint32_t rejected_frames;
    char reason[32];
} rot_gap;

typedef struct rot_strip {
    uint32_t index;
    uint32_t y_start;
    uint32_t y_end;
    rot_cut_kind cut_kind;
} rot_strip;

typedef struct rot_align_result {
    int32_t shift_y;
    float confidence;
    float peak_ratio;
    bool ambiguous;
    bool blank_frame;
} rot_align_result;

typedef struct rot_tracker_config {
    uint32_t min_shift;
    float min_confidence;
    float min_peak_ratio;
    uint32_t max_frames;
    uint32_t relocalize_interval;
} rot_tracker_config;

typedef struct rot_tracker_stats {
    uint32_t attempted_frames;
    uint32_t accepted_frames;
    uint32_t duplicate_frames;
    uint32_t rejected_frames;
    uint32_t document_height;
    uint32_t document_travel;
    uint32_t sticky_top;
    uint32_t sticky_bottom;
    int32_t max_accepted_shift;
    double mean_accepted_shift;
    double mean_confidence;
} rot_tracker_stats;

typedef struct rot_tracker rot_tracker;

const char *rot_status_name(rot_status status);
const char *rot_cut_kind_name(rot_cut_kind kind);

rot_status rot_image_alloc(uint32_t width, uint32_t height, rot_image *out);
void rot_image_free(rot_image *img);
rot_status rot_image_copy(const rot_image *src, rot_image *out);
rot_status rot_image_convert_buffer(const uint8_t *src, uint32_t src_width, uint32_t src_height, uint32_t src_stride,
                                    rot_pixel_format fmt, bool y_invert, int32_t wl_transform, rot_image *out);

rot_status rot_png_read(const char *path, rot_image *out);
rot_status rot_png_write(const char *path, const rot_image *img);
rot_status rot_png_write_fd(int fd, const rot_image *img);
rot_status rot_image_write(const char *path, const rot_image *img, rot_image_format fmt);
bool rot_cjxl_available(void);
/* The format written to path: fmt when explicit, else the one path names by extension, else JXL when cjxl exists. */
rot_image_format rot_image_resolve_format(rot_image_format fmt, const char *path);

rot_status rot_cut_strips(const rot_image *img, uint32_t max_height, uint32_t search_window, uint32_t fallback_overlap,
                          rot_strip **out_strips, size_t *out_count);

rot_status rot_align_estimate(const rot_image *prev, const rot_image *curr, uint32_t top_crop, uint32_t bottom_crop,
                              rot_align_result *out);
rot_status rot_align_estimate_masked(const rot_image *prev, const rot_image *curr, uint32_t top_crop,
                                     uint32_t bottom_crop, uint32_t prev_dmg_y0, uint32_t prev_dmg_y1,
                                     uint32_t curr_dmg_y0, uint32_t curr_dmg_y1, rot_align_result *out);

rot_tracker_config rot_tracker_config_default(void);
rot_status rot_tracker_open(const rot_tracker_config *cfg, rot_tracker **out);
void rot_tracker_close(rot_tracker *tracker);
rot_status rot_tracker_push(rot_tracker *tracker, const rot_image *frame, bool cursor_damaged);
rot_status rot_tracker_push_masked(rot_tracker *tracker, const rot_image *frame, uint32_t damaged_y0,
                                   uint32_t damaged_y1);
bool rot_tracker_is_locked(const rot_tracker *tracker);
rot_status rot_tracker_assemble(rot_tracker *tracker, rot_image *out_image, rot_gap **out_gaps, size_t *out_gap_count,
                                rot_tracker_stats *out_stats);

#ifdef __cplusplus
}
#endif

#endif
