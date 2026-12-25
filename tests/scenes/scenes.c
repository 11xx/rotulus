#include "scenes.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define REQ_EXACT(parts, brks, lost, seen)                                                                             \
    {                                                                                                                  \
        .expected_parts = (parts),                                                                                     \
        .expected_breaks = (brks),                                                                                     \
        .max_place_err_px = 0.0,                                                                                       \
        .pixel_tol = 0,                                                                                                \
        .max_diff_row_frac = 0.0,                                                                                      \
        .max_diff_px_frac = 0.0,                                                                                       \
        .min_seen_frac = (seen),                                                                                       \
        .max_false_joins = 0,                                                                                          \
        .max_lost_frames = (lost),                                                                                     \
        .max_peak_rss_mb = 100.0,                                                                                      \
        .require_exact_pixels = true,                                                                                  \
        .uses_ffmpeg = false,                                                                                          \
    }

#define REQ_VIDEO(place, tol, row_f, px_f, lost, seen)                                                                 \
    {                                                                                                                  \
        .expected_parts = 1,                                                                                           \
        .expected_breaks = 0,                                                                                          \
        .max_place_err_px = (place),                                                                                   \
        .pixel_tol = (tol),                                                                                            \
        .max_diff_row_frac = (row_f),                                                                                  \
        .max_diff_px_frac = (px_f),                                                                                    \
        .min_seen_frac = (seen),                                                                                       \
        .max_false_joins = 0,                                                                                          \
        .max_lost_frames = (lost),                                                                                     \
        .max_peak_rss_mb = 100.0,                                                                                      \
        .require_exact_pixels = false,                                                                                 \
        .uses_ffmpeg = true,                                                                                           \
    }

static const sc_spec SC_SCENES[] = {
    {"01_plain_down", "plain downward scroll", 101, SC_DOC_ARTICLE, 480, 2600, 480, 560, SC_PATH_PLAIN_DOWN,
     SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"02_fast_up_down", "fast scroll down, up, and down again", 102, SC_DOC_TERMINAL, 480, 2600, 480, 560,
     SC_PATH_FAST_UP_DOWN, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"03_sideways", "horizontal scroll across wide page", 103, SC_DOC_ARTICLE, 2400, 560, 480, 560, SC_PATH_SIDEWAYS,
     SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"04_map_diag_l", "L-shaped and diagonal scroll over map", 104, SC_DOC_MAP, 1600, 1600, 480, 560,
     SC_PATH_MAP_DIAG_L, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"05_map_circles", "circular path returning to start over map", 105, SC_DOC_MAP, 1400, 1400, 480, 560,
     SC_PATH_MAP_CIRCLES, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"06a_fade_top", "top 70 px edge fades in and out", 106, SC_DOC_ARTICLE, 480, 2600, 480, 560, SC_PATH_PLAIN_DOWN,
     SC_EFF_FADE_TOP, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"06b_fade_bottom", "bottom 70 px edge fades in and out", 107, SC_DOC_ARTICLE, 480, 2600, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_FADE_BOTTOM, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"06c_fade_both", "top and bottom 70 px edges fade", 108, SC_DOC_ARTICLE, 480, 2600, 480, 560, SC_PATH_PLAIN_DOWN,
     SC_EFF_FADE_BOTH, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"07a_fixed_header", "fixed 56 px header over scrolling page", 109, SC_DOC_ARTICLE, 480, 2600, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_FIXED_HEADER, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"07b_fixed_footer", "fixed 48 px footer over scrolling page", 110, SC_DOC_ARTICLE, 480, 2600, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_FIXED_FOOTER, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"07c_fixed_both", "fixed header and footer over scrolling page", 111, SC_DOC_ARTICLE, 480, 2600, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_FIXED_BOTH, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"08_floating_ui", "floating search box and button over map", 112, SC_DOC_MAP, 1400, 1400, 480, 560,
     SC_PATH_FLOATING_MAP, SC_EFF_FLOATING_UI, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"09a_pointer_still", "pointer resting in middle of view", 113, SC_DOC_ARTICLE, 480, 2400, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_POINTER_STILL, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"09b_pointer_moving", "pointer moving across view", 114, SC_DOC_ARTICLE, 480, 2400, 480, 560, SC_PATH_PLAIN_DOWN,
     SC_EFF_POINTER_MOVING, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"10_animated_picture", "picture inside page changes every frame", 115, SC_DOC_ARTICLE, 480, 2200, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_ANIM_PICTURE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"11_fade_in_content", "content fades in over frames after appearing", 116, SC_DOC_ARTICLE, 480, 2200, 480, 560,
     SC_PATH_SLOW_DWELL, SC_EFF_FADE_IN_CONTENT, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"12_late_images", "pictures load as grey box first then pop in", 117, SC_DOC_ARTICLE, 480, 2400, 480, 560,
     SC_PATH_SLOW_DWELL, SC_EFF_LATE_IMAGES, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"13_moving_scrollbar", "code with vertical guides and moving scrollbar", 118, SC_DOC_CODE, 480, 2600, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_SCROLLBAR, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"14_jump_no_overlap", "jump with no overlap must be one break", 119, SC_DOC_ARTICLE, 480, 3000, 480, 560,
     SC_PATH_JUMP_NO_OVERLAP, SC_EFF_NONE, 0, REQ_EXACT(2, 1, 3, 0.95)},
    {"15_jump_then_fill", "jump later filled by scrolling back joins", 120, SC_DOC_ARTICLE, 480, 2400, 480, 560,
     SC_PATH_JUMP_THEN_FILL, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 3, 1.0)},
    {"16a_table_rows", "table scrolled by exact whole rows", 121, SC_DOC_TABLE, 480, 2800, 480, 560, SC_PATH_TABLE_ROWS,
     SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"16b_table_jump", "table jumped without overlap must break", 122, SC_DOC_TABLE, 480, 3000, 480, 560,
     SC_PATH_TABLE_JUMP, SC_EFF_NONE, 0, REQ_EXACT(2, 1, 3, 0.95)},
    {"17_blank_stretch", "blank stretch longer than view must break", 123, SC_DOC_BLANK_STRETCH, 480, 2800, 480, 560,
     SC_PATH_BLANK_STRETCH, SC_EFF_NONE, 0, REQ_EXACT(2, 1, 12, 0.78)},
    {"18_unrelated_pages", "two unrelated pages with equal line spacing", 124, SC_DOC_ARTICLE_UNIFORM, 480, 1400, 480,
     560, SC_PATH_UNRELATED_PAGES, SC_EFF_NONE, 0, REQ_EXACT(2, 1, 3, 0.92)},
    {"19a_video_crf23", "H.264 crf 23 eased fractional scroll", 125, SC_DOC_ARTICLE, 480, 2000, 480, 560,
     SC_PATH_VIDEO_EASED, SC_EFF_VIDEO, 23, REQ_VIDEO(1.5, 36, 0.08, 0.055, 0, 0.99)},
    {"19b_video_crf28", "H.264 crf 28 eased fractional scroll", 125, SC_DOC_ARTICLE, 480, 2000, 480, 560,
     SC_PATH_VIDEO_EASED, SC_EFF_VIDEO, 28, REQ_VIDEO(1.5, 44, 0.10, 0.060, 0, 0.99)},
    {"19c_video_crf34", "H.264 crf 34 eased fractional scroll", 125, SC_DOC_ARTICLE, 480, 2000, 480, 560,
     SC_PATH_VIDEO_EASED, SC_EFF_VIDEO, 34, REQ_VIDEO(2.0, 56, 0.14, 0.065, 0, 0.99)},
    {"19d_video_crf40", "H.264 crf 40 eased fractional scroll", 125, SC_DOC_ARTICLE, 480, 2000, 480, 560,
     SC_PATH_VIDEO_EASED, SC_EFF_VIDEO, 40, REQ_VIDEO(3.0, 72, 0.20, 0.075, 2, 0.97)},
    {"20_fractional_scale",
     "text redrawn at each sub-pixel position",
     126,
     SC_DOC_ARTICLE,
     480,
     2000,
     480,
     560,
     SC_PATH_FRACTIONAL,
     SC_EFF_FRACTIONAL,
     0,
     {.expected_parts = 1,
      .expected_breaks = 0,
      .max_place_err_px = 1.0,
      .pixel_tol = 36,
      .max_diff_row_frac = 0.02,
      .max_diff_px_frac = 0.01,
      .min_seen_frac = 0.99,
      .max_false_joins = 0,
      .max_lost_frames = 0,
      .max_peak_rss_mb = 100.0,
      .require_exact_pixels = false,
      .uses_ffmpeg = false}},
    {"21a_tiny_120x90", "tiny 120x90 view scroll", 127, SC_DOC_ARTICLE, 120, 540, 120, 90, SC_PATH_TINY, SC_EFF_NONE, 0,
     REQ_EXACT(1, 0, 0, 1.0)},
    {"21b_large_2560x1440", "large 2560x1440 view under 100 MB", 128, SC_DOC_ARTICLE, 2560, 6480, 2560, 1440,
     SC_PATH_LARGE, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"22_million_rows", "1,000,000 rows at 900 px wide on the fly", 129, SC_DOC_MILLION, 900, 1000000, 900, 1200,
     SC_PATH_MILLION, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"23_brightness_flicker",
     "one-step per-frame brightness flicker",
     130,
     SC_DOC_TERMINAL,
     480,
     2400,
     480,
     560,
     SC_PATH_PLAIN_DOWN,
     SC_EFF_FLICKER,
     0,
     {.expected_parts = 1,
      .expected_breaks = 0,
      .max_place_err_px = 0.0,
      .pixel_tol = 1,
      .max_diff_row_frac = 0.0,
      .max_diff_px_frac = 0.0,
      .min_seen_frac = 1.0,
      .max_false_joins = 0,
      .max_lost_frames = 0,
      .max_peak_rss_mb = 100.0,
      .require_exact_pixels = true,
      .uses_ffmpeg = false}},
    {"24_still_view", "view that never moves", 131, SC_DOC_ARTICLE, 480, 560, 480, 560, SC_PATH_STILL, SC_EFF_NONE, 0,
     REQ_EXACT(1, 0, 0, 1.0)},
    {"25_repeated_chat", "chat list with identical repeated blocks", 132, SC_DOC_CHAT, 480, 3000, 480, 560,
     SC_PATH_CHAT_REPEAT, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
};

enum {
    SC_SCENE_COUNT = (int)(sizeof SC_SCENES / sizeof *SC_SCENES),
};

struct sc_scene {
    const sc_spec *spec;
    sc_doc *docs[2];
    uint32_t doc_count;
    sc_font ui_font;
    sc_step_truth *steps;
    size_t step_count;
    size_t step_cap;
    int32_t *block_first_frame;
    int32_t *pic_first_frame;
    uint8_t *scratch_block_alpha;
    bool *scratch_pic_pending;
    uint8_t *video_scratch;
    int32_t anim_pic_idx;
    sc_block_info anim_box;
    uint8_t *overlay_ref; /* view_w * view_h * 4 for fixed/floating truth checks */
};

size_t sc_scene_spec_count(void) {
    return (size_t)SC_SCENE_COUNT;
}

const sc_spec *sc_scene_spec_at(size_t index) {
    if (index >= (size_t)SC_SCENE_COUNT) {
        return NULL;
    }
    return &SC_SCENES[index];
}

const sc_spec *sc_scene_spec_find(const char *name) {
    if (name == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < (size_t)SC_SCENE_COUNT; ++i) {
        if (strcmp(SC_SCENES[i].name, name) == 0) {
            return &SC_SCENES[i];
        }
    }
    return NULL;
}

static bool push_step(sc_scene *sc, double x, double y, uint32_t doc_idx, uint32_t group, bool blank) {
    if (sc->step_count == sc->step_cap) {
        size_t next = sc->step_cap == 0 ? 64 : sc->step_cap * 2;
        sc_step_truth *buf = realloc(sc->steps, next * sizeof *buf);
        if (buf == NULL) {
            return false;
        }
        sc->steps = buf;
        sc->step_cap = next;
    }
    sc->steps[sc->step_count++] = (sc_step_truth){
        .x = x,
        .y = y,
        .doc_index = doc_idx,
        .truth_group = group,
        .blank_view = blank,
    };
    return true;
}

static bool build_linear_y(sc_scene *sc, sc_rng *rng, uint32_t y0, uint32_t y1, uint32_t min_step, uint32_t max_step,
                           uint32_t doc_idx, uint32_t group) {
    uint32_t y = y0;
    if (!push_step(sc, 0.0, (double)y, doc_idx, group, false)) {
        return false;
    }
    while (y < y1) {
        uint32_t step = min_step + sc_rng_u32(rng, max_step - min_step + 1U);
        y = (y + step > y1) ? y1 : y + step;
        if (!push_step(sc, 0.0, (double)y, doc_idx, group, false)) {
            return false;
        }
    }
    return true;
}

static bool build_path_2d(sc_scene *sc) {
    const sc_spec *sp = sc->spec;
    if (sp->path_kind == SC_PATH_MAP_DIAG_L) {
        for (int y = 0; y <= 560; y += 40) {
            if (!push_step(sc, 520.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        for (int x = 560; x <= 1080; x += 40) {
            if (!push_step(sc, (double)x, 560.0, 0, 0, false)) {
                return false;
            }
        }
        for (int k = 1; k <= 12; ++k) {
            if (!push_step(sc, (double)(1080 - k * 45), (double)(560 + k * 38), 0, 0, false)) {
                return false;
            }
        }
        for (int k = 1; k <= 10; ++k) {
            if (!push_step(sc, (double)(540 - k * 40), 1016.0, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_MAP_CIRCLES) {
        double cx = 460.0;
        double cy = 420.0;
        double rad = 320.0;
        for (int k = 0; k <= 40; ++k) {
            double ang = (double)k * (6.283185307179586 / 40.0);
            int ix = (int)floor(cx + cos(ang) * rad + 0.5);
            int iy = (int)floor(cy + sin(ang) * rad + 0.5);
            if (!push_step(sc, (double)ix, (double)iy, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    /* SC_PATH_FLOATING_MAP: loop sweeps all directions around map centre. */
    for (int y = 120; y <= 680; y += 56) {
        if (!push_step(sc, 200.0, (double)y, 0, 0, false)) {
            return false;
        }
    }
    for (int x = 256; x <= 760; x += 56) {
        if (!push_step(sc, (double)x, 680.0, 0, 0, false)) {
            return false;
        }
    }
    for (int y = 624; y >= 120; y -= 56) {
        if (!push_step(sc, 760.0, (double)y, 0, 0, false)) {
            return false;
        }
    }
    for (int x = 704; x >= 200; x -= 56) {
        if (!push_step(sc, (double)x, 120.0, 0, 0, false)) {
            return false;
        }
    }
    return true;
}

static bool build_path_breaks(sc_scene *sc, sc_rng *rng) {
    const sc_spec *sp = sc->spec;
    uint32_t max_y = sp->doc_h - sp->view_h;
    if (sp->path_kind == SC_PATH_JUMP_NO_OVERLAP) {
        return build_linear_y(sc, rng, 0, 600, 48, 64, 0, 0) && build_linear_y(sc, rng, 1600, max_y, 48, 64, 0, 1);
    }
    if (sp->path_kind == SC_PATH_JUMP_THEN_FILL) {
        if (!build_linear_y(sc, rng, 0, 480, 56, 64, 0, 0)) {
            return false;
        }
        if (!build_linear_y(sc, rng, 1320, 1620, 56, 64, 0, 0)) {
            return false;
        }
        for (int y = 1560; y >= 420; y -= 60) {
            if (!push_step(sc, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_TABLE_ROWS) {
        uint32_t y = 0;
        if (!push_step(sc, 0.0, 0.0, 0, 0, false)) {
            return false;
        }
        while (y < max_y) {
            uint32_t rows = 1U + sc_rng_u32(rng, 3U);
            uint32_t step = rows * 28U;
            y = (y + step > max_y) ? max_y : y + step;
            if (!push_step(sc, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_TABLE_JUMP) {
        for (uint32_t y = 0; y <= 448U; y += 56U) {
            if (!push_step(sc, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        for (uint32_t y = 1456U; y <= 2128U; y += 56U) {
            if (!push_step(sc, 0.0, (double)y, 0, 1, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_BLANK_STRETCH) {
        for (uint32_t y = 0; y <= max_y; y += 56U) {
            bool blank = (y >= 900U && y + sp->view_h <= 1680U);
            uint32_t group = (y >= 1120U) ? 1U : 0U;
            if (!push_step(sc, 0.0, (double)y, 0, group, blank)) {
                return false;
            }
        }
        return true;
    }
    /* SC_PATH_UNRELATED_PAGES */
    return build_linear_y(sc, rng, 0, max_y, 50, 65, 0, 0) && build_linear_y(sc, rng, 0, max_y, 50, 65, 1, 1);
}

static bool build_video_path(sc_scene *sc, uint32_t max_y) {
    for (int k = 0; k < 5; ++k) {
        if (!push_step(sc, 0.0, 0.0, 0, 0, false)) {
            return false;
        }
    }
    double span = (double)(max_y - 2U);
    for (int i = 0; i < 70; ++i) {
        double t = (double)i / 69.0;
        double ease = t * t * (3.0 - 2.0 * t);
        double wob = 0.015 * sin(t * 12.56637) * t * (1.0 - t);
        double y = (ease + wob) * span;
        if (y < 0.0) {
            y = 0.0;
        }
        if (y > span) {
            y = span;
        }
        if (!push_step(sc, 0.0, y, 0, 0, false)) {
            return false;
        }
    }
    for (int k = 0; k < 5; ++k) {
        if (!push_step(sc, 0.0, span, 0, 0, false)) {
            return false;
        }
    }
    return true;
}

static bool build_path_special(sc_scene *sc, sc_rng *rng) {
    const sc_spec *sp = sc->spec;
    uint32_t max_y = sp->doc_h - sp->view_h;
    switch (sp->path_kind) {
    case SC_PATH_FAST_UP_DOWN: {
        static const uint32_t YS[] = {
            0, 150, 320, 480, 660, 840, 1020, 800, 520, 240, 0, 220, 460, 720, 980, 1240, 1500, 1760, 1940, 2040,
        };
        for (size_t i = 0; i < sizeof YS / sizeof *YS; ++i) {
            if (!push_step(sc, 0.0, (double)YS[i], 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    case SC_PATH_SIDEWAYS:
        for (uint32_t x = 0; x <= sp->doc_w - sp->view_w; x += 64U) {
            if (!push_step(sc, (double)x, 0.0, 0, 0, false)) {
                return false;
            }
        }
        return true;
    case SC_PATH_SLOW_DWELL:
        if (!build_linear_y(sc, rng, 0, max_y, 32, 40, 0, 0)) {
            return false;
        }
        for (int k = 0; k < 6; ++k) {
            if (!push_step(sc, 0.0, (double)max_y, 0, 0, false)) {
                return false;
            }
        }
        return true;
    case SC_PATH_VIDEO_EASED:
        return build_video_path(sc, max_y);
    case SC_PATH_FRACTIONAL: {
        double y = 0.0;
        while (y < (double)max_y - 1.0) {
            if (!push_step(sc, 0.0, y, 0, 0, false)) {
                return false;
            }
            y += 37.25 + (double)sc_rng_u32(rng, 11U) * 0.35;
        }
        return push_step(sc, 0.0, (double)max_y, 0, 0, false);
    }
    case SC_PATH_TINY:
        return build_linear_y(sc, rng, 0, max_y, 24, 34, 0, 0);
    case SC_PATH_LARGE:
        return build_linear_y(sc, rng, 0, max_y, 440, 520, 0, 0);
    case SC_PATH_MILLION:
        for (uint32_t y = 0; y < max_y; y += 900U) {
            if (!push_step(sc, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        return push_step(sc, 0.0, (double)max_y, 0, 0, false);
    case SC_PATH_STILL:
        for (int i = 0; i < 20; ++i) {
            if (!push_step(sc, 0.0, 0.0, 0, 0, false)) {
                return false;
            }
        }
        return true;
    case SC_PATH_CHAT_REPEAT:
        return build_linear_y(sc, rng, 0, max_y, 44, 56, 0, 0);
    case SC_PATH_PLAIN_DOWN:
    case SC_PATH_MAP_DIAG_L:
    case SC_PATH_MAP_CIRCLES:
    case SC_PATH_FLOATING_MAP:
    case SC_PATH_JUMP_NO_OVERLAP:
    case SC_PATH_JUMP_THEN_FILL:
    case SC_PATH_TABLE_ROWS:
    case SC_PATH_TABLE_JUMP:
    case SC_PATH_BLANK_STRETCH:
    case SC_PATH_UNRELATED_PAGES:
        return build_linear_y(sc, rng, 0, max_y, 40, 68, 0, 0);
    }
    return false;
}

static bool build_path(sc_scene *sc) {
    sc_rng rng = {.state = sc->spec->seed ^ UINT64_C(0x517CC1B727220A95)};
    switch (sc->spec->path_kind) {
    case SC_PATH_MAP_DIAG_L:
    case SC_PATH_MAP_CIRCLES:
    case SC_PATH_FLOATING_MAP:
        return build_path_2d(sc);
    case SC_PATH_JUMP_NO_OVERLAP:
    case SC_PATH_JUMP_THEN_FILL:
    case SC_PATH_TABLE_ROWS:
    case SC_PATH_TABLE_JUMP:
    case SC_PATH_BLANK_STRETCH:
    case SC_PATH_UNRELATED_PAGES:
        return build_path_breaks(sc, &rng);
    case SC_PATH_PLAIN_DOWN:
    case SC_PATH_FAST_UP_DOWN:
    case SC_PATH_SIDEWAYS:
    case SC_PATH_SLOW_DWELL:
    case SC_PATH_VIDEO_EASED:
    case SC_PATH_FRACTIONAL:
    case SC_PATH_TINY:
    case SC_PATH_LARGE:
    case SC_PATH_MILLION:
    case SC_PATH_STILL:
    case SC_PATH_CHAT_REPEAT:
        return build_path_special(sc, &rng);
    }
    return false;
}

static bool init_effect_state(sc_scene *sc) {
    const sc_spec *sp = sc->spec;
    size_t bcount = sc_doc_block_count(sc->docs[0]);
    size_t pcount = sc_doc_picture_count(sc->docs[0]);
    sc->anim_pic_idx = -1;

    if (sp->effect_kind == SC_EFF_ANIM_PICTURE && pcount > 0) {
        sc->anim_pic_idx = (pcount > 1) ? 1 : 0;
        for (size_t i = 0; i < bcount; ++i) {
            sc_block_info b = sc_doc_block(sc->docs[0], i);
            if (b.is_picture && (int32_t)b.picture_index == sc->anim_pic_idx) {
                sc->anim_box = b;
                break;
            }
        }
    }
    if (sp->effect_kind == SC_EFF_FADE_IN_CONTENT && bcount > 0) {
        sc->block_first_frame = malloc(bcount * sizeof *sc->block_first_frame);
        sc->scratch_block_alpha = malloc(bcount);
        if (sc->block_first_frame == NULL || sc->scratch_block_alpha == NULL) {
            return false;
        }
        for (size_t b = 0; b < bcount; ++b) {
            sc_block_info bi = sc_doc_block(sc->docs[0], b);
            sc->block_first_frame[b] = -1;
            for (size_t f = 0; f < sc->step_count; ++f) {
                double vy0 = sc->steps[f].y;
                double vy1 = vy0 + (double)sp->view_h;
                if ((double)bi.y1 > vy0 && (double)bi.y0 < vy1) {
                    sc->block_first_frame[b] = (int32_t)f;
                    break;
                }
            }
        }
    }
    if (sp->effect_kind == SC_EFF_LATE_IMAGES && pcount > 0) {
        sc->pic_first_frame = malloc(pcount * sizeof *sc->pic_first_frame);
        sc->scratch_pic_pending = malloc(pcount * sizeof *sc->scratch_pic_pending);
        if (sc->pic_first_frame == NULL || sc->scratch_pic_pending == NULL) {
            return false;
        }
        for (size_t p = 0; p < pcount; ++p) {
            sc->pic_first_frame[p] = -1;
        }
        for (size_t b = 0; b < bcount; ++b) {
            sc_block_info bi = sc_doc_block(sc->docs[0], b);
            if (!bi.is_picture || bi.picture_index >= pcount) {
                continue;
            }
            for (size_t f = 0; f < sc->step_count; ++f) {
                double vy0 = sc->steps[f].y;
                double vy1 = vy0 + (double)sp->view_h;
                if ((double)bi.y1 > vy0 && (double)bi.y0 < vy1) {
                    sc->pic_first_frame[bi.picture_index] = (int32_t)f;
                    break;
                }
            }
        }
    }
    if (sp->effect_kind == SC_EFF_FIXED_HEADER || sp->effect_kind == SC_EFF_FIXED_FOOTER ||
        sp->effect_kind == SC_EFF_FIXED_BOTH || sp->effect_kind == SC_EFF_FLOATING_UI) {
        sc->overlay_ref = calloc((size_t)sp->view_w * sp->view_h, 4U);
        if (sc->overlay_ref == NULL) {
            return false;
        }
        size_t stride = (size_t)sp->view_w * 4U;
        if (sp->effect_kind == SC_EFF_FIXED_HEADER || sp->effect_kind == SC_EFF_FIXED_BOTH) {
            sc_effect_draw_header(sc->overlay_ref, sp->view_w, sp->view_h, stride, &sc->ui_font);
        }
        if (sp->effect_kind == SC_EFF_FIXED_FOOTER || sp->effect_kind == SC_EFF_FIXED_BOTH) {
            sc_effect_draw_footer(sc->overlay_ref, sp->view_w, sp->view_h, stride, &sc->ui_font);
        }
        if (sp->effect_kind == SC_EFF_FLOATING_UI) {
            sc_effect_draw_floating_ui(sc->overlay_ref, sp->view_w, sp->view_h, stride, &sc->ui_font);
        }
    }
    if (sp->effect_kind == SC_EFF_VIDEO) {
        sc->video_scratch = malloc((size_t)sp->view_w * (sp->view_h + 2U) * 4U);
        if (sc->video_scratch == NULL) {
            return false;
        }
    }
    return true;
}

bool sc_scene_open(const sc_spec *spec, sc_scene **out) {
    if (spec == NULL || out == NULL) {
        return false;
    }
    sc_scene *sc = calloc(1, sizeof *sc);
    if (sc == NULL) {
        return false;
    }
    sc->spec = spec;
    if (!sc_font_init(&sc->ui_font, 13.0f, true, false)) {
        sc_scene_close(sc);
        return false;
    }
    sc_doc_config cfg = {
        .kind = spec->doc_kind,
        .seed = spec->seed,
        .width = spec->doc_w,
        .height = spec->doc_h,
        .font_scale = (spec->effect_kind == SC_EFF_FRACTIONAL) ? 1.25f : 0.0f,
        .blank_y0 = 900U,
        .blank_y1 = 1680U,
    };
    if (!sc_doc_open(&cfg, &sc->docs[0])) {
        sc_scene_close(sc);
        return false;
    }
    sc->doc_count = 1U;
    if (spec->path_kind == SC_PATH_UNRELATED_PAGES) {
        cfg.seed = spec->seed ^ UINT64_C(0xF00DBABE12345678);
        if (!sc_doc_open(&cfg, &sc->docs[1])) {
            sc_scene_close(sc);
            return false;
        }
        sc->doc_count = 2U;
    }
    if (!build_path(sc) || !init_effect_state(sc)) {
        sc_scene_close(sc);
        return false;
    }
    *out = sc;
    return true;
}

void sc_scene_close(sc_scene *sc) {
    if (sc == NULL) {
        return;
    }
    for (uint32_t i = 0; i < sc->doc_count; ++i) {
        sc_doc_close(sc->docs[i]);
    }
    sc_font_deinit(&sc->ui_font);
    free(sc->steps);
    free(sc->block_first_frame);
    free(sc->pic_first_frame);
    free(sc->scratch_block_alpha);
    free(sc->scratch_pic_pending);
    free(sc->video_scratch);
    free(sc->overlay_ref);
    free(sc);
}

const sc_spec *sc_scene_spec(const sc_scene *scene) {
    return scene->spec;
}

size_t sc_scene_frame_count(const sc_scene *scene) {
    return scene->step_count;
}

sc_step_truth sc_scene_step(const sc_scene *scene, size_t index) {
    return scene->steps[index];
}

void sc_scene_render_frame(sc_scene *sc, size_t index, uint8_t *rgba, size_t stride) {
    const sc_spec *sp = sc->spec;
    sc_step_truth st = sc->steps[index];
    const sc_doc *doc = sc->docs[st.doc_index];

    if (sp->effect_kind == SC_EFF_FRACTIONAL) {
        sc_doc_render_fractional(doc, st.x, st.y, sp->view_w, sp->view_h, rgba, stride);
        return;
    }

    sc_render_opts opts = {.anim_picture_idx = sc->anim_pic_idx, .anim_frame = (uint32_t)index};
    if (sp->effect_kind == SC_EFF_FADE_IN_CONTENT && sc->block_first_frame != NULL) {
        size_t bc = sc_doc_block_count(doc);
        for (size_t b = 0; b < bc; ++b) {
            int32_t first = sc->block_first_frame[b];
            if (first <= 0) {
                sc->scratch_block_alpha[b] = 255U;
            } else if ((int32_t)index < first) {
                sc->scratch_block_alpha[b] = 0U;
            } else {
                int32_t age = (int32_t)index - first;
                sc->scratch_block_alpha[b] = (age >= 5) ? 255U : (uint8_t)(45 + age * 42);
            }
        }
        opts.block_alpha = sc->scratch_block_alpha;
        opts.block_alpha_count = bc;
    }
    if (sp->effect_kind == SC_EFF_LATE_IMAGES && sc->pic_first_frame != NULL) {
        size_t pc = sc_doc_picture_count(doc);
        for (size_t p = 0; p < pc; ++p) {
            int32_t first = sc->pic_first_frame[p];
            sc->scratch_pic_pending[p] = (first > 0 && (int32_t)index < first + 4);
        }
        opts.picture_pending = sc->scratch_pic_pending;
        opts.picture_pending_count = pc;
    }

    int32_t ix = (int32_t)floor(st.x + 0.5);
    int32_t iy = (int32_t)floor(st.y + 0.5);
    sc_doc_render_rect(doc, ix, iy, sp->view_w, sp->view_h, rgba, stride, &opts);

    switch (sp->effect_kind) {
    case SC_EFF_FADE_TOP:
        sc_effect_apply_fade(rgba, sp->view_w, sp->view_h, stride, sc_doc_background(doc), iy > 0, false);
        break;
    case SC_EFF_FADE_BOTTOM:
        sc_effect_apply_fade(rgba, sp->view_w, sp->view_h, stride, sc_doc_background(doc), false,
                             (uint32_t)iy + sp->view_h < sp->doc_h);
        break;
    case SC_EFF_FADE_BOTH:
        sc_effect_apply_fade(rgba, sp->view_w, sp->view_h, stride, sc_doc_background(doc), iy > 0,
                             (uint32_t)iy + sp->view_h < sp->doc_h);
        break;
    case SC_EFF_FIXED_HEADER:
        sc_effect_draw_header(rgba, sp->view_w, sp->view_h, stride, &sc->ui_font);
        break;
    case SC_EFF_FIXED_FOOTER:
        sc_effect_draw_footer(rgba, sp->view_w, sp->view_h, stride, &sc->ui_font);
        break;
    case SC_EFF_FIXED_BOTH:
        sc_effect_draw_header(rgba, sp->view_w, sp->view_h, stride, &sc->ui_font);
        sc_effect_draw_footer(rgba, sp->view_w, sp->view_h, stride, &sc->ui_font);
        break;
    case SC_EFF_FLOATING_UI:
        sc_effect_draw_floating_ui(rgba, sp->view_w, sp->view_h, stride, &sc->ui_font);
        break;
    case SC_EFF_POINTER_STILL:
        sc_effect_draw_pointer(rgba, sp->view_w, sp->view_h, stride, (int32_t)sp->view_w / 2, (int32_t)sp->view_h / 2);
        break;
    case SC_EFF_POINTER_MOVING: {
        double t = (double)index * 0.35;
        int32_t px = (int32_t)(sp->view_w / 2U) + (int32_t)(cos(t) * 140.0);
        int32_t py = (int32_t)(sp->view_h / 2U) + (int32_t)(sin(t * 1.4) * 160.0);
        sc_effect_draw_pointer(rgba, sp->view_w, sp->view_h, stride, px, py);
        break;
    }
    case SC_EFF_SCROLLBAR: {
        double denom = (double)(sp->doc_h - sp->view_h);
        sc_effect_draw_scrollbar(rgba, sp->view_w, sp->view_h, stride, denom > 0.0 ? st.y / denom : 0.0);
        break;
    }
    case SC_EFF_FLICKER: {
        int delta = (index % 3U == 0U) ? 0 : ((index % 3U == 1U) ? 1 : -1);
        sc_effect_apply_flicker(rgba, sp->view_w, sp->view_h, stride, delta);
        break;
    }
    case SC_EFF_NONE:
    case SC_EFF_ANIM_PICTURE:
    case SC_EFF_FADE_IN_CONTENT:
    case SC_EFF_LATE_IMAGES:
    case SC_EFF_VIDEO:
    case SC_EFF_FRACTIONAL:
        break;
    }
}

bool sc_scene_render_video_input(sc_scene *sc, size_t index, uint8_t *rgb24) {
    const sc_spec *sp = sc->spec;
    if (sc->video_scratch == NULL || index >= sc->step_count) {
        return false;
    }
    sc_step_truth st = sc->steps[index];
    int32_t lo_y = (int32_t)floor(st.y);
    double sub_y = st.y - (double)lo_y;
    size_t s_stride = (size_t)sp->view_w * 4U;
    sc_doc_render_rect(sc->docs[st.doc_index], 0, lo_y, sp->view_w, sp->view_h + 2U, sc->video_scratch, s_stride, NULL);
    sc_effect_sample_blur_rgb24(sc->video_scratch, sp->view_w, sp->view_h + 2U, s_stride, sub_y, sp->view_w, sp->view_h,
                                rgb24);
    return true;
}

void sc_scene_truth_band(const sc_scene *sc, uint32_t doc_index, int32_t x, int32_t y, uint32_t w, uint32_t h,
                         uint8_t *rgba, size_t stride) {
    const sc_spec *sp = sc->spec;
    const sc_doc *doc = sc->docs[doc_index < sc->doc_count ? doc_index : 0U];
    if (sp->effect_kind == SC_EFF_FRACTIONAL) {
        sc_doc_render_fractional(doc, (double)x, (double)y, w, h, rgba, stride);
    } else {
        sc_doc_render_rect(doc, x, y, w, h, rgba, stride, NULL);
    }
    if (sp->effect_kind == SC_EFF_FIXED_HEADER || sp->effect_kind == SC_EFF_FIXED_BOTH) {
        for (uint32_t py = 0; py < h; ++py) {
            int32_t gy = y + (int32_t)py;
            if (gy >= 0 && gy < SC_HEADER_H) {
                uint8_t *dst = rgba + (size_t)py * stride;
                const uint8_t *src = sc->overlay_ref + (size_t)gy * sp->view_w * 4U;
                for (uint32_t px = 0; px < w; ++px) {
                    int32_t gx = x + (int32_t)px;
                    if (gx >= 0 && gx < (int32_t)sp->view_w) {
                        memcpy(dst + (size_t)px * 4U, src + (size_t)gx * 4U, 4U);
                    }
                }
            }
        }
    }
    if (sp->effect_kind == SC_EFF_FIXED_FOOTER || sp->effect_kind == SC_EFF_FIXED_BOTH) {
        int32_t foot_start = (int32_t)sp->doc_h - SC_FOOTER_H;
        for (uint32_t py = 0; py < h; ++py) {
            int32_t gy = y + (int32_t)py;
            if (gy >= foot_start && gy < (int32_t)sp->doc_h) {
                int32_t vy = (int32_t)sp->view_h - SC_FOOTER_H + (gy - foot_start);
                uint8_t *dst = rgba + (size_t)py * stride;
                const uint8_t *src = sc->overlay_ref + (size_t)vy * sp->view_w * 4U;
                for (uint32_t px = 0; px < w; ++px) {
                    int32_t gx = x + (int32_t)px;
                    if (gx >= 0 && gx < (int32_t)sp->view_w) {
                        memcpy(dst + (size_t)px * 4U, src + (size_t)gx * 4U, 4U);
                    }
                }
            }
        }
    }
}

static bool px_within_tol(const uint8_t a[4], const uint8_t b[4], uint8_t tol) {
    for (int c = 0; c < 3; ++c) {
        int d = (int)a[c] - (int)b[c];
        if (d < 0) {
            d = -d;
        }
        if (d > (int)tol) {
            return false;
        }
    }
    return true;
}

static bool floating_pixel_never_clean(const sc_scene *sc, int32_t gx, int32_t gy, int32_t *out_vx, int32_t *out_vy) {
    const sc_spec *sp = sc->spec;
    bool seen_under = false;
    int32_t fx = (int32_t)sp->view_w - SC_FAB_W - SC_FAB_MARGIN;
    int32_t fy = (int32_t)sp->view_h - SC_FAB_H - SC_FAB_MARGIN;
    for (size_t i = 0; i < sc->step_count; ++i) {
        int32_t vx = gx - (int32_t)floor(sc->steps[i].x + 0.5);
        int32_t vy = gy - (int32_t)floor(sc->steps[i].y + 0.5);
        if (vx < 0 || vy < 0 || vx >= (int32_t)sp->view_w || vy >= (int32_t)sp->view_h) {
            continue;
        }
        bool in_search = (vx >= SC_SEARCH_X && vx < SC_SEARCH_X + SC_SEARCH_W && vy >= SC_SEARCH_Y &&
                          vy < SC_SEARCH_Y + SC_SEARCH_H);
        bool in_fab = (vx >= fx && vx < fx + SC_FAB_W && vy >= fy && vy < fy + SC_FAB_H);
        if (!in_search && !in_fab) {
            return false;
        }
        seen_under = true;
        *out_vx = vx;
        *out_vy = vy;
    }
    return seen_under;
}

bool sc_scene_pixel_matches(const sc_scene *sc, uint32_t doc_index, int32_t gx, int32_t gy, const uint8_t got[4],
                            const uint8_t truth[4], uint8_t tol) {
    (void)doc_index;
    if (px_within_tol(got, truth, tol)) {
        return true;
    }
    const sc_spec *sp = sc->spec;
    if (sp->effect_kind == SC_EFF_SCROLLBAR && gx >= (int32_t)(sp->view_w - SC_SCROLLBAR_W)) {
        /* Scrollbar gutter contains track or thumb pixels rather than document content. */
        return got[3] == 255U;
    }
    if (sp->effect_kind == SC_EFF_ANIM_PICTURE && sc->anim_pic_idx >= 0) {
        if (gx >= (int32_t)sc->anim_box.x0 && gx < (int32_t)sc->anim_box.x1 && gy >= (int32_t)sc->anim_box.y0 &&
            gy < (int32_t)sc->anim_box.y1) {
            return got[3] == 255U;
        }
    }
    if (sp->effect_kind == SC_EFF_FLOATING_UI && sc->overlay_ref != NULL) {
        int32_t vx = 0;
        int32_t vy = 0;
        if (floating_pixel_never_clean(sc, gx, gy, &vx, &vy)) {
            const uint8_t *ov = sc->overlay_ref + ((size_t)vy * sp->view_w + (size_t)vx) * 4U;
            return px_within_tol(got, ov, tol);
        }
    }
    return false;
}
