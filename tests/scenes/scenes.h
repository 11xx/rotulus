#ifndef SCENES_SCENES_H
#define SCENES_SCENES_H

#include "content.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Catalogue of capture scenes, their requirements table, composable effects, and frame paths.
 * Every requirement is expressed as data in SC_SCENES[] (or derived from truth for random scenes).
 */

enum {
    SC_EFF_NONE = 0,
    SC_EFF_FADE_TOP = 1u << 0,
    SC_EFF_FADE_BOTTOM = 1u << 1,
    SC_EFF_FIXED_HEADER = 1u << 2,
    SC_EFF_FIXED_FOOTER = 1u << 3,
    SC_EFF_FLOATING_UI = 1u << 4,
    SC_EFF_POINTER_STILL = 1u << 5,
    SC_EFF_POINTER_MOVING = 1u << 6,
    SC_EFF_ANIM_PICTURE = 1u << 7,
    SC_EFF_FADE_IN_CONTENT = 1u << 8,
    SC_EFF_LATE_IMAGES = 1u << 9,
    SC_EFF_SCROLLBAR = 1u << 10,
    SC_EFF_VIDEO = 1u << 11,
    SC_EFF_FRACTIONAL = 1u << 12,
    SC_EFF_FLICKER = 1u << 13,
    SC_EFF_GLASS_HEADER = 1u << 14,
    SC_EFF_SHRINK_HEADER = 1u << 15,
    SC_EFF_AUTOHIDE_HEADER = 1u << 16,
    SC_EFF_CAROUSEL = 1u << 17,
};

typedef enum sc_path_kind {
    SC_PATH_PLAIN_DOWN = 0,
    SC_PATH_FAST_UP_DOWN,
    SC_PATH_SIDEWAYS,
    SC_PATH_MAP_DIAG_L,
    SC_PATH_MAP_CIRCLES,
    SC_PATH_FLOATING_MAP,
    SC_PATH_SLOW_DWELL,
    SC_PATH_JUMP_NO_OVERLAP,
    SC_PATH_JUMP_THEN_FILL,
    SC_PATH_TABLE_ROWS,
    SC_PATH_TABLE_JUMP,
    SC_PATH_BLANK_STRETCH,
    SC_PATH_UNRELATED_PAGES,
    SC_PATH_VIDEO_EASED,
    SC_PATH_FRACTIONAL,
    SC_PATH_TINY,
    SC_PATH_LARGE,
    SC_PATH_MILLION,
    SC_PATH_STILL,
    SC_PATH_CHAT_REPEAT,
    SC_PATH_AMBIG_CHAT_CONT,
    SC_PATH_AMBIG_CHAT_JUMP,
    SC_PATH_AMBIG_TABLE_CONT,
    SC_PATH_AMBIG_TABLE_JUMP,
    SC_PATH_AMBIG_GRID_CONT,
    SC_PATH_AMBIG_GRID_JUMP,
    SC_PATH_MAP_VIDEO_DIAG,
    SC_PATH_AUTOHIDE_SCROLL,
    SC_PATH_WHEEL_60FPS,
    SC_PATH_TOUCHPAD_FLING,
    SC_PATH_OVERSHOOT_BOUNCE,
    SC_PATH_REVERSALS,
    SC_PATH_DROPPED_FRAMES,
    SC_PATH_CUSTOM,
} sc_path_kind;

typedef struct sc_requirement {
    uint32_t expected_parts;
    uint32_t expected_breaks;
    uint32_t max_parts; /* 0 means exact match with expected_parts */
    double max_place_err_px;
    uint8_t pixel_tol;
    double max_diff_row_frac;
    double max_diff_px_frac;
    double min_seen_frac;
    uint32_t max_false_joins;
    uint32_t max_lost_frames;
    double max_peak_rss_mb;
    bool require_exact_pixels;
    bool uses_ffmpeg;
} sc_requirement;

typedef struct sc_spec {
    const char *name;
    const char *summary;
    uint64_t seed;
    sc_doc_kind doc_kind;
    uint32_t doc_w;
    uint32_t doc_h;
    uint32_t view_w;
    uint32_t view_h;
    sc_path_kind path_kind;
    uint32_t effects;
    uint32_t crf; /* for SC_EFF_VIDEO */
    sc_requirement req;
} sc_spec;

typedef struct sc_step_truth {
    double x;
    double y;
    uint32_t doc_index;
    uint32_t truth_group;
    bool blank_view;
} sc_step_truth;

typedef struct sc_scene sc_scene;

size_t sc_scene_spec_count(void);
const sc_spec *sc_scene_spec_at(size_t index);
const sc_spec *sc_scene_spec_find(const char *name);

bool sc_scene_open(const sc_spec *spec, sc_scene **out);
bool sc_scene_open_custom(const sc_spec *spec, const sc_step_truth *steps, size_t step_count, bool two_docs,
                          sc_scene **out);
void sc_scene_close(sc_scene *scene);

const sc_spec *sc_scene_spec(const sc_scene *scene);
size_t sc_scene_frame_count(const sc_scene *scene);
sc_step_truth sc_scene_step(const sc_scene *scene, size_t index);

/* Renders non-video frame index into rgba (view_w * view_h * 4). */
void sc_scene_render_frame(const sc_scene *scene, size_t index, uint8_t *rgba, size_t stride);
/* Renders blurred sub-pixel RGB24 frame for video encoder input. */
bool sc_scene_render_video_input(sc_scene *scene, size_t index, uint8_t *rgb24);

/* Renders ground-truth pixels for [x, x+w) x [y, y+h) of doc_index. */
void sc_scene_truth_band(const sc_scene *scene, uint32_t doc_index, int32_t x, int32_t y, uint32_t w, uint32_t h,
                         uint8_t *rgba, size_t stride);

/* True if pixel (gx, gy) in doc_index is accepted as matching truth given effect rules. */
bool sc_scene_pixel_matches(const sc_scene *scene, uint32_t doc_index, int32_t gx, int32_t gy, const uint8_t got[4],
                            const uint8_t truth[4], uint8_t tol);

/* Internal path builder shared with scenes_paths.c. */
typedef bool (*sc_push_step_fn)(void *ctx, double x, double y, uint32_t doc_idx, uint32_t group, bool blank);
bool sc_build_named_path(const sc_spec *sp, sc_push_step_fn push, void *ctx);

/* Internal effect helpers shared with scenes_effects.c. */
uint32_t sc_header_height(uint32_t view_h);
uint32_t sc_footer_height(uint32_t view_h);
void sc_effect_apply_fade(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, sc_rgba bg, uint32_t top_offset,
                          bool top, bool bottom);
void sc_effect_draw_header(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font, uint32_t hdr_h);
void sc_effect_draw_footer(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font, uint32_t foot_h);
void sc_effect_draw_glass_header(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font,
                                 uint32_t hdr_h);
void sc_effect_draw_shrink_header(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font,
                                  bool expanded);
void sc_effect_draw_floating_ui(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font);
void sc_effect_draw_pointer(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, int32_t px, int32_t py);
bool sc_effect_pointer_pixel(int32_t vx, int32_t vy, int32_t px, int32_t py, uint8_t out_rgba[4]);
void sc_effect_draw_scrollbar(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, double frac);
bool sc_effect_scrollbar_pixel(uint32_t w, uint32_t h, double frac, int32_t vx, int32_t vy, uint8_t out_rgba[4]);
void sc_effect_draw_carousel(uint8_t *rgba, uint32_t vw, uint32_t vh, size_t stride, const sc_font *font, int32_t doc_x,
                             int32_t doc_y, int32_t box_x, int32_t box_y, int32_t box_w, int32_t box_h,
                             uint32_t frame_idx);
void sc_effect_apply_flicker(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, int delta);
void sc_effect_sample_blur_2d_rgb24(const uint8_t *src_rgba, uint32_t sw, uint32_t sh, size_t src_stride, double sub_x,
                                    double sub_y, uint32_t vw, uint32_t vh, uint8_t *dst_rgb24);

enum {
    SC_HEADER_H = 56,
    SC_FOOTER_H = 48,
    SC_SHRINK_BIG_H = 88,
    SC_SHRINK_SMALL_H = 48,
    SC_SCROLLBAR_W = 16,
    SC_SEARCH_X = 16,
    SC_SEARCH_Y = 16,
    SC_SEARCH_W = 224,
    SC_SEARCH_H = 40,
    SC_FAB_W = 48,
    SC_FAB_H = 48,
    SC_FAB_MARGIN = 24,
    SC_CAROUSEL_Y = 680,
    SC_CAROUSEL_H = 180,
};

#endif
