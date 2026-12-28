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
     SC_EFF_FADE_TOP | SC_EFF_FADE_BOTTOM, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"07a_fixed_header", "fixed 56 px header over scrolling page", 109, SC_DOC_ARTICLE, 480, 2600, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_FIXED_HEADER, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"07b_fixed_footer", "fixed 48 px footer over scrolling page", 110, SC_DOC_ARTICLE, 480, 2600, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_FIXED_FOOTER, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"07c_fixed_both", "fixed header and footer over scrolling page", 111, SC_DOC_ARTICLE, 480, 2600, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_FIXED_HEADER | SC_EFF_FIXED_FOOTER, 0, REQ_EXACT(1, 0, 0, 1.0)},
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
    {"26a_ambig_chat_cont", "chat repeat taller than view, continuous", 201, SC_DOC_AMBIG_CHAT, 480, 4200, 480, 560,
     SC_PATH_AMBIG_CHAT_CONT, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"26b_ambig_chat_jump", "chat repeat taller than view, jump to copy", 202, SC_DOC_AMBIG_CHAT, 480, 4200, 480, 560,
     SC_PATH_AMBIG_CHAT_JUMP, SC_EFF_NONE, 0, REQ_EXACT(2, 1, 6, 0.90)},
    {"27a_ambig_table_cont", "table with identical-row page, continuous", 203, SC_DOC_IDENTICAL_TABLE, 480, 2600, 480,
     560, SC_PATH_AMBIG_TABLE_CONT, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"27b_ambig_table_jump", "table with identical-row pages, jump", 204, SC_DOC_IDENTICAL_TABLE, 480, 3000, 480, 560,
     SC_PATH_AMBIG_TABLE_JUMP, SC_EFF_NONE, 0, REQ_EXACT(2, 1, 6, 0.90)},
    {"28a_ambig_grid_cont", "equal-cell calendar grid, continuous 2D", 205, SC_DOC_CALENDAR_GRID, 1400, 1400, 480, 560,
     SC_PATH_AMBIG_GRID_CONT, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"28b_ambig_grid_jump", "equal-cell calendar grid, jump into grid", 206, SC_DOC_CALENDAR_GRID, 1800, 1800, 480, 560,
     SC_PATH_AMBIG_GRID_JUMP, SC_EFF_NONE, 0, REQ_EXACT(2, 1, 6, 0.88)},
    {"29_combo_hdr_fade_anim", "fixed header + faded edges + animated pic", 207, SC_DOC_ARTICLE, 480, 2400, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_FIXED_HEADER | SC_EFF_FADE_TOP | SC_EFF_FADE_BOTTOM | SC_EFF_ANIM_PICTURE, 0,
     REQ_EXACT(1, 0, 0, 1.0)},
    {"30_combo_map_btn_video", "map with fixed buttons moving diagonally in video", 208, SC_DOC_MAP, 1400, 1400, 480,
     560, SC_PATH_MAP_VIDEO_DIAG, SC_EFF_FLOATING_UI | SC_EFF_VIDEO, 28, REQ_VIDEO(2.0, 44, 0.12, 0.065, 0, 0.98)},
    {"31_combo_dark_glass_hdr", "dark theme with translucent blurred header", 209, SC_DOC_TERMINAL, 480, 2400, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_GLASS_HEADER, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"32_combo_shrink_hdr", "header that shrinks after first scroll", 210, SC_DOC_ARTICLE, 480, 2400, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_SHRINK_HEADER, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"33_combo_autohide_hdr", "header hides going down and returns going up", 211, SC_DOC_ARTICLE, 480, 2400, 480, 560,
     SC_PATH_AUTOHIDE_SCROLL, SC_EFF_AUTOHIDE_HEADER, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"34_combo_carousel", "sideways carousel inside downward page", 212, SC_DOC_ARTICLE, 480, 2400, 480, 560,
     SC_PATH_PLAIN_DOWN, SC_EFF_CAROUSEL, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"35_real_wheel_60fps", "smooth 60 fps wheel scroll with 1..40 px steps", 213, SC_DOC_ARTICLE, 480, 2600, 480, 560,
     SC_PATH_WHEEL_60FPS, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"36_real_touchpad_fling", "touchpad flings with 300 px steps", 214, SC_DOC_ARTICLE, 480, 2800, 480, 560,
     SC_PATH_TOUCHPAD_FLING, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"37_real_overshoot_bounce", "overshoot and elastic bounce at ends", 215, SC_DOC_ARTICLE, 480, 2600, 480, 560,
     SC_PATH_OVERSHOOT_BOUNCE, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"38_real_reversals", "direction reversals every few frames", 216, SC_DOC_CODE, 480, 2600, 480, 560,
     SC_PATH_REVERSALS, SC_EFF_NONE, 0, REQ_EXACT(1, 0, 0, 1.0)},
    {"39_real_dropped_frames", "survivable frame drops then non-overlap stall", 217, SC_DOC_ARTICLE, 480, 3000, 480,
     560, SC_PATH_DROPPED_FRAMES, SC_EFF_NONE, 0, REQ_EXACT(2, 1, 3, 0.95)},
};

enum {
    SC_SCENE_COUNT = (int)(sizeof SC_SCENES / sizeof *SC_SCENES),
};

struct sc_scene {
    sc_spec spec_storage;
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
    uint8_t *overlay_ref;
    uint8_t *shrink_small_ref;
    uint8_t *floating_white;
    uint8_t *glass_ref;
    uint8_t **glass_rows; /* what each frame shows where the glass lies, rendered when first asked for */
    uint32_t hdr_h;
    uint32_t foot_h;
    int32_t carousel_y;
    int32_t carousel_h;
};

size_t sc_scene_spec_count(void) {
    return (size_t)SC_SCENE_COUNT;
}

const sc_spec *sc_scene_spec_at(size_t index) {
    return index < (size_t)SC_SCENE_COUNT ? &SC_SCENES[index] : NULL;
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

static bool push_step_cb(void *ctx, double x, double y, uint32_t doc_idx, uint32_t group, bool blank) {
    sc_scene *sc = ctx;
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

static bool init_dynamic_blocks(sc_scene *sc) {
    const sc_spec *sp = sc->spec;
    size_t bcount = sc_doc_block_count(sc->docs[0]);
    size_t pcount = sc_doc_picture_count(sc->docs[0]);
    sc->anim_pic_idx = -1;

    if ((sp->effects & SC_EFF_ANIM_PICTURE) != 0U && pcount > 0U) {
        sc->anim_pic_idx = (pcount > 1U) ? 1 : 0;
        for (size_t i = 0; i < bcount; ++i) {
            sc_block_info b = sc_doc_block(sc->docs[0], i);
            if (b.is_picture && (int32_t)b.picture_index == sc->anim_pic_idx) {
                sc->anim_box = b;
                break;
            }
        }
    }
    if ((sp->effects & SC_EFF_FADE_IN_CONTENT) != 0U && bcount > 0U) {
        sc->block_first_frame = malloc(bcount * sizeof *sc->block_first_frame);
        sc->scratch_block_alpha = malloc(bcount);
        if (sc->block_first_frame == NULL || sc->scratch_block_alpha == NULL) {
            return false;
        }
        for (size_t b = 0; b < bcount; ++b) {
            sc_block_info bi = sc_doc_block(sc->docs[0], b);
            sc->block_first_frame[b] = -1;
            for (size_t f = 0; f < sc->step_count; ++f) {
                if ((double)bi.y1 > sc->steps[f].y && (double)bi.y0 < sc->steps[f].y + (double)sp->view_h) {
                    sc->block_first_frame[b] = (int32_t)f;
                    break;
                }
            }
        }
    }
    if ((sp->effects & SC_EFF_LATE_IMAGES) != 0U && pcount > 0U) {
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
                if ((double)bi.y1 > sc->steps[f].y && (double)bi.y0 < sc->steps[f].y + (double)sp->view_h) {
                    sc->pic_first_frame[bi.picture_index] = (int32_t)f;
                    break;
                }
            }
        }
    }
    return true;
}

static bool init_overlay_refs(sc_scene *sc) {
    const sc_spec *sp = sc->spec;
    sc->hdr_h = sc_header_height(sp->view_h);
    sc->foot_h = sc_footer_height(sp->view_h);
    sc->carousel_h = sp->view_h >= 360U ? SC_CAROUSEL_H : (int32_t)(sp->view_h / 3U);
    sc->carousel_y =
        sp->doc_h > (uint32_t)(SC_CAROUSEL_Y + sc->carousel_h + 100) ? SC_CAROUSEL_Y : (int32_t)(sp->doc_h / 3U);

    uint32_t ov_mask =
        SC_EFF_FIXED_HEADER | SC_EFF_FIXED_FOOTER | SC_EFF_FLOATING_UI | SC_EFF_SHRINK_HEADER | SC_EFF_AUTOHIDE_HEADER;
    if ((sp->effects & ov_mask) != 0U) {
        sc->overlay_ref = calloc((size_t)sp->view_w * sp->view_h, 4U);
        if (sc->overlay_ref == NULL) {
            return false;
        }
        size_t stride = (size_t)sp->view_w * 4U;
        if ((sp->effects & (SC_EFF_FIXED_HEADER | SC_EFF_AUTOHIDE_HEADER)) != 0U) {
            sc_effect_draw_header(sc->overlay_ref, sp->view_w, sp->view_h, stride, &sc->ui_font, sc->hdr_h);
        }
        if ((sp->effects & SC_EFF_FIXED_FOOTER) != 0U) {
            sc_effect_draw_footer(sc->overlay_ref, sp->view_w, sp->view_h, stride, &sc->ui_font, sc->foot_h);
        }
        if ((sp->effects & SC_EFF_FLOATING_UI) != 0U) {
            sc_effect_draw_floating_ui(sc->overlay_ref, sp->view_w, sp->view_h, stride, &sc->ui_font);
            sc->floating_white = malloc((size_t)sp->view_w * sp->view_h * 4U);
            if (sc->floating_white == NULL) {
                return false;
            }
            memset(sc->floating_white, 255, (size_t)sp->view_w * sp->view_h * 4U);
            sc_effect_draw_floating_ui(sc->floating_white, sp->view_w, sp->view_h, stride, &sc->ui_font);
        }
        if ((sp->effects & SC_EFF_SHRINK_HEADER) != 0U) {
            sc_effect_draw_shrink_header(sc->overlay_ref, sp->view_w, sp->view_h, stride, &sc->ui_font, true);
            sc->shrink_small_ref = calloc((size_t)sp->view_w * SC_SHRINK_SMALL_H, 4U);
            if (sc->shrink_small_ref == NULL) {
                return false;
            }
            sc_effect_draw_shrink_header(sc->shrink_small_ref, sp->view_w, SC_SHRINK_SMALL_H, stride, &sc->ui_font,
                                         false);
        }
    }
    if ((sp->effects & SC_EFF_GLASS_HEADER) != 0U) {
        sc->glass_ref = calloc((size_t)sp->view_w * sc->hdr_h, 4U);
        if (sc->glass_ref == NULL) {
            return false;
        }
        size_t stride = (size_t)sp->view_w * 4U;
        sc_doc_render_rect(sc->docs[0], 0, 0, sp->view_w, sc->hdr_h, sc->glass_ref, stride, NULL);
        sc_effect_draw_glass_header(sc->glass_ref, sp->view_w, sc->hdr_h, stride, &sc->ui_font, sc->hdr_h);
        sc->glass_rows = calloc(sc->step_count, sizeof *sc->glass_rows);
        if (sc->glass_rows == NULL) {
            return false;
        }
    }
    if ((sp->effects & SC_EFF_VIDEO) != 0U) {
        sc->video_scratch = malloc((size_t)(sp->view_w + 2U) * (sp->view_h + 2U) * 4U);
        if (sc->video_scratch == NULL) {
            return false;
        }
    }
    return true;
}

static bool scene_open_internal(const sc_spec *spec, const sc_step_truth *custom_steps, size_t custom_count,
                                bool two_docs, sc_scene **out) {
    if (spec == NULL || out == NULL) {
        return false;
    }
    sc_scene *sc = calloc(1, sizeof *sc);
    if (sc == NULL) {
        return false;
    }
    sc->spec_storage = *spec;
    sc->spec = &sc->spec_storage;
    if (!sc_font_init(&sc->ui_font, 13.0f, true, false)) {
        sc_scene_close(sc);
        return false;
    }
    uint32_t blank_y0 = spec->doc_h / 3U;
    uint32_t blank_y1 = blank_y0 + spec->view_h + 220U;
    if (spec->doc_kind == SC_DOC_BLANK_STRETCH && spec->doc_h == 2800U && spec->view_h == 560U) {
        blank_y0 = 900U;
        blank_y1 = 1680U;
    }
    sc_doc_config cfg = {
        .kind = spec->doc_kind,
        .seed = spec->seed,
        .width = spec->doc_w,
        .height = spec->doc_h,
        .font_scale = (spec->effects & SC_EFF_FRACTIONAL) != 0U ? 1.25f : 0.0f,
        .blank_y0 = blank_y0,
        .blank_y1 = blank_y1,
    };
    if (!sc_doc_open(&cfg, &sc->docs[0])) {
        sc_scene_close(sc);
        return false;
    }
    sc->doc_count = 1U;
    if (two_docs || spec->path_kind == SC_PATH_UNRELATED_PAGES) {
        cfg.seed = spec->seed ^ UINT64_C(0xF00DBABE12345678);
        if (!sc_doc_open(&cfg, &sc->docs[1])) {
            sc_scene_close(sc);
            return false;
        }
        sc->doc_count = 2U;
    }
    if (custom_steps != NULL) {
        sc->steps = malloc(custom_count * sizeof *sc->steps);
        if (sc->steps == NULL) {
            sc_scene_close(sc);
            return false;
        }
        memcpy(sc->steps, custom_steps, custom_count * sizeof *sc->steps);
        sc->step_count = custom_count;
        sc->step_cap = custom_count;
    } else if (!sc_build_named_path(sc->spec, push_step_cb, sc)) {
        sc_scene_close(sc);
        return false;
    }
    if (!init_dynamic_blocks(sc) || !init_overlay_refs(sc)) {
        sc_scene_close(sc);
        return false;
    }
    *out = sc;
    return true;
}

bool sc_scene_open(const sc_spec *spec, sc_scene **out) {
    return scene_open_internal(spec, NULL, 0, false, out);
}

bool sc_scene_open_custom(const sc_spec *spec, const sc_step_truth *steps, size_t step_count, bool two_docs,
                          sc_scene **out) {
    return scene_open_internal(spec, steps, step_count, two_docs, out);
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
    free(sc->shrink_small_ref);
    free(sc->floating_white);
    free(sc->glass_ref);
    for (size_t i = 0; sc->glass_rows != NULL && i < sc->step_count; ++i) {
        free(sc->glass_rows[i]);
    }
    free(sc->glass_rows);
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

static void pointer_pos_for_frame(const sc_spec *sp, size_t index, int32_t *out_px, int32_t *out_py) {
    if ((sp->effects & SC_EFF_POINTER_MOVING) != 0U) {
        double t = (double)index * 0.35;
        int32_t rx = (int32_t)(sp->view_w / 3U);
        int32_t ry = (int32_t)(sp->view_h / 3U);
        *out_px = (int32_t)(sp->view_w / 2U) + (int32_t)(cos(t) * (double)rx);
        *out_py = (int32_t)(sp->view_h / 2U) + (int32_t)(sin(t * 1.4) * (double)ry);
        return;
    }
    *out_px = (int32_t)(sp->view_w / 2U);
    *out_py = (int32_t)(sp->view_h / 2U);
}

static void apply_post_effects(const sc_scene *sc, size_t index, int32_t ix, int32_t iy, sc_rgba bg, uint8_t *rgba,
                               size_t stride) {
    const sc_spec *sp = sc->spec;
    uint32_t eff = sp->effects;
    if ((eff & SC_EFF_CAROUSEL) != 0U) {
        int32_t cw = sp->doc_w > 44U ? (int32_t)sp->doc_w - 44 : (int32_t)sp->doc_w - 8;
        sc_effect_draw_carousel(rgba, sp->view_w, sp->view_h, stride, &sc->ui_font, ix, iy, 22, sc->carousel_y, cw,
                                sc->carousel_h, (uint32_t)index);
    }
    if ((eff & (SC_EFF_FADE_TOP | SC_EFF_FADE_BOTTOM)) != 0U) {
        uint32_t top_off = (eff & SC_EFF_FIXED_HEADER) != 0U ? sc->hdr_h : 0U;
        bool ftop = (eff & SC_EFF_FADE_TOP) != 0U && iy > 0;
        bool fbot = (eff & SC_EFF_FADE_BOTTOM) != 0U && (uint32_t)iy + sp->view_h < sp->doc_h;
        sc_effect_apply_fade(rgba, sp->view_w, sp->view_h, stride, bg, top_off, ftop, fbot);
    }
    if ((eff & SC_EFF_FIXED_HEADER) != 0U) {
        sc_effect_draw_header(rgba, sp->view_w, sp->view_h, stride, &sc->ui_font, sc->hdr_h);
    }
    if ((eff & SC_EFF_FIXED_FOOTER) != 0U) {
        sc_effect_draw_footer(rgba, sp->view_w, sp->view_h, stride, &sc->ui_font, sc->foot_h);
    }
    if ((eff & SC_EFF_GLASS_HEADER) != 0U) {
        sc_effect_draw_glass_header(rgba, sp->view_w, sp->view_h, stride, &sc->ui_font, sc->hdr_h);
    }
    if ((eff & SC_EFF_SHRINK_HEADER) != 0U) {
        sc_effect_draw_shrink_header(rgba, sp->view_w, sp->view_h, stride, &sc->ui_font, index == 0U || iy == 0);
    }
    if ((eff & SC_EFF_AUTOHIDE_HEADER) != 0U) {
        bool show = (index == 0U) || (sc->steps[index].y < sc->steps[index - 1U].y);
        if (show) {
            sc_effect_draw_header(rgba, sp->view_w, sp->view_h, stride, &sc->ui_font, sc->hdr_h);
        }
    }
    if ((eff & SC_EFF_FLOATING_UI) != 0U) {
        sc_effect_draw_floating_ui(rgba, sp->view_w, sp->view_h, stride, &sc->ui_font);
    }
    if ((eff & (SC_EFF_POINTER_STILL | SC_EFF_POINTER_MOVING)) != 0U) {
        int32_t px = 0;
        int32_t py = 0;
        pointer_pos_for_frame(sp, index, &px, &py);
        sc_effect_draw_pointer(rgba, sp->view_w, sp->view_h, stride, px, py);
    }
    if ((eff & SC_EFF_SCROLLBAR) != 0U) {
        double denom = (double)(sp->doc_h - sp->view_h);
        sc_effect_draw_scrollbar(rgba, sp->view_w, sp->view_h, stride, denom > 0.0 ? sc->steps[index].y / denom : 0.0);
    }
    if ((eff & SC_EFF_FLICKER) != 0U) {
        int delta = (index % 3U == 0U) ? 0 : ((index % 3U == 1U) ? 1 : -1);
        sc_effect_apply_flicker(rgba, sp->view_w, sp->view_h, stride, delta);
    }
}

void sc_scene_render_frame(const sc_scene *sc, size_t index, uint8_t *rgba, size_t stride) {
    const sc_spec *sp = sc->spec;
    sc_step_truth st = sc->steps[index];
    const sc_doc *doc = sc->docs[st.doc_index];

    if ((sp->effects & SC_EFF_FRACTIONAL) != 0U) {
        sc_doc_render_fractional(doc, st.x, st.y, sp->view_w, sp->view_h, rgba, stride);
        apply_post_effects(sc, index, (int32_t)floor(st.x + 0.5), (int32_t)floor(st.y + 0.5), sc_doc_background(doc),
                           rgba, stride);
        return;
    }

    sc_render_opts opts = {.anim_picture_idx = sc->anim_pic_idx, .anim_frame = (uint32_t)index};
    if ((sp->effects & SC_EFF_FADE_IN_CONTENT) != 0U && sc->block_first_frame != NULL) {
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
    if ((sp->effects & SC_EFF_LATE_IMAGES) != 0U && sc->pic_first_frame != NULL) {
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
    apply_post_effects(sc, index, ix, iy, sc_doc_background(doc), rgba, stride);
}

bool sc_scene_render_video_input(sc_scene *sc, size_t index, uint8_t *rgb24) {
    const sc_spec *sp = sc->spec;
    if (sc->video_scratch == NULL || index >= sc->step_count) {
        return false;
    }
    sc_step_truth st = sc->steps[index];
    int32_t lo_x = (int32_t)floor(st.x);
    int32_t lo_y = (int32_t)floor(st.y);
    double sub_x = st.x - (double)lo_x;
    double sub_y = st.y - (double)lo_y;
    uint32_t sw = sp->view_w + 2U;
    uint32_t sh = sp->view_h + 2U;
    size_t s_stride = (size_t)sw * 4U;
    sc_doc_render_rect(sc->docs[st.doc_index], lo_x, lo_y, sw, sh, sc->video_scratch, s_stride, NULL);
    sc_effect_sample_blur_2d_rgb24(sc->video_scratch, sw, sh, s_stride, sub_x, sub_y, sp->view_w, sp->view_h, rgb24);

    if ((sp->effects & SC_EFF_FLOATING_UI) != 0U) {
        size_t v_stride = (size_t)sp->view_w * 4U;
        for (uint32_t y = 0; y < sp->view_h; ++y) {
            const uint8_t *sr = rgb24 + (size_t)y * sp->view_w * 3U;
            uint8_t *dr = sc->video_scratch + (size_t)y * v_stride;
            for (uint32_t x = 0; x < sp->view_w; ++x) {
                dr[x * 4U + 0U] = sr[x * 3U + 0U];
                dr[x * 4U + 1U] = sr[x * 3U + 1U];
                dr[x * 4U + 2U] = sr[x * 3U + 2U];
                dr[x * 4U + 3U] = 255U;
            }
        }
        sc_effect_draw_floating_ui(sc->video_scratch, sp->view_w, sp->view_h, v_stride, &sc->ui_font);
        for (uint32_t y = 0; y < sp->view_h; ++y) {
            const uint8_t *sr = sc->video_scratch + (size_t)y * v_stride;
            uint8_t *dr = rgb24 + (size_t)y * sp->view_w * 3U;
            for (uint32_t x = 0; x < sp->view_w; ++x) {
                dr[x * 3U + 0U] = sr[x * 4U + 0U];
                dr[x * 3U + 1U] = sr[x * 4U + 1U];
                dr[x * 3U + 2U] = sr[x * 4U + 2U];
            }
        }
    }
    return true;
}

static void copy_overlay_band(const uint8_t *ov, uint32_t vw, int32_t x, int32_t y, uint32_t w, uint32_t h,
                              int32_t doc_y0, int32_t doc_y1, int32_t ov_y0, uint8_t *rgba, size_t stride) {
    for (uint32_t py = 0; py < h; ++py) {
        int32_t gy = y + (int32_t)py;
        if (gy < doc_y0 || gy >= doc_y1) {
            continue;
        }
        int32_t vy = ov_y0 + (gy - doc_y0);
        uint8_t *dst = rgba + (size_t)py * stride;
        const uint8_t *src = ov + (size_t)vy * vw * 4U;
        for (uint32_t px = 0; px < w; ++px) {
            int32_t gx = x + (int32_t)px;
            if (gx >= 0 && gx < (int32_t)vw) {
                memcpy(dst + (size_t)px * 4U, src + (size_t)gx * 4U, 4U);
            }
        }
    }
}

void sc_scene_truth_band(const sc_scene *sc, uint32_t doc_index, int32_t x, int32_t y, uint32_t w, uint32_t h,
                         uint8_t *rgba, size_t stride) {
    const sc_spec *sp = sc->spec;
    const sc_doc *doc = sc->docs[doc_index < sc->doc_count ? doc_index : 0U];
    if ((sp->effects & SC_EFF_FRACTIONAL) != 0U) {
        sc_doc_render_fractional(doc, (double)x, (double)y, w, h, rgba, stride);
    } else {
        sc_doc_render_rect(doc, x, y, w, h, rgba, stride, NULL);
    }
    if ((sp->effects & SC_EFF_FIXED_HEADER) != 0U && sc->overlay_ref != NULL) {
        copy_overlay_band(sc->overlay_ref, sp->view_w, x, y, w, h, 0, (int32_t)sc->hdr_h, 0, rgba, stride);
    }
    if ((sp->effects & SC_EFF_AUTOHIDE_HEADER) != 0U && sc->overlay_ref != NULL) {
        int32_t lim = (sc->step_count > 1U && sc->steps[1].y > 0.0 && sc->steps[1].y < (double)sc->hdr_h)
                          ? (int32_t)floor(sc->steps[1].y + 0.5)
                          : (int32_t)sc->hdr_h;
        copy_overlay_band(sc->overlay_ref, sp->view_w, x, y, w, h, 0, lim, 0, rgba, stride);
    }
    if ((sp->effects & SC_EFF_SHRINK_HEADER) != 0U && sc->overlay_ref != NULL) {
        copy_overlay_band(sc->overlay_ref, sp->view_w, x, y, w, h, 0, SC_SHRINK_BIG_H, 0, rgba, stride);
    }
    if ((sp->effects & SC_EFF_GLASS_HEADER) != 0U && sc->glass_ref != NULL) {
        copy_overlay_band(sc->glass_ref, sp->view_w, x, y, w, h, 0, (int32_t)sc->hdr_h, 0, rgba, stride);
    }
    if ((sp->effects & SC_EFF_FIXED_FOOTER) != 0U && sc->overlay_ref != NULL) {
        int32_t foot_start = (int32_t)(sp->doc_h - sc->foot_h);
        copy_overlay_band(sc->overlay_ref, sp->view_w, x, y, w, h, foot_start, (int32_t)sp->doc_h,
                          (int32_t)(sp->view_h - sc->foot_h), rgba, stride);
    }
}

static bool px_within_tol(const uint8_t a[4], const uint8_t b[4], uint8_t tol) {
    if (a[3] != 255U) {
        return false;
    }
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

static void apply_fade_pixel(uint8_t px[4], const sc_scene *sc, int32_t iy, int32_t vy, sc_rgba bg) {
    const sc_spec *sp = sc->spec;
    uint32_t eff = sp->effects;
    if ((eff & (SC_EFF_FADE_TOP | SC_EFF_FADE_BOTTOM)) == 0U) {
        return;
    }
    uint32_t top_off = (eff & SC_EFF_FIXED_HEADER) != 0U ? sc->hdr_h : 0U;
    uint32_t usable = sp->view_h > top_off ? sp->view_h - top_off : 0U;
    uint32_t band = 70U;
    if (band > usable / 3U) {
        band = usable / 3U;
    }
    if (band <= 1U) {
        return;
    }
    if ((eff & SC_EFF_FADE_TOP) != 0U && iy > 0 && vy >= (int32_t)top_off && vy < (int32_t)(top_off + band)) {
        float a = (float)(vy - (int32_t)top_off) / (float)(band - 1U);
        float inv = 1.0f - a;
        px[0] = (uint8_t)((float)px[0] * a + (float)bg.r * inv + 0.5f);
        px[1] = (uint8_t)((float)px[1] * a + (float)bg.g * inv + 0.5f);
        px[2] = (uint8_t)((float)px[2] * a + (float)bg.b * inv + 0.5f);
    }
    if ((eff & SC_EFF_FADE_BOTTOM) != 0U && (uint32_t)iy + sp->view_h < sp->doc_h &&
        vy >= (int32_t)(sp->view_h - band) && vy < (int32_t)sp->view_h) {
        float a = (float)(sp->view_h - 1U - (uint32_t)vy) / (float)(band - 1U);
        float inv = 1.0f - a;
        px[0] = (uint8_t)((float)px[0] * a + (float)bg.r * inv + 0.5f);
        px[1] = (uint8_t)((float)px[1] * a + (float)bg.g * inv + 0.5f);
        px[2] = (uint8_t)((float)px[2] * a + (float)bg.b * inv + 0.5f);
    }
}

static bool scrollbar_pixel_matches(const sc_scene *sc, uint32_t doc_index, int32_t gx, int32_t gy,
                                    const uint8_t got[4], uint8_t tol) {
    const sc_spec *sp = sc->spec;
    double denom = (double)(sp->doc_h - sp->view_h);
    for (size_t i = 0; i < sc->step_count; ++i) {
        if (sc->steps[i].doc_index != doc_index) {
            continue;
        }
        int32_t vx = gx - (int32_t)floor(sc->steps[i].x + 0.5);
        int32_t vy = gy - (int32_t)floor(sc->steps[i].y + 0.5);
        if (vx < (int32_t)(sp->view_w - SC_SCROLLBAR_W) || vx >= (int32_t)sp->view_w || vy < 0 ||
            vy >= (int32_t)sp->view_h) {
            continue;
        }
        double frac = denom > 0.0 ? sc->steps[i].y / denom : 0.0;
        uint8_t cand[4] = {0};
        if (sc_effect_scrollbar_pixel(sp->view_w, sp->view_h, frac, vx, vy, cand) && px_within_tol(got, cand, tol)) {
            return true;
        }
    }
    return false;
}

static bool anim_picture_pixel_matches(const sc_scene *sc, uint32_t doc_index, int32_t gx, int32_t gy,
                                       const uint8_t got[4], uint8_t tol) {
    const sc_spec *sp = sc->spec;
    const sc_doc *doc = sc->docs[doc_index < sc->doc_count ? doc_index : 0U];
    sc_rgba bg = sc_doc_background(doc);
    for (size_t i = 0; i < sc->step_count; ++i) {
        if (sc->steps[i].doc_index != doc_index) {
            continue;
        }
        int32_t ix = (int32_t)floor(sc->steps[i].x + 0.5);
        int32_t iy = (int32_t)floor(sc->steps[i].y + 0.5);
        int32_t vx = gx - ix;
        int32_t vy = gy - iy;
        if (vx < 0 || vy < 0 || vx >= (int32_t)sp->view_w || vy >= (int32_t)sp->view_h) {
            continue;
        }
        sc_render_opts opts = {.anim_picture_idx = sc->anim_pic_idx, .anim_frame = (uint32_t)i};
        uint8_t cand[4] = {0};
        sc_doc_render_rect(doc, gx, gy, 1U, 1U, cand, 4U, &opts);
        apply_fade_pixel(cand, sc, iy, vy, bg);
        if (px_within_tol(got, cand, tol)) {
            return true;
        }
    }
    return false;
}

static bool carousel_pixel_matches(const sc_scene *sc, uint32_t doc_index, int32_t gx, int32_t gy, const uint8_t got[4],
                                   const uint8_t truth[4], uint8_t tol) {
    const sc_spec *sp = sc->spec;
    const sc_doc *doc = sc->docs[doc_index < sc->doc_count ? doc_index : 0U];
    sc_rgba bg = sc_doc_background(doc);
    int32_t cw = sp->doc_w > 44U ? (int32_t)sp->doc_w - 44 : (int32_t)sp->doc_w - 8;
    for (size_t i = 0; i < sc->step_count; ++i) {
        if (sc->steps[i].doc_index != doc_index) {
            continue;
        }
        int32_t ix = (int32_t)floor(sc->steps[i].x + 0.5);
        int32_t iy = (int32_t)floor(sc->steps[i].y + 0.5);
        int32_t vx = gx - ix;
        int32_t vy = gy - iy;
        if (vx < 0 || vy < 0 || vx >= (int32_t)sp->view_w || vy >= (int32_t)sp->view_h) {
            continue;
        }
        uint8_t cand[4];
        memcpy(cand, truth, 4U);
        sc_effect_draw_carousel(cand, 1U, 1U, 4U, &sc->ui_font, gx, gy, 22, sc->carousel_y, cw, sc->carousel_h,
                                (uint32_t)i);
        apply_fade_pixel(cand, sc, iy, vy, bg);
        if (px_within_tol(got, cand, tol)) {
            return true;
        }
    }
    return false;
}

static bool pointer_pixel_never_clean_matches(const sc_scene *sc, uint32_t doc_index, int32_t gx, int32_t gy,
                                              const uint8_t got[4], uint8_t tol) {
    const sc_spec *sp = sc->spec;
    bool seen_under = false;
    bool matched = false;
    for (size_t i = 0; i < sc->step_count; ++i) {
        if (sc->steps[i].doc_index != doc_index) {
            continue;
        }
        int32_t vx = gx - (int32_t)floor(sc->steps[i].x + 0.5);
        int32_t vy = gy - (int32_t)floor(sc->steps[i].y + 0.5);
        if (vx < 0 || vy < 0 || vx >= (int32_t)sp->view_w || vy >= (int32_t)sp->view_h) {
            continue;
        }
        int32_t px = 0;
        int32_t py = 0;
        pointer_pos_for_frame(sp, i, &px, &py);
        uint8_t ptr_rgba[4] = {0};
        if (!sc_effect_pointer_pixel(vx, vy, px, py, ptr_rgba)) {
            return false;
        }
        seen_under = true;
        if (!matched && px_within_tol(got, ptr_rgba, tol)) {
            matched = true;
        }
    }
    return seen_under && matched;
}

static bool floating_px_matches_bg(const uint8_t got[4], const uint8_t ov_b[4], const uint8_t ov_w[4],
                                   const uint8_t truth[4], uint8_t tol) {
    if (got[3] != 255U) {
        return false;
    }
    for (int c = 0; c < 3; ++c) {
        int trans = (int)ov_w[c] - (int)ov_b[c];
        int exp = (int)ov_b[c] + (trans * (int)truth[c] + 127) / 255;
        int d = (int)got[c] - exp;
        if (d < 0) {
            d = -d;
        }
        int allow = (trans != 0 && tol < 1U) ? 1 : (int)tol;
        if (d > allow) {
            return false;
        }
    }
    return true;
}

static bool floating_pixel_never_clean_matches(const sc_scene *sc, int32_t gx, int32_t gy, const uint8_t got[4],
                                               const uint8_t truth[4], uint8_t tol) {
    const sc_spec *sp = sc->spec;
    bool seen_under = false;
    bool matched = false;
    int32_t sw = (int32_t)sp->view_w > SC_SEARCH_W + 40 ? SC_SEARCH_W : (int32_t)sp->view_w / 2;
    int32_t fx = (int32_t)sp->view_w - SC_FAB_W - SC_FAB_MARGIN;
    int32_t fy = (int32_t)sp->view_h - SC_FAB_H - SC_FAB_MARGIN;
    for (size_t i = 0; i < sc->step_count; ++i) {
        int32_t vx = gx - (int32_t)floor(sc->steps[i].x + 0.5);
        int32_t vy = gy - (int32_t)floor(sc->steps[i].y + 0.5);
        if (vx < 0 || vy < 0 || vx >= (int32_t)sp->view_w || vy >= (int32_t)sp->view_h) {
            continue;
        }
        bool in_search =
            (vx >= SC_SEARCH_X && vx < SC_SEARCH_X + sw && vy >= SC_SEARCH_Y && vy < SC_SEARCH_Y + SC_SEARCH_H);
        bool in_fab = (fx > 0 && fy > 0 && vx >= fx && vx < fx + SC_FAB_W && vy >= fy && vy < fy + SC_FAB_H);
        if (!in_search && !in_fab) {
            return false;
        }
        seen_under = true;
        if (!matched) {
            size_t off = ((size_t)vy * sp->view_w + (size_t)vx) * 4U;
            if (floating_px_matches_bg(got, sc->overlay_ref + off, sc->floating_white + off, truth, tol)) {
                matched = true;
            }
        }
    }
    return seen_under && matched;
}

/* Glass mixes in what lies under it, so its pixels differ from frame to frame. */
static bool glass_pixel_matches(const sc_scene *sc, size_t frame, int32_t vx, int32_t vy, const uint8_t got[4],
                                uint8_t tol) {
    size_t stride = (size_t)sc->spec->view_w * 4U;
    if (sc->glass_rows[frame] == NULL) {
        uint8_t *view = malloc(stride * sc->spec->view_h);
        if (view == NULL) {
            return false;
        }
        sc_scene_render_frame(sc, frame, view, stride);
        uint8_t *rows = realloc(view, stride * sc->hdr_h);
        sc->glass_rows[frame] = rows != NULL ? rows : view;
    }
    return px_within_tol(got, sc->glass_rows[frame] + (size_t)vy * stride + (size_t)vx * 4U, tol);
}

static bool chrome_pixel_never_clean_matches(const sc_scene *sc, uint32_t doc_index, int32_t gx, int32_t gy,
                                             const uint8_t got[4], uint8_t tol) {
    const sc_spec *sp = sc->spec;
    uint32_t eff = sp->effects;
    bool seen_under = false;
    bool matched = false;
    for (size_t i = 0; i < sc->step_count; ++i) {
        if (sc->steps[i].doc_index != doc_index) {
            continue;
        }
        int32_t vx = gx - (int32_t)floor(sc->steps[i].x + 0.5);
        int32_t vy = gy - (int32_t)floor(sc->steps[i].y + 0.5);
        if (vx < 0 || vy < 0 || vx >= (int32_t)sp->view_w || vy >= (int32_t)sp->view_h) {
            continue;
        }
        bool covered = false;
        bool glass = false;
        bool shrink_small = false;
        if ((eff & SC_EFF_FIXED_HEADER) != 0U && vy < (int32_t)sc->hdr_h) {
            covered = true;
        }
        if ((eff & SC_EFF_GLASS_HEADER) != 0U && vy < (int32_t)sc->hdr_h) {
            covered = true;
            glass = true;
        }
        if ((eff & SC_EFF_SHRINK_HEADER) != 0U) {
            bool expanded = (i == 0U || (int32_t)floor(sc->steps[i].y + 0.5) == 0);
            int32_t hh = expanded ? SC_SHRINK_BIG_H : SC_SHRINK_SMALL_H;
            if (vy < hh) {
                covered = true;
                shrink_small = !expanded;
            }
        }
        if ((eff & SC_EFF_AUTOHIDE_HEADER) != 0U) {
            bool show = (i == 0U) || (sc->steps[i].y < sc->steps[i - 1U].y);
            if (show && vy < (int32_t)sc->hdr_h) {
                covered = true;
            }
        }
        if ((eff & SC_EFF_FIXED_FOOTER) != 0U && vy >= (int32_t)(sp->view_h - sc->foot_h)) {
            covered = true;
        }
        if (!covered) {
            return false;
        }
        seen_under = true;
        if (!matched) {
            if (glass) {
                matched = glass_pixel_matches(sc, i, vx, vy, got, tol);
            } else if (shrink_small && sc->shrink_small_ref != NULL && vy < SC_SHRINK_SMALL_H) {
                const uint8_t *ov = sc->shrink_small_ref + ((size_t)vy * sp->view_w + (size_t)vx) * 4U;
                matched = px_within_tol(got, ov, tol);
            } else if (sc->overlay_ref != NULL) {
                const uint8_t *ov = sc->overlay_ref + ((size_t)vy * sp->view_w + (size_t)vx) * 4U;
                matched = px_within_tol(got, ov, tol);
            }
        }
    }
    return seen_under && matched;
}

bool sc_scene_pixel_matches(const sc_scene *sc, uint32_t doc_index, int32_t gx, int32_t gy, const uint8_t got[4],
                            const uint8_t truth[4], uint8_t tol) {
    if (got[3] != 255U) {
        return false;
    }
    if (px_within_tol(got, truth, tol)) {
        return true;
    }
    const sc_spec *sp = sc->spec;
    uint32_t eff = sp->effects;
    if ((eff & SC_EFF_SCROLLBAR) != 0U && gx >= (int32_t)(sp->view_w - SC_SCROLLBAR_W) &&
        scrollbar_pixel_matches(sc, doc_index, gx, gy, got, tol)) {
        return true;
    }
    if ((eff & SC_EFF_ANIM_PICTURE) != 0U && sc->anim_pic_idx >= 0 && gx >= (int32_t)sc->anim_box.x0 &&
        gx < (int32_t)sc->anim_box.x1 && gy >= (int32_t)sc->anim_box.y0 && gy < (int32_t)sc->anim_box.y1 &&
        anim_picture_pixel_matches(sc, doc_index, gx, gy, got, tol)) {
        return true;
    }
    if ((eff & SC_EFF_CAROUSEL) != 0U) {
        int32_t cw = sp->doc_w > 44U ? (int32_t)sp->doc_w - 44 : (int32_t)sp->doc_w - 8;
        if (gx >= 22 && gx < 22 + cw && gy >= sc->carousel_y && gy < sc->carousel_y + sc->carousel_h &&
            carousel_pixel_matches(sc, doc_index, gx, gy, got, truth, tol)) {
            return true;
        }
    }
    uint32_t chrome =
        SC_EFF_FIXED_HEADER | SC_EFF_FIXED_FOOTER | SC_EFF_GLASS_HEADER | SC_EFF_SHRINK_HEADER | SC_EFF_AUTOHIDE_HEADER;
    if ((eff & chrome) != 0U && chrome_pixel_never_clean_matches(sc, doc_index, gx, gy, got, tol)) {
        return true;
    }
    if ((eff & SC_EFF_FLOATING_UI) != 0U && sc->overlay_ref != NULL && sc->floating_white != NULL &&
        floating_pixel_never_clean_matches(sc, gx, gy, got, truth, tol)) {
        return true;
    }
    if ((eff & (SC_EFF_POINTER_STILL | SC_EFF_POINTER_MOVING)) != 0U &&
        pointer_pixel_never_clean_matches(sc, doc_index, gx, gy, got, tol)) {
        return true;
    }
    return false;
}
