#include "scenes.h"

#include <math.h>

static bool push_linear_y(sc_push_step_fn push, void *ctx, sc_rng *rng, uint32_t y0, uint32_t y1, uint32_t min_s,
                          uint32_t max_s, uint32_t doc_idx, uint32_t group) {
    uint32_t y = y0;
    if (!push(ctx, 0.0, (double)y, doc_idx, group, false)) {
        return false;
    }
    while (y < y1) {
        uint32_t step = min_s + sc_rng_u32(rng, max_s - min_s + 1U);
        y = (y + step > y1) ? y1 : y + step;
        if (!push(ctx, 0.0, (double)y, doc_idx, group, false)) {
            return false;
        }
    }
    return true;
}

static bool build_2d_paths(const sc_spec *sp, sc_push_step_fn push, void *ctx) {
    if (sp->path_kind == SC_PATH_MAP_DIAG_L) {
        for (int y = 0; y <= 560; y += 40) {
            if (!push(ctx, 520.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        for (int x = 560; x <= 1080; x += 40) {
            if (!push(ctx, (double)x, 560.0, 0, 0, false)) {
                return false;
            }
        }
        for (int k = 1; k <= 12; ++k) {
            if (!push(ctx, (double)(1080 - k * 45), (double)(560 + k * 38), 0, 0, false)) {
                return false;
            }
        }
        for (int k = 1; k <= 10; ++k) {
            if (!push(ctx, (double)(540 - k * 40), 1016.0, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_MAP_CIRCLES) {
        for (int k = 0; k <= 40; ++k) {
            double ang = (double)k * (6.283185307179586 / 40.0);
            int ix = (int)floor(460.0 + cos(ang) * 320.0 + 0.5);
            int iy = (int)floor(420.0 + sin(ang) * 320.0 + 0.5);
            if (!push(ctx, (double)ix, (double)iy, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_MAP_VIDEO_DIAG) {
        for (int k = 0; k < 5; ++k) {
            if (!push(ctx, 160.0, 120.0, 0, 0, false)) {
                return false;
            }
        }
        for (int i = 0; i < 70; ++i) {
            double t = (double)i / 69.0;
            double ease = t * t * (3.0 - 2.0 * t);
            double x = 160.0 + ease * 640.0 + 28.0 * sin(t * 6.2831853);
            double y = 120.0 + ease * 580.0;
            if (!push(ctx, x, y, 0, 0, false)) {
                return false;
            }
        }
        for (int k = 0; k < 5; ++k) {
            if (!push(ctx, 800.0, 700.0, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    /* SC_PATH_FLOATING_MAP */
    for (int y = 120; y <= 680; y += 56) {
        if (!push(ctx, 200.0, (double)y, 0, 0, false)) {
            return false;
        }
    }
    for (int x = 256; x <= 760; x += 56) {
        if (!push(ctx, (double)x, 680.0, 0, 0, false)) {
            return false;
        }
    }
    for (int y = 624; y >= 120; y -= 56) {
        if (!push(ctx, 760.0, (double)y, 0, 0, false)) {
            return false;
        }
    }
    for (int x = 704; x >= 200; x -= 56) {
        if (!push(ctx, (double)x, 120.0, 0, 0, false)) {
            return false;
        }
    }
    return true;
}

static bool build_ambig_paths(const sc_spec *sp, sc_push_step_fn push, void *ctx, sc_rng *rng) {
    uint32_t max_y = sp->doc_h - sp->view_h;
    if (sp->path_kind == SC_PATH_AMBIG_CHAT_CONT) {
        return push_linear_y(push, ctx, rng, 0, max_y, 36, 48, 0, 0);
    }
    if (sp->path_kind == SC_PATH_AMBIG_CHAT_JUMP) {
        /* Copy 1 [236..1006] and Copy 2 [1446..2216] seen in group 0; jump into Copy 3 [2656..3426]. */
        return push_linear_y(push, ctx, rng, 0, 2100, 44, 56, 0, 0) &&
               push_linear_y(push, ctx, rng, 2760, max_y, 44, 56, 0, 1);
    }
    if (sp->path_kind == SC_PATH_AMBIG_TABLE_CONT) {
        for (uint32_t y = 0; y <= max_y; y += 10U) {
            if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_AMBIG_TABLE_JUMP) {
        /* Group 0 covers first identical-row page [448..1148]; jump into second [1624..2324]. */
        for (uint32_t y = 0; y <= 780U; y += 30U) {
            if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        for (uint32_t y = 1680U; y <= max_y; y += 30U) {
            if (!push(ctx, 0.0, (double)y, 0, 1, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_AMBIG_GRID_CONT) {
        for (int x = 0; x <= 600; x += 24) {
            if (!push(ctx, (double)x, 80.0, 0, 0, false)) {
                return false;
            }
        }
        for (int k = 1; k <= 32; ++k) {
            if (!push(ctx, (double)(600 + k * 8), (double)(80 + k * 22), 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    /* SC_PATH_AMBIG_GRID_JUMP: continuous in top-left, then zero-overlap jump into identical interior. */
    for (int k = 0; k < 12; ++k) {
        if (!push(ctx, (double)(40 + k * 24), (double)(40 + k * 16), 0, 0, false)) {
            return false;
        }
    }
    for (int k = 0; k < 16; ++k) {
        if (!push(ctx, (double)(960 + k * 24), (double)(900 + k * 20), 0, 1, false)) {
            return false;
        }
    }
    return true;
}

static bool build_reversals_path(sc_push_step_fn push, void *ctx, uint32_t max_y) {
    int32_t y = 0;
    if (!push(ctx, 0.0, 0.0, 0, 0, false)) {
        return false;
    }
    for (int cyc = 0; cyc < 14 && y < (int32_t)max_y; ++cyc) {
        for (int d = 0; d < 4; ++d) {
            y = (y + 58 > (int32_t)max_y) ? (int32_t)max_y : y + 58;
            if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        if (y >= (int32_t)max_y) {
            break;
        }
        for (int u = 0; u < 2; ++u) {
            y = (y > 44) ? y - 44 : 0;
            if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
    }
    return true;
}

static bool build_real_scroll_paths(const sc_spec *sp, sc_push_step_fn push, void *ctx) {
    uint32_t max_y = sp->doc_h - sp->view_h;
    if (sp->path_kind == SC_PATH_WHEEL_60FPS) {
        static const uint32_t NOTCH[] = {1, 2, 4, 8, 14, 22, 31, 38, 40, 36, 28, 19, 11, 5, 2, 1, 0, 0};
        uint32_t y = 0;
        if (!push(ctx, 0.0, 0.0, 0, 0, false)) {
            return false;
        }
        for (int notch = 0; notch < 8 && y < max_y; ++notch) {
            for (size_t i = 0; i < sizeof NOTCH / sizeof *NOTCH; ++i) {
                y = (y + NOTCH[i] > max_y) ? max_y : y + NOTCH[i];
                if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                    return false;
                }
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_TOUCHPAD_FLING) {
        static const uint32_t STEPS[] = {
            0, 300, 260, 220, 170, 120, 70, 30, 10, 0, 300, 250, 190, 130, 80, 40, 20,
        };
        uint32_t y = 0;
        for (size_t i = 0; i < sizeof STEPS / sizeof *STEPS; ++i) {
            y = (y + STEPS[i] > max_y) ? max_y : y + STEPS[i];
            if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_OVERSHOOT_BOUNCE) {
        static const uint32_t YS[] = {
            0,    120,  260,  420,  580, 760, 940, 1120, 1300, 1480, 1660, 1840, 2040, 1940, 1880, 1960, 2040,
            1820, 1580, 1320, 1060, 800, 540, 280, 40,   0,    110,  160,  80,   0,    200,  440,  700,
        };
        for (size_t i = 0; i < sizeof YS / sizeof *YS; ++i) {
            uint32_t y = YS[i] > max_y ? max_y : YS[i];
            if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_REVERSALS) {
        return build_reversals_path(push, ctx, max_y);
    }
    if (sp->path_kind == SC_PATH_AUTOHIDE_SCROLL) {
        for (uint32_t y = 0; y <= 600U; y += 40U) {
            if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        for (int y = 550; y >= 200; y -= 50) {
            if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        for (uint32_t y = 260U; y <= max_y; y += 60U) {
            if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    /* SC_PATH_DROPPED_FRAMES: survivable 150-240 px drops in group 0, then >view-height stall into group 1. */
    static const uint32_t G0[] = {0, 48, 96, 260, 310, 520, 570, 760, 810};
    for (size_t i = 0; i < sizeof G0 / sizeof *G0; ++i) {
        if (!push(ctx, 0.0, (double)G0[i], 0, 0, false)) {
            return false;
        }
    }
    static const uint32_t G1[] = {1640, 1690, 1890, 1940, 2140, 2240, 2340, 2440};
    for (size_t i = 0; i < sizeof G1 / sizeof *G1; ++i) {
        uint32_t y = G1[i] > max_y ? max_y : G1[i];
        if (!push(ctx, 0.0, (double)y, 0, 1, false)) {
            return false;
        }
    }
    return true;
}

static bool build_break_paths(const sc_spec *sp, sc_push_step_fn push, void *ctx, sc_rng *rng) {
    uint32_t max_y = sp->doc_h - sp->view_h;
    if (sp->path_kind == SC_PATH_JUMP_NO_OVERLAP) {
        return push_linear_y(push, ctx, rng, 0, 600, 48, 64, 0, 0) &&
               push_linear_y(push, ctx, rng, 1600, max_y, 48, 64, 0, 1);
    }
    if (sp->path_kind == SC_PATH_JUMP_THEN_FILL) {
        if (!push_linear_y(push, ctx, rng, 0, 480, 56, 64, 0, 0) ||
            !push_linear_y(push, ctx, rng, 1320, 1620, 56, 64, 0, 0)) {
            return false;
        }
        for (int y = 1560; y >= 420; y -= 60) {
            if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_TABLE_ROWS) {
        uint32_t y = 0;
        if (!push(ctx, 0.0, 0.0, 0, 0, false)) {
            return false;
        }
        while (y < max_y) {
            uint32_t step = (1U + sc_rng_u32(rng, 3U)) * 28U;
            y = (y + step > max_y) ? max_y : y + step;
            if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_TABLE_JUMP) {
        for (uint32_t y = 0; y <= 448U; y += 56U) {
            if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        for (uint32_t y = 1456U; y <= 2128U; y += 56U) {
            if (!push(ctx, 0.0, (double)y, 0, 1, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_BLANK_STRETCH) {
        for (uint32_t y = 0; y <= max_y; y += 56U) {
            bool blank = (y >= 900U && y + sp->view_h <= 1680U);
            if (!push(ctx, 0.0, (double)y, 0, y >= 1120U ? 1U : 0U, blank)) {
                return false;
            }
        }
        return true;
    }
    return push_linear_y(push, ctx, rng, 0, max_y, 50, 65, 0, 0) &&
           push_linear_y(push, ctx, rng, 0, max_y, 50, 65, 1, 1);
}

static bool build_basic_paths(const sc_spec *sp, sc_push_step_fn push, void *ctx, sc_rng *rng) {
    uint32_t max_y = sp->doc_h - sp->view_h;
    if (sp->path_kind == SC_PATH_FAST_UP_DOWN) {
        static const uint32_t YS[] = {
            0, 150, 320, 480, 660, 840, 1020, 800, 520, 240, 0, 220, 460, 720, 980, 1240, 1500, 1760, 1940, 2040,
        };
        for (size_t i = 0; i < sizeof YS / sizeof *YS; ++i) {
            if (!push(ctx, 0.0, (double)YS[i], 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_SIDEWAYS) {
        for (uint32_t x = 0; x <= sp->doc_w - sp->view_w; x += 64U) {
            if (!push(ctx, (double)x, 0.0, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_SLOW_DWELL) {
        if (!push_linear_y(push, ctx, rng, 0, max_y, 32, 40, 0, 0)) {
            return false;
        }
        for (int k = 0; k < 6; ++k) {
            if (!push(ctx, 0.0, (double)max_y, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_VIDEO_EASED) {
        for (int k = 0; k < 5; ++k) {
            if (!push(ctx, 0.0, 0.0, 0, 0, false)) {
                return false;
            }
        }
        double span = (double)(max_y - 2U);
        for (int i = 0; i < 70; ++i) {
            double t = (double)i / 69.0;
            double ease = t * t * (3.0 - 2.0 * t);
            double y = (ease + 0.015 * sin(t * 12.56637) * t * (1.0 - t)) * span;
            y = y < 0.0 ? 0.0 : (y > span ? span : y);
            if (!push(ctx, 0.0, y, 0, 0, false)) {
                return false;
            }
        }
        for (int k = 0; k < 5; ++k) {
            if (!push(ctx, 0.0, span, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_FRACTIONAL) {
        double y = 0.0;
        while (y < (double)max_y - 1.0) {
            if (!push(ctx, 0.0, y, 0, 0, false)) {
                return false;
            }
            y += 37.25 + (double)sc_rng_u32(rng, 11U) * 0.35;
        }
        return push(ctx, 0.0, (double)max_y, 0, 0, false);
    }
    if (sp->path_kind == SC_PATH_TINY) {
        return push_linear_y(push, ctx, rng, 0, max_y, 24, 34, 0, 0);
    }
    if (sp->path_kind == SC_PATH_LARGE) {
        return push_linear_y(push, ctx, rng, 0, max_y, 440, 520, 0, 0);
    }
    if (sp->path_kind == SC_PATH_MILLION) {
        for (uint32_t y = 0; y < max_y; y += 900U) {
            if (!push(ctx, 0.0, (double)y, 0, 0, false)) {
                return false;
            }
        }
        return push(ctx, 0.0, (double)max_y, 0, 0, false);
    }
    if (sp->path_kind == SC_PATH_STILL) {
        for (int i = 0; i < 20; ++i) {
            if (!push(ctx, 0.0, 0.0, 0, 0, false)) {
                return false;
            }
        }
        return true;
    }
    if (sp->path_kind == SC_PATH_CHAT_REPEAT) {
        return push_linear_y(push, ctx, rng, 0, max_y, 44, 56, 0, 0);
    }
    return push_linear_y(push, ctx, rng, 0, max_y, 40, 68, 0, 0);
}

bool sc_build_named_path(const sc_spec *sp, sc_push_step_fn push, void *ctx) {
    sc_rng rng = {.state = sp->seed ^ UINT64_C(0x517CC1B727220A95)};
    switch (sp->path_kind) {
    case SC_PATH_MAP_DIAG_L:
    case SC_PATH_MAP_CIRCLES:
    case SC_PATH_FLOATING_MAP:
    case SC_PATH_MAP_VIDEO_DIAG:
        return build_2d_paths(sp, push, ctx);
    case SC_PATH_AMBIG_CHAT_CONT:
    case SC_PATH_AMBIG_CHAT_JUMP:
    case SC_PATH_AMBIG_TABLE_CONT:
    case SC_PATH_AMBIG_TABLE_JUMP:
    case SC_PATH_AMBIG_GRID_CONT:
    case SC_PATH_AMBIG_GRID_JUMP:
        return build_ambig_paths(sp, push, ctx, &rng);
    case SC_PATH_WHEEL_60FPS:
    case SC_PATH_TOUCHPAD_FLING:
    case SC_PATH_OVERSHOOT_BOUNCE:
    case SC_PATH_REVERSALS:
    case SC_PATH_AUTOHIDE_SCROLL:
    case SC_PATH_DROPPED_FRAMES:
        return build_real_scroll_paths(sp, push, ctx);
    case SC_PATH_JUMP_NO_OVERLAP:
    case SC_PATH_JUMP_THEN_FILL:
    case SC_PATH_TABLE_ROWS:
    case SC_PATH_TABLE_JUMP:
    case SC_PATH_BLANK_STRETCH:
    case SC_PATH_UNRELATED_PAGES:
        return build_break_paths(sp, push, ctx, &rng);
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
    case SC_PATH_CUSTOM:
        return build_basic_paths(sp, push, ctx, &rng);
    }
    return false;
}
