#define _POSIX_C_SOURCE 200809L

#include "engine/mark.h"

#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <umber-shell/plat.h>
#include <umber.h>
#include <umber/cpu.h>

#include "engine/datamatrix.h"

#define MARK_RGBA(r, g, b, a) ((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16) | ((uint32_t)(a) << 24))

enum {
    MARK_MIN_CODE_WIDTH = 80,
    MARK_HEIGHT_MODULES = 40,
    MARK_PLATE_NORMAL_MODULES = 30,
    MARK_PLATE_LARGE_MODULES = 34,
    MARK_WORDS_MIN_MODULES = 120,
    MARK_WIDE_MIN_MODULES = 200,
    MARK_MOD_MIN = 2,
    MARK_MOD_MAX = 6,
    MARK_MAX_HEIGHT = MARK_HEIGHT_MODULES * MARK_MOD_MAX,
    MARK_MAX_BAND_BYTES = 4 * 1024 * 1024,
};

typedef enum mark_mode {
    MARK_MODE_PATTERN_ONLY = 0,
    MARK_MODE_CODE_ONLY,
    MARK_MODE_FULL,
} mark_mode;

/* Visual look parameters isolated here so switching to another gallery option is a local edit. */
typedef struct mark_look {
    uint32_t bg;
    uint32_t outer_edge;
    uint32_t ink;
    uint32_t sub_text;
    uint32_t rule;
    uint32_t accent;
    uint32_t plate_light;
    uint32_t plate_dark;
} mark_look;

/* Chosen option (gallery C: Folio colophon, warm parchment with double-ink rules). */
static const mark_look active_look = {
    .bg = MARK_RGBA(242, 237, 228, 255),
    .outer_edge = MARK_RGBA(250, 248, 244, 255),
    .ink = MARK_RGBA(28, 32, 38, 255),
    .sub_text = MARK_RGBA(82, 88, 98, 255),
    .rule = MARK_RGBA(168, 160, 148, 255),
    .accent = MARK_RGBA(140, 84, 52, 255),
    .plate_light = MARK_RGBA(255, 255, 255, 255),
    .plate_dark = MARK_RGBA(28, 32, 38, 255),
};

typedef struct mark_layout {
    mark_mode mode;
    uint32_t width;
    uint32_t height;
    uint32_t mod_px;
    uint32_t border_px;
    uint32_t chrome_px;
    uint32_t margin_px;
    bool show_badge;
} mark_layout;

typedef struct plate_box {
    uint32_t x;
    uint32_t y;
    uint32_t size;
    uint32_t plate_modules;
} plate_box;

/* Process-wide font discovery and CPU rasteriser cache, released at exit for leak-free runs. */
typedef struct text_cache {
    bool ready;
    ush_font_set fonts;
    umber *measure;
    umber_cpu *cpu;
} text_cache;

static pthread_mutex_t text_cache_mu = PTHREAD_MUTEX_INITIALIZER;
static text_cache shared_text_cache = {0};

static void text_cache_cleanup(void) {
    pthread_mutex_lock(&text_cache_mu);
    umber_cpu_close(shared_text_cache.cpu);
    umber_close(shared_text_cache.measure);
    ush_font_set_deinit(&shared_text_cache.fonts);
    shared_text_cache = (text_cache){0};
    pthread_mutex_unlock(&text_cache_mu);
}

static void text_cache_ensure_locked(void) {
    if (shared_text_cache.ready) {
        return;
    }
    shared_text_cache.ready = true;
    (void)atexit(text_cache_cleanup);

    ush_font_discover_config fcfg = {0};
    if (ush_fonts_discover(&fcfg, &shared_text_cache.fonts) != USH_OK || shared_text_cache.fonts.count == 0) {
        ush_font_set_deinit(&shared_text_cache.fonts);
        return;
    }

    char why[128] = "";
    int count = (int)shared_text_cache.fonts.count;
    shared_text_cache.measure = umber_open(NULL, shared_text_cache.fonts.faces, count, why, sizeof why);
    shared_text_cache.cpu = umber_cpu_open(shared_text_cache.fonts.faces, count, why, sizeof why);
    if (shared_text_cache.measure == NULL || shared_text_cache.cpu == NULL) {
        umber_cpu_close(shared_text_cache.cpu);
        umber_close(shared_text_cache.measure);
        shared_text_cache.cpu = NULL;
        shared_text_cache.measure = NULL;
    }
}

static double clamp_scale(double scale) {
    if (scale < 1.0) {
        return 1.0;
    }
    if (scale > 3.0) {
        return 3.0;
    }
    return scale;
}

static mark_layout layout_from_mod(uint32_t width, uint32_t mod_px) {
    uint32_t border = mod_px / 2U;
    bool has_words = width >= MARK_WORDS_MIN_MODULES * mod_px;
    bool wide = width >= MARK_WIDE_MIN_MODULES * mod_px;
    return (mark_layout){
        .mode = has_words ? MARK_MODE_FULL : MARK_MODE_CODE_ONLY,
        .width = width,
        .height = MARK_HEIGHT_MODULES * mod_px,
        .mod_px = mod_px,
        .border_px = border,
        .chrome_px = border * 5U,
        .margin_px = wide ? mod_px * 8U : mod_px * 6U,
        .show_badge = wide,
    };
}

static mark_layout compute_layout(uint32_t width, double scale) {
    double s = clamp_scale(scale);
    long pref_l = lround(2.0 * s);
    uint32_t pref_mod =
        (uint32_t)(pref_l < MARK_MOD_MIN ? MARK_MOD_MIN : (pref_l > MARK_MOD_MAX ? MARK_MOD_MAX : pref_l));

    uint32_t mod_px = 0;
    if (width >= MARK_HEIGHT_MODULES * pref_mod) {
        mod_px = pref_mod;
    } else if (width >= MARK_MIN_CODE_WIDTH) {
        mod_px = width / MARK_HEIGHT_MODULES;
        if (mod_px < MARK_MOD_MIN) {
            mod_px = MARK_MOD_MIN;
        }
        if (mod_px > pref_mod) {
            mod_px = pref_mod;
        }
    }

    if (mod_px > 0) {
        return layout_from_mod(width, mod_px);
    }

    long h_l = lround(28.0 * s);
    if (h_l < 24) {
        h_l = 24;
    }
    if (h_l > 84) {
        h_l = 84;
    }
    uint32_t height = (uint32_t)(h_l & ~1L);
    uint32_t border = pref_mod / 2U;
    if (border * 10U + 6U > height) {
        border = 1U;
    }
    return (mark_layout){
        .mode = MARK_MODE_PATTERN_ONLY,
        .width = width,
        .height = height,
        .mod_px = 0,
        .border_px = border,
        .chrome_px = border * 5U,
        .margin_px = 0,
        .show_badge = false,
    };
}

static plate_box compute_plate(const mark_layout *lo, uint8_t sym_dim) {
    uint32_t plate_mod = sym_dim <= 26U ? MARK_PLATE_NORMAL_MODULES : MARK_PLATE_LARGE_MODULES;
    uint32_t size = plate_mod * lo->mod_px;
    uint32_t y = (lo->height - size) / 2U;
    uint32_t x = (lo->mode == MARK_MODE_FULL) ? lo->margin_px : (lo->width - size) / 2U;
    return (plate_box){
        .x = x,
        .y = y,
        .size = size,
        .plate_modules = plate_mod,
    };
}

static uint32_t read_rgba_px(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void write_rgba_px(uint8_t *p, uint32_t col) {
    p[0] = (uint8_t)(col & 0xFFU);
    p[1] = (uint8_t)((col >> 8) & 0xFFU);
    p[2] = (uint8_t)((col >> 16) & 0xFFU);
    p[3] = (uint8_t)((col >> 24) & 0xFFU);
}

static void fill_span(uint8_t *rgba, size_t stride, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint32_t col) {
    for (uint32_t y = y0; y < y0 + h; ++y) {
        uint8_t *row = rgba + (size_t)y * stride + (size_t)x0 * 4U;
        for (uint32_t x = 0; x < w; ++x) {
            write_rgba_px(row + (size_t)x * 4U, col);
        }
    }
}

static uint32_t chrome_row_color(const mark_layout *lo, uint32_t local_y) {
    uint32_t b = lo->border_px;
    if (local_y < b) {
        return active_look.outer_edge;
    }
    if (local_y < b * 3U) {
        return active_look.ink;
    }
    if (local_y < b * 4U) {
        return active_look.bg;
    }
    return active_look.rule;
}

static void paint_chrome(const mark_layout *lo, uint8_t *rgba, size_t stride) {
    fill_span(rgba, stride, 0, 0, lo->width, lo->height, active_look.bg);
    for (uint32_t y = 0; y < lo->chrome_px; ++y) {
        uint32_t col = chrome_row_color(lo, y);
        uint8_t *top = rgba + (size_t)y * stride;
        uint8_t *bot = rgba + (size_t)(lo->height - 1U - y) * stride;
        for (uint32_t x = 0; x < lo->width; ++x) {
            write_rgba_px(top + (size_t)x * 4U, col);
            write_rgba_px(bot + (size_t)x * 4U, col);
        }
    }

    uint32_t b = lo->border_px;
    uint32_t step = lo->mod_px > 0 ? lo->mod_px : 2U;
    uint32_t tick_offset = step * 8U;
    uint32_t tick_period = step * 12U;
    uint32_t tick_h = b * 2U;
    if (lo->chrome_px + tick_h < lo->height / 2U && lo->width > tick_offset * 2U) {
        for (uint32_t x = tick_offset; x + tick_offset < lo->width; x += tick_period) {
            fill_span(rgba, stride, x, lo->chrome_px, b, tick_h, active_look.rule);
            fill_span(rgba, stride, x, lo->height - lo->chrome_px - tick_h, b, tick_h, active_look.rule);
        }
    }

    if (lo->mode == MARK_MODE_PATTERN_ONLY) {
        uint32_t mid_y = lo->height / 2U;
        uint32_t bar_h = b * 2U;
        uint32_t pad = lo->width >= 16U ? 6U : 2U;
        if (bar_h < 2U) {
            bar_h = 2U;
        }
        fill_span(rgba, stride, pad, mid_y - bar_h / 2U, lo->width - pad * 2U, bar_h, active_look.accent);
    }
}

static bool verify_chrome(const mark_layout *lo, const uint8_t *rgba, size_t stride) {
    for (uint32_t y = 0; y < lo->chrome_px; ++y) {
        uint32_t expect = chrome_row_color(lo, y);
        const uint8_t *top = rgba + (size_t)y * stride;
        const uint8_t *bot = rgba + (size_t)(lo->height - 1U - y) * stride;
        for (uint32_t x = 0; x < lo->width; ++x) {
            if (read_rgba_px(top + (size_t)x * 4U) != expect || read_rgba_px(bot + (size_t)x * 4U) != expect) {
                return false;
            }
        }
    }
    return true;
}

static void paint_plate_brackets(const mark_layout *lo, const plate_box *plate, uint8_t *rgba, size_t stride) {
    uint32_t b = lo->border_px;
    uint32_t gap = b * 3U;
    uint32_t len = b * 7U;
    if (plate->x < gap || plate->y < lo->chrome_px + gap) {
        return;
    }
    if (plate->x + plate->size + gap > lo->width || plate->y + plate->size + gap + lo->chrome_px > lo->height) {
        return;
    }
    uint32_t x0 = plate->x - gap;
    uint32_t y0 = plate->y - gap;
    uint32_t x1 = plate->x + plate->size + gap;
    uint32_t y1 = plate->y + plate->size + gap;
    fill_span(rgba, stride, x0, y0, len, b, active_look.accent);
    fill_span(rgba, stride, x0, y0, b, len, active_look.accent);
    fill_span(rgba, stride, x1 - len, y0, len, b, active_look.accent);
    fill_span(rgba, stride, x1 - b, y0, b, len, active_look.accent);
    fill_span(rgba, stride, x0, y1 - b, len, b, active_look.accent);
    fill_span(rgba, stride, x0, y1 - len, b, len, active_look.accent);
    fill_span(rgba, stride, x1 - len, y1 - b, len, b, active_look.accent);
    fill_span(rgba, stride, x1 - b, y1 - len, b, len, active_look.accent);
}

static void paint_datamatrix(const mark_layout *lo, const rot_dm_symbol *sym, const plate_box *plate, uint8_t *rgba,
                             size_t stride) {
    fill_span(rgba, stride, plate->x, plate->y, plate->size, plate->size, active_look.plate_light);
    uint32_t dm_x = plate->x + ((plate->plate_modules - sym->cols) / 2U) * lo->mod_px;
    uint32_t dm_y = plate->y + ((plate->plate_modules - sym->rows) / 2U) * lo->mod_px;
    for (uint8_t r = 0; r < sym->rows; ++r) {
        for (uint8_t c = 0; c < sym->cols; ++c) {
            if (rot_dm_get(sym, r, c) != 0) {
                fill_span(rgba, stride, dm_x + (uint32_t)c * lo->mod_px, dm_y + (uint32_t)r * lo->mod_px, lo->mod_px,
                          lo->mod_px, active_look.plate_dark);
            }
        }
    }
    paint_plate_brackets(lo, plate, rgba, stride);
}

static void pick_words(umber *measure, float text_w, float head_sz, float sub_sz, uint32_t lost, char *line1,
                       size_t cap1, char *line2, size_t cap2) {
    static const char *const heads[2] = {
        "The capture lost its place here",
        "Capture lost its place",
    };
    line1[0] = '\0';
    for (size_t i = 0; i < 2U; ++i) {
        umber_extent ex = umber_measure(measure, heads[i], (uint32_t)strlen(heads[i]), head_sz, 600,
                                        USH_FONT_FAMILY_SANS, 0.0f, NULL, 0);
        if (ex.width <= text_w) {
            snprintf(line1, cap1, "%s", heads[i]);
            break;
        }
    }
    if (line1[0] == '\0') {
        umber_ellipsize(measure, heads[1], (uint32_t)strlen(heads[1]), head_sz, 600, USH_FONT_FAMILY_SANS, text_w,
                        UMBER_ELLIPSIZE_END, line1, cap1, NULL);
    }

    char subs[3][160];
    if (lost == 0U) {
        snprintf(subs[0], sizeof subs[0], "What follows is real, but rows may be missing in between.");
        snprintf(subs[1], sizeof subs[1], "What follows is real; rows may be missing.");
        snprintf(subs[2], sizeof subs[2], "Rows may be missing here.");
    } else if (lost == 1U) {
        snprintf(subs[0], sizeof subs[0],
                 "What follows is real, but rows may be missing in between. 1 frame could not be placed.");
        snprintf(subs[1], sizeof subs[1], "Rows may be missing in between. 1 frame lost.");
        snprintf(subs[2], sizeof subs[2], "Rows may be missing, 1 frame lost.");
    } else {
        snprintf(subs[0], sizeof subs[0],
                 "What follows is real, but rows may be missing in between. %u frames could not be placed.", lost);
        snprintf(subs[1], sizeof subs[1], "Rows may be missing in between. %u frames lost.", lost);
        snprintf(subs[2], sizeof subs[2], "Rows may be missing, %u frames lost.", lost);
    }
    line2[0] = '\0';
    for (size_t i = 0; i < 3U; ++i) {
        umber_extent ex = umber_measure(measure, subs[i], (uint32_t)strlen(subs[i]), sub_sz, 400, USH_FONT_FAMILY_SANS,
                                        0.0f, NULL, 0);
        if (ex.width <= text_w) {
            snprintf(line2, cap2, "%s", subs[i]);
            break;
        }
    }
    if (line2[0] == '\0') {
        umber_ellipsize(measure, subs[2], (uint32_t)strlen(subs[2]), sub_sz, 400, USH_FONT_FAMILY_SANS, text_w,
                        UMBER_ELLIPSIZE_END, line2, cap2, NULL);
    }
}

static uint32_t build_word_commands(const mark_layout *lo, const rot_mark *mark, umber *measure, uint32_t region_w,
                                    uint32_t region_h, char line1[128], char line2[160], char badge[48],
                                    umber_command cmds[5]) {
    float m = (float)lo->mod_px;
    float b = (float)lo->border_px;
    float head_sz = (lo->show_badge ? 7.5f : 6.75f) * m;
    float sub_sz = (lo->show_badge ? 6.25f : 5.5f) * m;
    float badge_sz = 5.75f * m;

    badge[0] = '\0';
    umber_extent badge_ex = {0};
    float badge_box_w = 0.0f;
    bool draw_badge = false;
    if (lo->show_badge && mark->break_count > 0U) {
        snprintf(badge, 48U, "Break %u of %u", mark->break_number, mark->break_count);
        badge_ex =
            umber_measure(measure, badge, (uint32_t)strlen(badge), badge_sz, 600, USH_FONT_FAMILY_MONO, 0.0f, NULL, 0);
        badge_box_w = ceilf(badge_ex.width) + 9.0f * m;
        if ((float)region_w > badge_box_w + 120.0f * m) {
            draw_badge = true;
        }
    }

    float text_w = draw_badge ? ((float)region_w - badge_box_w - 10.0f * m) : ((float)region_w - 4.0f * m);
    pick_words(measure, text_w - 4.0f * m, head_sz, sub_sz, mark->lost_frames, line1, 128U, line2, 160U);

    uint32_t n = 0;
    cmds[n++] = (umber_command){
        .kind = UMBER_FILL,
        .x = 0.0f,
        .y = 0.0f,
        .w = (float)region_w,
        .h = (float)region_h,
        .colour = active_look.bg,
    };
    float mid = (float)region_h * 0.5f;
    if (line1[0] != '\0') {
        cmds[n++] = (umber_command){
            .kind = UMBER_TEXT,
            .x = 0.0f,
            .y = mid - (lo->show_badge ? 9.0f : 8.0f) * m,
            .w = text_w,
            .h = 11.0f * m,
            .colour = active_look.ink,
            .p = {head_sz, 600.0f, 0.0f, 0.0f},
            .ref = USH_FONT_FAMILY_SANS,
            .length = (uint32_t)strlen(line1),
            .text = line1,
        };
    }
    if (line2[0] != '\0') {
        cmds[n++] = (umber_command){
            .kind = UMBER_TEXT,
            .x = 0.0f,
            .y = mid + (lo->show_badge ? 2.5f : 1.5f) * m,
            .w = text_w,
            .h = 10.0f * m,
            .colour = active_look.sub_text,
            .p = {sub_sz, 400.0f, 0.0f, 0.0f},
            .ref = USH_FONT_FAMILY_SANS,
            .length = (uint32_t)strlen(line2),
            .text = line2,
        };
    }
    if (draw_badge) {
        float box_h = 12.0f * m;
        float box_x = (float)region_w - badge_box_w - 4.0f * m;
        float box_y = mid - box_h * 0.5f;
        float radius = 1.5f * m;
        cmds[n++] = (umber_command){
            .kind = UMBER_BORDER,
            .x = box_x,
            .y = box_y,
            .w = badge_box_w,
            .h = box_h,
            .radii = {radius, radius, radius, radius},
            .colour = active_look.rule,
            .p = {b, 0.0f, 0.0f, 0.0f},
        };
        cmds[n++] = (umber_command){
            .kind = UMBER_TEXT,
            .x = box_x + 4.5f * m,
            .y = box_y,
            .w = badge_ex.width + 4.0f * m,
            .h = box_h,
            .colour = active_look.accent,
            .p = {badge_sz, 600.0f, 0.0f, 0.0f},
            .ref = USH_FONT_FAMILY_MONO,
            .length = (uint32_t)strlen(badge),
            .text = badge,
        };
    }
    return n;
}

static void paint_words(const mark_layout *lo, const rot_mark *mark, const plate_box *plate, uint8_t *rgba,
                        size_t stride) {
    uint32_t m = lo->mod_px;
    uint32_t b = lo->border_px;
    uint32_t sep_x = plate->x + plate->size + (lo->show_badge ? m * 8U : m * 5U);
    fill_span(rgba, stride, sep_x, plate->y + m, b, plate->size - m * 2U, active_look.rule);

    uint32_t text_x = sep_x + b + (lo->show_badge ? m * 7U : m * 5U);
    uint32_t region_y = lo->chrome_px + b * 2U;
    if (text_x + m * 12U >= lo->width || region_y * 2U >= lo->height) {
        return;
    }

    pthread_mutex_lock(&text_cache_mu);
    text_cache_ensure_locked();
    if (shared_text_cache.measure != NULL && shared_text_cache.cpu != NULL) {
        uint32_t region_w = lo->width - text_x - m * 4U;
        uint32_t region_h = lo->height - region_y * 2U;
        char line1[128];
        char line2[160];
        char badge[48];
        umber_command cmds[5];
        uint32_t cmd_count =
            build_word_commands(lo, mark, shared_text_cache.measure, region_w, region_h, line1, line2, badge, cmds);
        umber_frame frame = {
            .commands = cmds,
            .count = cmd_count,
            .clear = active_look.bg,
        };
        umber_cpu_target target = {
            .pixels = rgba + (size_t)region_y * stride + (size_t)text_x * 4U,
            .width = (int)region_w,
            .height = (int)region_h,
            .stride = stride,
            .format = UMBER_CPU_FORMAT_RGBA8,
        };
        (void)umber_cpu_draw_target(shared_text_cache.cpu, &frame, &target);
    }
    pthread_mutex_unlock(&text_cache_mu);
}

static bool parse_u32_span(const char *s, size_t len, uint32_t *out) {
    if (len == 0 || len > 10U) {
        return false;
    }
    uint64_t val = 0;
    for (size_t i = 0; i < len; ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        val = val * 10U + (uint64_t)(s[i] - '0');
        if (val > UINT32_MAX) {
            return false;
        }
    }
    *out = (uint32_t)val;
    return true;
}

bool rot_mark_encode(const rot_mark *mark, char *buffer, size_t capacity) {
    if (mark == NULL || buffer == NULL || capacity == 0) {
        return false;
    }
    char tmp[96];
    int n = snprintf(tmp, sizeof tmp, "rotulus:1:break=%u/%u;lost=%u;above=%u", mark->break_number, mark->break_count,
                     mark->lost_frames, mark->rows_above);
    if (n <= 0 || (size_t)n >= sizeof tmp || (size_t)n + 1U > capacity) {
        return false;
    }
    memcpy(buffer, tmp, (size_t)n + 1U);
    return true;
}

bool rot_mark_decode(const char *payload, rot_mark *out) {
    if (payload == NULL || out == NULL) {
        return false;
    }
    static const char prefix[] = "rotulus:1:";
    size_t prefix_len = sizeof prefix - 1U;
    if (strncmp(payload, prefix, prefix_len) != 0) {
        return false;
    }
    const char *p = payload + prefix_len;
    if (*p == '\0') {
        return false;
    }

    rot_mark parsed = {0};
    bool has_break = false;
    bool has_lost = false;
    bool has_above = false;

    while (*p != '\0') {
        const char *semi = strchr(p, ';');
        size_t tok_len = semi != NULL ? (size_t)(semi - p) : strlen(p);
        if (tok_len == 0) {
            return false;
        }
        for (size_t i = 0; i < tok_len; ++i) {
            unsigned char ch = (unsigned char)p[i];
            if (ch < 0x20U || ch > 0x7EU) {
                return false;
            }
        }
        const char *eq = memchr(p, '=', tok_len);
        if (eq == NULL || eq == p || (size_t)(eq - p) + 1U >= tok_len) {
            return false;
        }
        size_t key_len = (size_t)(eq - p);
        const char *val = eq + 1;
        size_t val_len = tok_len - key_len - 1U;

        if (key_len == 5U && memcmp(p, "break", 5U) == 0) {
            if (has_break) {
                return false;
            }
            const char *slash = memchr(val, '/', val_len);
            if (slash == NULL) {
                return false;
            }
            size_t left_len = (size_t)(slash - val);
            size_t right_len = val_len - left_len - 1U;
            if (!parse_u32_span(val, left_len, &parsed.break_number) ||
                !parse_u32_span(slash + 1, right_len, &parsed.break_count)) {
                return false;
            }
            has_break = true;
        } else if (key_len == 4U && memcmp(p, "lost", 4U) == 0) {
            if (has_lost || !parse_u32_span(val, val_len, &parsed.lost_frames)) {
                return false;
            }
            has_lost = true;
        } else if (key_len == 5U && memcmp(p, "above", 5U) == 0) {
            if (has_above || !parse_u32_span(val, val_len, &parsed.rows_above)) {
                return false;
            }
            has_above = true;
        }

        if (semi == NULL) {
            break;
        }
        p = semi + 1;
        if (*p == '\0') {
            return false;
        }
    }

    if (!has_break || !has_lost || !has_above) {
        return false;
    }
    *out = parsed;
    return true;
}

uint32_t rot_mark_height(uint32_t width, double scale) {
    if (width == 0 || !isfinite(scale) || scale <= 0.0) {
        return 0;
    }
    return compute_layout(width, scale).height;
}

rot_status rot_mark_draw(const rot_mark *mark, uint32_t width, double scale, uint8_t *rgba, size_t stride) {
    if (mark == NULL || rgba == NULL || width == 0 || !isfinite(scale) || scale <= 0.0) {
        return ROT_ERR_INVALID_ARG;
    }
    if (width > UINT32_MAX / 4U) {
        return ROT_ERR_OVERFLOW;
    }
    if (stride < (size_t)width * 4U) {
        return ROT_ERR_INVALID_ARG;
    }

    mark_layout lo = compute_layout(width, scale);
    paint_chrome(&lo, rgba, stride);
    if (lo.mode == MARK_MODE_PATTERN_ONLY) {
        return ROT_OK;
    }

    char payload[96];
    if (!rot_mark_encode(mark, payload, sizeof payload)) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_dm_symbol sym = {0};
    if (!rot_dm_encode(payload, strlen(payload), &sym)) {
        return ROT_ERR_UNSUPPORTED;
    }

    plate_box plate = compute_plate(&lo, sym.cols);
    paint_datamatrix(&lo, &sym, &plate, rgba, stride);
    if (lo.mode == MARK_MODE_FULL) {
        paint_words(&lo, mark, &plate, rgba, stride);
    }
    return ROT_OK;
}

static bool extract_plate_symbol(const mark_layout *lo, const plate_box *plate, const uint8_t *rgba, size_t stride,
                                 rot_dm_symbol *out_sym) {
    uint32_t min_x = UINT32_MAX;
    uint32_t min_y = UINT32_MAX;
    uint32_t max_x = 0;
    uint32_t max_y = 0;

    for (uint32_t y = plate->y; y < plate->y + plate->size; ++y) {
        const uint8_t *row = rgba + (size_t)y * stride;
        for (uint32_t x = plate->x; x < plate->x + plate->size; ++x) {
            uint32_t px = read_rgba_px(row + (size_t)x * 4U);
            if (px == active_look.plate_dark) {
                if (x < min_x) {
                    min_x = x;
                }
                if (y < min_y) {
                    min_y = y;
                }
                if (x > max_x) {
                    max_x = x;
                }
                if (y > max_y) {
                    max_y = y;
                }
            } else if (px != active_look.plate_light) {
                return false;
            }
        }
    }

    if (min_x == UINT32_MAX) {
        return false;
    }
    uint32_t sym_w = max_x - min_x + 1U;
    uint32_t sym_h = max_y - min_y + 1U;
    if (sym_w != sym_h || (sym_w % lo->mod_px) != 0) {
        return false;
    }
    uint32_t dim = sym_w / lo->mod_px;
    if (dim > ROT_DM_MAX_DIM || (dim & 1U) != 0) {
        return false;
    }
    bool dim_fits_plate = (plate->plate_modules == MARK_PLATE_NORMAL_MODULES) ? (dim <= 26U) : (dim == 32U);
    if (!dim_fits_plate) {
        return false;
    }
    uint32_t expect_x = plate->x + ((plate->plate_modules - dim) / 2U) * lo->mod_px;
    uint32_t expect_y = plate->y + ((plate->plate_modules - dim) / 2U) * lo->mod_px;
    if (min_x != expect_x || min_y != expect_y) {
        return false;
    }

    rot_dm_symbol sym = {.rows = (uint8_t)dim, .cols = (uint8_t)dim};
    for (uint32_t r = 0; r < dim; ++r) {
        for (uint32_t c = 0; c < dim; ++c) {
            uint32_t bx = expect_x + c * lo->mod_px;
            uint32_t by = expect_y + r * lo->mod_px;
            uint32_t first = read_rgba_px(rgba + (size_t)by * stride + (size_t)bx * 4U);
            uint8_t bit = first == active_look.plate_dark ? 1U : 0U;
            for (uint32_t dy = 0; dy < lo->mod_px; ++dy) {
                const uint8_t *row = rgba + (size_t)(by + dy) * stride + (size_t)bx * 4U;
                for (uint32_t dx = 0; dx < lo->mod_px; ++dx) {
                    if (read_rgba_px(row + (size_t)dx * 4U) != first) {
                        return false;
                    }
                }
            }
            sym.modules[r * dim + c] = bit;
        }
    }
    *out_sym = sym;
    return true;
}

static bool try_verify_bar(const uint8_t *bar, size_t stride, uint32_t width, uint32_t avail_rows, uint32_t *out_height,
                           rot_mark *out_mark) {
    for (uint32_t mod_px = MARK_MOD_MIN; mod_px <= MARK_MOD_MAX; ++mod_px) {
        mark_layout lo = layout_from_mod(width, mod_px);
        if (lo.height > avail_rows || width < MARK_HEIGHT_MODULES * mod_px) {
            continue;
        }
        /* Reject wrong border thickness quickly before scanning full rows. */
        const uint8_t *ink_row = bar + (size_t)lo.border_px * stride;
        const uint8_t *rule_row = bar + (size_t)(lo.border_px * 4U) * stride;
        const uint8_t *bot_row = bar + (size_t)(lo.height - 1U) * stride;
        if (read_rgba_px(ink_row) != active_look.ink || read_rgba_px(rule_row) != active_look.rule ||
            read_rgba_px(bot_row) != active_look.outer_edge) {
            continue;
        }
        if (!verify_chrome(&lo, bar, stride)) {
            continue;
        }

        static const uint8_t probe_dims[2] = {26U, 32U};
        for (size_t p = 0; p < 2U; ++p) {
            plate_box plate = compute_plate(&lo, probe_dims[p]);
            rot_dm_symbol sym = {0};
            if (!extract_plate_symbol(&lo, &plate, bar, stride, &sym)) {
                continue;
            }
            char payload[128];
            size_t payload_len = 0;
            rot_mark mark = {0};
            if (rot_dm_decode(&sym, payload, sizeof payload, &payload_len) && rot_mark_decode(payload, &mark)) {
                *out_height = lo.height;
                *out_mark = mark;
                return true;
            }
        }
    }
    return false;
}

static bool row_is_candidate_edge(const uint8_t *row, size_t stride, uint32_t width, uint32_t avail_rows) {
    uint32_t edge = active_look.outer_edge;
    if (read_rgba_px(row) != edge) {
        return false;
    }
    /* Fast rejection on solid parchment-coloured pages: ink rule must start at offset 1, 2 or 3. */
    if (avail_rows > 3U) {
        uint32_t ink = active_look.ink;
        if (read_rgba_px(row + stride) != ink && read_rgba_px(row + stride * 2U) != ink &&
            read_rgba_px(row + stride * 3U) != ink) {
            return false;
        }
    }
    if (read_rgba_px(row + (size_t)(width - 1U) * 4U) != edge) {
        return false;
    }
    if (read_rgba_px(row + (size_t)(width / 2U) * 4U) != edge) {
        return false;
    }
    for (uint32_t x = 1U; x + 1U < width; ++x) {
        if (read_rgba_px(row + (size_t)x * 4U) != edge) {
            return false;
        }
    }
    return true;
}

typedef struct find_state {
    rot_mark_found *items;
    size_t count;
    size_t cap;
} find_state;

static rot_status append_found(find_state *st, rot_mark_found entry) {
    if (st->count == st->cap) {
        size_t next = st->cap == 0 ? 8U : st->cap * 2U;
        if (next > SIZE_MAX / sizeof *st->items) {
            return ROT_ERR_OVERFLOW;
        }
        rot_mark_found *grown = realloc(st->items, next * sizeof *grown);
        if (grown == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        st->items = grown;
        st->cap = next;
    }
    st->items[st->count++] = entry;
    return ROT_OK;
}

static rot_status scan_band(const rot_row_source *source, const uint8_t *band, size_t stride, uint32_t band_y,
                            uint32_t chunk, find_state *st, uint32_t *next_y) {
    uint32_t local = 0;
    while (local < chunk) {
        uint32_t abs_y = band_y + local;
        if (source->height - abs_y < MARK_HEIGHT_MODULES * MARK_MOD_MIN) {
            *next_y = source->height;
            return ROT_OK;
        }
        uint32_t avail = chunk - local;
        const uint8_t *row = band + (size_t)local * stride;
        if (!row_is_candidate_edge(row, stride, source->width, avail)) {
            local++;
            continue;
        }
        uint32_t remaining = source->height - abs_y;
        uint32_t want = remaining < MARK_MAX_HEIGHT ? remaining : MARK_MAX_HEIGHT;
        if (avail < want) {
            *next_y = abs_y;
            return ROT_OK;
        }
        uint32_t bar_h = 0;
        rot_mark mark = {0};
        if (try_verify_bar(row, stride, source->width, avail, &bar_h, &mark)) {
            rot_mark_found entry = {
                .mark = mark,
                .rows = {.y0 = abs_y, .y1 = abs_y + bar_h},
            };
            rot_status status = append_found(st, entry);
            if (status != ROT_OK) {
                return status;
            }
            local += bar_h;
        } else {
            local++;
        }
    }
    *next_y = band_y + chunk;
    return ROT_OK;
}

rot_status rot_marks_find(const rot_row_source *source, rot_mark_found **out, size_t *out_count) {
    if (source == NULL || source->read == NULL || out == NULL || out_count == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (source->width == 0 || source->height == 0 || source->width < MARK_MIN_CODE_WIDTH ||
        source->height < MARK_HEIGHT_MODULES * MARK_MOD_MIN) {
        *out = NULL;
        *out_count = 0;
        return ROT_OK;
    }
    if (source->width > UINT32_MAX / 4U) {
        return ROT_ERR_OVERFLOW;
    }

    size_t stride = (size_t)source->width * 4U;
    uint32_t band_rows = (uint32_t)(MARK_MAX_BAND_BYTES / stride);
    if (band_rows < MARK_MAX_HEIGHT) {
        band_rows = MARK_MAX_HEIGHT;
    }
    if (band_rows > 512U) {
        band_rows = 512U;
    }
    if (band_rows > source->height) {
        band_rows = source->height;
    }
    if ((size_t)band_rows > SIZE_MAX / stride) {
        return ROT_ERR_OVERFLOW;
    }

    uint8_t *band = malloc((size_t)band_rows * stride);
    if (band == NULL) {
        return ROT_ERR_NO_MEMORY;
    }

    find_state st = {0};
    rot_status status = ROT_OK;
    uint32_t y = 0;
    while (y < source->height) {
        uint32_t chunk = source->height - y;
        if (chunk > band_rows) {
            chunk = band_rows;
        }
        status = source->read(source->context, y, chunk, band, stride);
        if (status != ROT_OK) {
            break;
        }
        status = scan_band(source, band, stride, y, chunk, &st, &y);
        if (status != ROT_OK) {
            break;
        }
    }

    free(band);
    if (status != ROT_OK) {
        free(st.items);
        return status;
    }
    *out = st.items;
    *out_count = st.count;
    return ROT_OK;
}
