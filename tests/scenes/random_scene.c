#include "random_scene.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    RAND_MAX_STEPS = 48,
};

uint64_t sc_random_case_seed(uint64_t base_seed, uint64_t index) {
    uint64_t z = base_seed ^ (index * UINT64_C(0x9E3779B97F4A7C15) + UINT64_C(0xD1B54A32D192ED03));
    z = (z ^ (z >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94D049BB133111EB);
    return z ^ (z >> 31);
}

static size_t dsu_find(size_t *parent, size_t x) {
    while (parent[x] != x) {
        parent[x] = parent[parent[x]];
        x = parent[x];
    }
    return x;
}

static void dsu_union(size_t *parent, size_t a, size_t b) {
    size_t ra = dsu_find(parent, a);
    size_t rb = dsu_find(parent, b);
    if (ra != rb) {
        if (ra < rb) {
            parent[rb] = ra;
        } else {
            parent[ra] = rb;
        }
    }
}

static double textured_overlap_frac(const sc_spec *sp, sc_step_truth a, sc_step_truth b, uint32_t top_trim,
                                    uint32_t bot_trim, uint32_t blank_y0, uint32_t blank_y1) {
    if (a.doc_index != b.doc_index) {
        return 0.0;
    }
    double vh = (double)(sp->view_h > top_trim + bot_trim ? sp->view_h - top_trim - bot_trim : 1U);
    double vw = (double)sp->view_w;
    double ax0 = a.x;
    double ay0 = a.y + (double)top_trim;
    double bx0 = b.x;
    double by0 = b.y + (double)top_trim;

    double ox0 = ax0 > bx0 ? ax0 : bx0;
    double ox1 = (ax0 + vw) < (bx0 + vw) ? (ax0 + vw) : (bx0 + vw);
    double oy0 = ay0 > by0 ? ay0 : by0;
    double oy1 = (ay0 + vh) < (by0 + vh) ? (ay0 + vh) : (by0 + vh);
    if (ox1 <= ox0 || oy1 <= oy0) {
        return 0.0;
    }
    double ov_h = oy1 - oy0;
    if (sp->doc_kind == SC_DOC_BLANK_STRETCH && blank_y1 > blank_y0) {
        double by_lo = oy0 > (double)blank_y0 ? oy0 : (double)blank_y0;
        double by_hi = oy1 < (double)blank_y1 ? oy1 : (double)blank_y1;
        if (by_hi > by_lo) {
            ov_h -= (by_hi - by_lo);
        }
    }
    if (ov_h <= 0.0) {
        return 0.0;
    }
    return ((ox1 - ox0) * ov_h) / (vw * vh);
}

static uint32_t pick_effects(sc_rng *rng, const sc_spec *sp, bool is_2d, bool is_sideways, bool has_reversals) {
    uint32_t eff = SC_EFF_NONE;
    uint32_t roll = sc_rng_u32(rng, 10U);
    int n_eff = roll < 3U ? 0 : (roll < 8U ? 1 : 2);
    for (int k = 0; k < n_eff; ++k) {
        uint32_t pick = sc_rng_u32(rng, 12U);
        if (pick == 0U && !is_2d && !is_sideways && sp->view_h >= 240U) {
            eff |= (sc_rng_u32(rng, 3U) == 0U)
                       ? SC_EFF_FADE_TOP
                       : (sc_rng_u32(rng, 2U) == 0U ? SC_EFF_FADE_BOTTOM : (SC_EFF_FADE_TOP | SC_EFF_FADE_BOTTOM));
        } else if (pick == 1U && !is_2d && !is_sideways && sp->view_h >= 240U &&
                   (eff & (SC_EFF_GLASS_HEADER | SC_EFF_SHRINK_HEADER | SC_EFF_AUTOHIDE_HEADER)) == 0U) {
            eff |= SC_EFF_FIXED_HEADER;
        } else if (pick == 2U && !is_2d && !is_sideways && sp->view_h >= 240U) {
            eff |= SC_EFF_FIXED_FOOTER;
        } else if (pick == 3U && !is_2d && !is_sideways && sp->view_h >= 240U &&
                   (eff & (SC_EFF_FIXED_HEADER | SC_EFF_SHRINK_HEADER | SC_EFF_AUTOHIDE_HEADER)) == 0U) {
            eff |= SC_EFF_GLASS_HEADER;
        } else if (pick == 4U && !is_2d && !is_sideways && sp->view_h >= 320U &&
                   (eff & (SC_EFF_FIXED_HEADER | SC_EFF_GLASS_HEADER | SC_EFF_AUTOHIDE_HEADER)) == 0U) {
            eff |= SC_EFF_SHRINK_HEADER;
        } else if (pick == 5U && has_reversals && !is_2d && !is_sideways && sp->view_h >= 240U &&
                   (eff & (SC_EFF_FIXED_HEADER | SC_EFF_GLASS_HEADER | SC_EFF_SHRINK_HEADER)) == 0U) {
            eff |= SC_EFF_AUTOHIDE_HEADER;
        } else if (pick == 6U && sp->view_w >= 288U && sp->view_h >= 240U) {
            eff |= SC_EFF_FLOATING_UI;
        } else if (pick == 7U && (eff & SC_EFF_POINTER_MOVING) == 0U) {
            eff |= SC_EFF_POINTER_STILL;
        } else if (pick == 8U && (eff & SC_EFF_POINTER_STILL) == 0U) {
            eff |= SC_EFF_POINTER_MOVING;
        } else if (pick == 9U && sp->doc_kind == SC_DOC_ARTICLE && !is_sideways && sp->view_w >= 288U) {
            eff |= (sc_rng_u32(rng, 2U) == 0U) ? SC_EFF_ANIM_PICTURE : SC_EFF_CAROUSEL;
        } else if (pick == 10U && !is_2d && !is_sideways && sp->view_w >= 224U) {
            eff |= SC_EFF_SCROLLBAR;
        } else if (pick == 11U && (eff & SC_EFF_FRACTIONAL) == 0U) {
            eff |= SC_EFF_FLICKER;
        }
    }
    if (sp->doc_kind == SC_DOC_ARTICLE && !is_2d && !is_sideways && eff == SC_EFF_NONE && sc_rng_u32(rng, 10U) == 0U) {
        eff = SC_EFF_FRACTIONAL;
    }
    return eff;
}

static size_t build_2d_random_steps(sc_rng *rng, const sc_spec *sp, sc_step_truth *steps) {
    size_t n = 0;
    int32_t max_x = (int32_t)(sp->doc_w - sp->view_w);
    int32_t max_y = (int32_t)(sp->doc_h - sp->view_h);
    uint32_t mode = sc_rng_u32(rng, 4U);
    int32_t x = (int32_t)sc_rng_u32(rng, (uint32_t)(max_x / 2 + 1));
    int32_t y = (int32_t)sc_rng_u32(rng, (uint32_t)(max_y / 2 + 1));
    int32_t step_x = (int32_t)(16 + sc_rng_u32(rng, 28U));
    int32_t step_y = (int32_t)(16 + sc_rng_u32(rng, 28U));
    if (mode == 3U && max_x > (int32_t)sp->view_w + 40 && max_y > (int32_t)sp->view_h + 40) {
        /* 2D jump with zero overlap: two 8-frame segments. */
        x = 0;
        y = 0;
        for (int k = 0; k < 8 && n < RAND_MAX_STEPS; ++k) {
            steps[n++] = (sc_step_truth){.x = (double)x, .y = (double)y};
            x = x + 16 < max_x / 3 ? x + 16 : max_x / 3;
            y = y + 14 < max_y / 3 ? y + 14 : max_y / 3;
        }
        x = max_x - 120;
        y = max_y - 120;
        for (int k = 0; k < 8 && n < RAND_MAX_STEPS; ++k) {
            steps[n++] = (sc_step_truth){.x = (double)x, .y = (double)y};
            x = x + 15 <= max_x ? x + 15 : max_x;
            y = y + 15 <= max_y ? y + 15 : max_y;
        }
        return n;
    }
    size_t count = 14U + sc_rng_u32(rng, 14U);
    for (size_t i = 0; i < count && n < RAND_MAX_STEPS; ++i) {
        steps[n++] = (sc_step_truth){.x = (double)x, .y = (double)y};
        if (mode == 1U && i == count / 2U) {
            step_x = -step_x;
        } else if (mode == 2U && (i % 5U) == 4U) {
            int32_t tmp = step_x;
            step_x = -step_y;
            step_y = tmp;
        }
        x += step_x;
        y += step_y;
        if (x < 0) {
            x = 0;
            step_x = -step_x;
        } else if (x > max_x) {
            x = max_x;
            step_x = -step_x;
        }
        if (y < 0) {
            y = 0;
            step_y = -step_y;
        } else if (y > max_y) {
            y = max_y;
            step_y = -step_y;
        }
    }
    return n;
}

static size_t build_1d_jump_steps(sc_rng *rng, const sc_spec *sp, bool bridge, sc_step_truth *steps, bool *out_rev) {
    size_t n = 0;
    uint32_t max_y = sp->doc_h - sp->view_h;
    if (!bridge) {
        uint32_t y = 0;
        uint32_t step = 18U + sc_rng_u32(rng, 24U);
        for (int k = 0; k < 8; ++k) {
            steps[n++] = (sc_step_truth){.x = 0.0, .y = (double)y};
            y += step;
        }
        uint32_t jump_y = y + sp->view_h + 80U;
        if (jump_y > max_y - step * 7U) {
            jump_y = max_y > step * 7U ? max_y - step * 7U : max_y;
        }
        y = jump_y;
        for (int k = 0; k < 8 && n < RAND_MAX_STEPS; ++k) {
            steps[n++] = (sc_step_truth){.x = 0.0, .y = (double)y};
            y = (y + step > max_y) ? max_y : y + step;
        }
        return n;
    }
    *out_rev = true;
    uint32_t step = 28U + sc_rng_u32(rng, 20U);
    for (int k = 0; k < 6; ++k) {
        steps[n++] = (sc_step_truth){.x = 0.0, .y = (double)(k * (int)step)};
    }
    uint32_t jump_y = 5U * step + sp->view_h + 60U;
    if (jump_y > max_y) {
        jump_y = max_y;
    }
    for (int k = 0; k < 4; ++k) {
        uint32_t y = jump_y + (uint32_t)k * step;
        steps[n++] = (sc_step_truth){.x = 0.0, .y = (double)(y > max_y ? max_y : y)};
    }
    int32_t y = (int32_t)steps[n - 1U].y;
    while (y > (int32_t)(3U * step) && n < RAND_MAX_STEPS) {
        y -= (int32_t)step;
        if (y < 0) {
            y = 0;
        }
        steps[n++] = (sc_step_truth){.x = 0.0, .y = (double)y};
    }
    return n;
}

static size_t build_1d_random_steps(sc_rng *rng, const sc_spec *sp, bool sideways, bool two_docs, bool fractional,
                                    uint32_t blank_y0, uint32_t blank_y1, sc_step_truth *steps, bool *out_rev) {
    size_t n = 0;
    *out_rev = false;
    if (sideways) {
        uint32_t max_x = sp->doc_w - sp->view_w;
        uint32_t x = 0;
        uint32_t step = 20U + sc_rng_u32(rng, sp->view_w / 3U);
        while (n < 24U) {
            steps[n++] = (sc_step_truth){.x = (double)x, .y = 0.0};
            if (x >= max_x) {
                break;
            }
            x = (x + step > max_x) ? max_x : x + step;
        }
        return n;
    }
    uint32_t max_y = sp->doc_h - sp->view_h;
    if (two_docs) {
        for (uint32_t d = 0; d < 2U; ++d) {
            uint32_t y = 0;
            uint32_t step = 24U + sc_rng_u32(rng, sp->view_h / 4U);
            for (int k = 0; k < 10 && n < RAND_MAX_STEPS; ++k) {
                steps[n++] = (sc_step_truth){.x = 0.0, .y = (double)y, .doc_index = d};
                if (y >= max_y) {
                    break;
                }
                y = (y + step > max_y) ? max_y : y + step;
            }
        }
        return n;
    }
    if (sp->doc_kind == SC_DOC_BLANK_STRETCH) {
        uint32_t step = sp->view_h / 5U;
        if (step < 24U) {
            step = 24U;
        }
        for (uint32_t y = 0; y <= max_y && n < RAND_MAX_STEPS; y += step) {
            bool blank = (y >= blank_y0 && y + sp->view_h <= blank_y1);
            steps[n++] = (sc_step_truth){.x = 0.0, .y = (double)y, .blank_view = blank};
        }
        return n;
    }
    uint32_t pattern = fractional ? 0U : sc_rng_u32(rng, 7U);
    if (pattern == 6U) {
        for (int k = 0; k < 10; ++k) {
            steps[n++] = (sc_step_truth){.x = 0.0, .y = 0.0};
        }
        return n;
    }
    if ((pattern == 4U || pattern == 5U) && max_y > sp->view_h + 240U) {
        return build_1d_jump_steps(rng, sp, pattern == 5U, steps, out_rev);
    }
    double y = 0.0;
    uint32_t count = 14U + sc_rng_u32(rng, 16U);
    uint32_t max_step = (pattern == 2U) ? (sp->view_h / 2U) : (sp->view_h / 4U);
    if (max_step < 16U) {
        max_step = 16U;
    }
    for (uint32_t i = 0; i < count && n < RAND_MAX_STEPS; ++i) {
        steps[n++] = (sc_step_truth){.x = 0.0, .y = y};
        double dy = (double)(8U + sc_rng_u32(rng, max_step));
        if (fractional) {
            dy += 0.25 + (double)sc_rng_u32(rng, 3U) * 0.25;
        }
        if ((pattern == 1U || pattern == 3U) && (i % 5U == 3U || i % 5U == 4U)) {
            *out_rev = true;
            double back = fractional ? (dy * 0.6) : floor(dy * 0.6);
            y = (y > back) ? (y - back) : 0.0;
        } else {
            y = (y + dy > (double)max_y) ? (double)max_y : (y + dy);
        }
    }
    return n;
}

static double rect_periodic_frac(const sc_spec *sp, double x0, double y0, double x1, double y1) {
    double area = (x1 - x0) * (y1 - y0);
    if (area <= 0.0) {
        return 0.0;
    }
    if (sp->doc_kind == SC_DOC_IDENTICAL_TABLE) {
        double h1 = (y1 < 41.0 * 28.0 ? y1 : 41.0 * 28.0) - (y0 > 16.0 * 28.0 ? y0 : 16.0 * 28.0);
        double h2 = (y1 < 83.0 * 28.0 ? y1 : 83.0 * 28.0) - (y0 > 58.0 * 28.0 ? y0 : 58.0 * 28.0);
        double ph = (h1 > 0.0 ? h1 : 0.0) + (h2 > 0.0 ? h2 : 0.0);
        return ph / (y1 - y0);
    }
    if (sp->doc_kind == SC_DOC_CALENDAR_GRID) {
        int32_t cols = (int32_t)(sp->doc_w / 120U) + 1;
        int32_t rows = (int32_t)(sp->doc_h / 100U) + 1;
        double ix0 = 120.0;
        double iy0 = 100.0;
        double ix1 = (double)((cols - 2) * 120);
        double iy1 = (double)((rows - 2) * 100);
        double pw = (x1 < ix1 ? x1 : ix1) - (x0 > ix0 ? x0 : ix0);
        double ph = (y1 < iy1 ? y1 : iy1) - (y0 > iy0 ? y0 : iy0);
        if (pw <= 0.0 || ph <= 0.0) {
            return 0.0;
        }
        return (pw * ph) / area;
    }
    return 0.0;
}

static uint32_t count_erratic_periodic_steps(const sc_spec *sp, const sc_step_truth *steps, size_t n, uint32_t top_trim,
                                             uint32_t bot_trim, uint32_t *out_periodic_frames) {
    *out_periodic_frames = 0U;
    if (sp->doc_kind != SC_DOC_IDENTICAL_TABLE && sp->doc_kind != SC_DOC_CALENDAR_GRID) {
        return 0U;
    }
    double vh = (double)(sp->view_h > top_trim + bot_trim ? sp->view_h - top_trim - bot_trim : 1U);
    double vw = (double)sp->view_w;
    uint32_t erratic = 0U;
    for (size_t i = 1U; i < n; ++i) {
        double ox0 = steps[i - 1U].x > steps[i].x ? steps[i - 1U].x : steps[i].x;
        double ox1 = (steps[i - 1U].x + vw) < (steps[i].x + vw) ? (steps[i - 1U].x + vw) : (steps[i].x + vw);
        double oy0 = (steps[i - 1U].y + (double)top_trim) > (steps[i].y + (double)top_trim)
                         ? (steps[i - 1U].y + (double)top_trim)
                         : (steps[i].y + (double)top_trim);
        double oy1 = (steps[i - 1U].y + (double)top_trim + vh) < (steps[i].y + (double)top_trim + vh)
                         ? (steps[i - 1U].y + (double)top_trim + vh)
                         : (steps[i].y + (double)top_trim + vh);
        double ov_frac = (ox1 > ox0 && oy1 > oy0) ? rect_periodic_frac(sp, ox0, oy0, ox1, oy1) : 0.0;
        double view_frac = rect_periodic_frac(sp, steps[i].x, steps[i].y + (double)top_trim, steps[i].x + vw,
                                              steps[i].y + (double)top_trim + vh);
        if (ov_frac < 0.65 && view_frac < 0.65) {
            continue;
        }
        *out_periodic_frames += 1U;
        double dx = steps[i].x - steps[i - 1U].x;
        double dy = steps[i].y - steps[i - 1U].y;
        bool vel_changed = (i < 2U) || fabs(dx - (steps[i - 1U].x - steps[i - 2U].x)) > 1e-6 ||
                           fabs(dy - (steps[i - 1U].y - steps[i - 2U].y)) > 1e-6;
        bool large_step =
            (sp->doc_kind == SC_DOC_IDENTICAL_TABLE) ? (fabs(dy) >= 14.0) : (fabs(dx) >= 60.0 || fabs(dy) >= 50.0);
        if (vel_changed || large_step) {
            erratic += 1U;
        }
    }
    return erratic;
}

static void derive_truth_expectations(sc_spec *sp, sc_step_truth *steps, size_t n, uint32_t blank_y0,
                                      uint32_t blank_y1) {
    uint32_t top_trim = 0;
    uint32_t bot_trim = 0;
    if ((sp->effects & (SC_EFF_FIXED_HEADER | SC_EFF_GLASS_HEADER)) != 0U) {
        top_trim = sc_header_height(sp->view_h);
    } else if ((sp->effects & SC_EFF_SHRINK_HEADER) != 0U) {
        top_trim = SC_SHRINK_SMALL_H;
    }
    if ((sp->effects & SC_EFF_FIXED_FOOTER) != 0U) {
        bot_trim = sc_footer_height(sp->view_h);
    }

    size_t parent[RAND_MAX_STEPS];
    for (size_t i = 0; i < n; ++i) {
        parent[i] = i;
    }
    uint32_t blank_frames = 0;
    double min_ov = (sp->doc_kind == SC_DOC_BLANK_STRETCH) ? 0.01 : 0.15;
    for (size_t i = 0; i < n; ++i) {
        if (steps[i].blank_view) {
            blank_frames += 1U;
            continue;
        }
        for (size_t j = i + 1U; j < n; ++j) {
            if (steps[j].blank_view) {
                continue;
            }
            if (textured_overlap_frac(sp, steps[i], steps[j], top_trim, bot_trim, blank_y0, blank_y1) >= min_ov) {
                dsu_union(parent, i, j);
            }
        }
    }

    size_t root_to_group[RAND_MAX_STEPS];
    bool seen_root[RAND_MAX_STEPS] = {false};
    uint32_t groups = 0;
    for (size_t i = 0; i < n; ++i) {
        if (steps[i].blank_view) {
            steps[i].truth_group = groups > 0U ? groups - 1U : 0U;
            continue;
        }
        size_t r = dsu_find(parent, i);
        if (!seen_root[r]) {
            seen_root[r] = true;
            root_to_group[r] = groups++;
        }
        steps[i].truth_group = (uint32_t)root_to_group[r];
    }
    if (groups == 0U) {
        groups = 1U;
    }

    uint32_t jump_gaps = 0;
    for (size_t i = 1U; i < n; ++i) {
        if (!steps[i - 1U].blank_view && !steps[i].blank_view &&
            textured_overlap_frac(sp, steps[i - 1U], steps[i], top_trim, bot_trim, blank_y0, blank_y1) < 0.15) {
            jump_gaps += 1U;
        }
    }
    uint32_t transitions = jump_gaps > (groups - 1U) ? jump_gaps : (groups - 1U);

    bool frac = (sp->effects & SC_EFF_FRACTIONAL) != 0U;
    bool flk = (sp->effects & SC_EFF_FLICKER) != 0U;
    uint32_t periodic_frames = 0U;
    uint32_t erratic_periodic = count_erratic_periodic_steps(sp, steps, n, top_trim, bot_trim, &periodic_frames);
    uint32_t max_lost = blank_frames + transitions * 3U;
    uint32_t max_parts = 0U;
    double min_seen = blank_frames > 0U ? 0.72 : (groups > 1U ? 0.88 : (frac ? 0.98 : 1.0));
    if (erratic_periodic > 0U) {
        /* Erratic walks through pixel-identical periodic bands may honestly hold LOST or split. */
        max_lost = n > 0U ? (uint32_t)(n - 1U) : 0U;
        max_parts = groups + periodic_frames;
        min_seen = 0.20;
    }

    sp->req = (sc_requirement){
        .expected_parts = groups,
        .expected_breaks = groups - 1U,
        .max_parts = max_parts,
        .max_place_err_px = frac ? 1.0 : 0.0,
        .pixel_tol = frac ? 36U : (flk ? 1U : 0U),
        .max_diff_row_frac = frac ? 0.05 : 0.0,
        .max_diff_px_frac = frac ? 0.02 : 0.0,
        .min_seen_frac = min_seen,
        .max_false_joins = 0U,
        .max_lost_frames = max_lost,
        .max_peak_rss_mb = 100.0,
        .require_exact_pixels = !frac,
        .uses_ffmpeg = false,
    };
}

bool sc_random_open(uint64_t case_seed, char *name_buf, size_t name_cap, sc_scene **out) {
    static const uint32_t VIEW_WS[] = {192, 240, 288, 360, 440, 480};
    static const uint32_t VIEW_HS[] = {192, 240, 288, 360, 440};
    static const sc_doc_kind KINDS[] = {
        SC_DOC_ARTICLE,    SC_DOC_ARTICLE_UNIFORM, SC_DOC_TERMINAL,      SC_DOC_TABLE,
        SC_DOC_MAP,        SC_DOC_BLANK_STRETCH,   SC_DOC_CHAT,          SC_DOC_CODE,
        SC_DOC_AMBIG_CHAT, SC_DOC_IDENTICAL_TABLE, SC_DOC_CALENDAR_GRID,
    };

    sc_rng rng = {.state = case_seed ^ UINT64_C(0x517CC1B727220A95)};
    sc_doc_kind kind = KINDS[sc_rng_u32(&rng, (uint32_t)(sizeof KINDS / sizeof *KINDS))];
    uint32_t vw = VIEW_WS[sc_rng_u32(&rng, (uint32_t)(sizeof VIEW_WS / sizeof *VIEW_WS))];
    uint32_t vh = VIEW_HS[sc_rng_u32(&rng, (uint32_t)(sizeof VIEW_HS / sizeof *VIEW_HS))];
    bool is_2d = (kind == SC_DOC_MAP || kind == SC_DOC_CALENDAR_GRID);
    bool is_sideways = (!is_2d && (kind == SC_DOC_ARTICLE || kind == SC_DOC_CODE) && sc_rng_u32(&rng, 7U) == 0U);
    bool two_docs = (kind == SC_DOC_ARTICLE_UNIFORM && !is_sideways && sc_rng_u32(&rng, 2U) == 0U);

    uint32_t doc_w = is_2d ? (vw + 360U + sc_rng_u32(&rng, 160U)) : (is_sideways ? vw * 3U : vw);
    uint32_t doc_h = is_2d ? (vh + 360U + sc_rng_u32(&rng, 160U)) : (is_sideways ? vh : vh * 3U + 320U);
    if (kind == SC_DOC_BLANK_STRETCH) {
        doc_h = vh * 3U + 480U;
    }
    uint32_t blank_y0 = doc_h / 3U;
    uint32_t blank_y1 = blank_y0 + vh + 220U;

    int name_n = snprintf(name_buf, name_cap, "rnd_%016llx", (unsigned long long)case_seed);
    if (name_n < 0 || (size_t)name_n >= name_cap) {
        return false;
    }
    sc_spec sp = {
        .name = name_buf,
        .summary = "seeded random scene",
        .seed = case_seed,
        .doc_kind = kind,
        .doc_w = doc_w,
        .doc_h = doc_h,
        .view_w = vw,
        .view_h = vh,
        .path_kind = SC_PATH_CUSTOM,
        .effects = SC_EFF_NONE,
        .crf = 0U,
    };

    /* Pick effects once before generating steps so SC_EFF_FRACTIONAL matches step coordinates. */
    sp.effects = pick_effects(&rng, &sp, is_2d, is_sideways, true);

    sc_step_truth steps[RAND_MAX_STEPS];
    bool has_rev = false;
    size_t n = 0;
    if (is_2d) {
        n = build_2d_random_steps(&rng, &sp, steps);
    } else {
        bool frac = (sp.effects & SC_EFF_FRACTIONAL) != 0U;
        n = build_1d_random_steps(&rng, &sp, is_sideways, two_docs, frac, blank_y0, blank_y1, steps, &has_rev);
    }
    if (!has_rev) {
        sp.effects &= ~(uint32_t)SC_EFF_AUTOHIDE_HEADER;
    }
    derive_truth_expectations(&sp, steps, n, blank_y0, blank_y1);
    return sc_scene_open_custom(&sp, steps, n, two_docs, out);
}
