#ifndef SCENES_SCENES_H
#define SCENES_SCENES_H

#include "content.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Catalogue of capture scenes, their requirements table, frame paths, and effects.
 * Every requirement is expressed as data in SC_SCENES[].
 */

typedef enum sc_effect_kind {
    SC_EFF_NONE = 0,
    SC_EFF_FADE_TOP,
    SC_EFF_FADE_BOTTOM,
    SC_EFF_FADE_BOTH,
    SC_EFF_FIXED_HEADER,
    SC_EFF_FIXED_FOOTER,
    SC_EFF_FIXED_BOTH,
    SC_EFF_FLOATING_UI,
    SC_EFF_POINTER_STILL,
    SC_EFF_POINTER_MOVING,
    SC_EFF_ANIM_PICTURE,
    SC_EFF_FADE_IN_CONTENT,
    SC_EFF_LATE_IMAGES,
    SC_EFF_SCROLLBAR,
    SC_EFF_VIDEO,
    SC_EFF_FRACTIONAL,
    SC_EFF_FLICKER,
} sc_effect_kind;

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
} sc_path_kind;

typedef struct sc_requirement {
    uint32_t expected_parts;
    uint32_t expected_breaks;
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
    sc_effect_kind effect_kind;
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
void sc_scene_close(sc_scene *scene);

const sc_spec *sc_scene_spec(const sc_scene *scene);
size_t sc_scene_frame_count(const sc_scene *scene);
sc_step_truth sc_scene_step(const sc_scene *scene, size_t index);

/* Renders non-video frame index into rgba (view_w * view_h * 4). */
void sc_scene_render_frame(sc_scene *scene, size_t index, uint8_t *rgba, size_t stride);
/* Renders blurred sub-pixel RGB24 frame for video encoder input. */
bool sc_scene_render_video_input(sc_scene *scene, size_t index, uint8_t *rgb24);

/* Renders ground-truth pixels for [x, x+w) x [y, y+h) of doc_index. */
void sc_scene_truth_band(const sc_scene *scene, uint32_t doc_index, int32_t x, int32_t y, uint32_t w, uint32_t h,
                         uint8_t *rgba, size_t stride);

/* True if pixel (gx, gy) in doc_index is accepted as matching truth given effect rules. */
bool sc_scene_pixel_matches(const sc_scene *scene, uint32_t doc_index, int32_t gx, int32_t gy, const uint8_t got[4],
                            const uint8_t truth[4], uint8_t tol);

/* Internal effect helpers shared with scenes_effects.c. */
void sc_effect_apply_fade(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, sc_rgba bg, bool top, bool bottom);
void sc_effect_draw_header(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font);
void sc_effect_draw_footer(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font);
void sc_effect_draw_floating_ui(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, const sc_font *font);
void sc_effect_draw_pointer(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, int32_t px, int32_t py);
void sc_effect_draw_scrollbar(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, double frac);
void sc_effect_apply_flicker(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, int delta);
void sc_effect_sample_blur_rgb24(const uint8_t *src_rgba, uint32_t sw, uint32_t sh, size_t src_stride, double sub_y,
                                 uint32_t vw, uint32_t vh, uint8_t *dst_rgb24);

enum {
    SC_HEADER_H = 56,
    SC_FOOTER_H = 48,
    SC_SCROLLBAR_W = 16,
    SC_SEARCH_X = 16,
    SC_SEARCH_Y = 16,
    SC_SEARCH_W = 224,
    SC_SEARCH_H = 40,
    SC_FAB_W = 48,
    SC_FAB_H = 48,
    SC_FAB_MARGIN = 24,
};

#endif
