#include "content.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const WORDS[] = {
    "river",   "stone",   "lantern", "copper",  "field",   "harbour", "quiet",   "ledger", "winter",  "orchard",
    "signal",  "thread",  "window",  "paper",   "silver",  "meadow",  "engine",  "valley", "morning", "candle",
    "bridge",  "letter",  "garden",  "shadow",  "market",  "tower",   "circle",  "pocket", "summer",  "island",
    "number",  "answer",  "travel",  "season",  "corner",  "mirror",  "timber",  "vessel", "beacon",  "anchor",
    "channel", "harvest", "compass", "feather", "granite", "horizon", "journal", "kiln",
};

static const char *const BTN_LABELS[] = {"Read more", "Save note", "Inspect", "Bookmark"};
static const char *const SENDERS[] = {"Alice", "Ben", "Clara", "Devon", "Elena", "Frank"};

enum {
    WORD_COUNT = (int)(sizeof WORDS / sizeof *WORDS),
    BTN_COUNT = (int)(sizeof BTN_LABELS / sizeof *BTN_LABELS),
    SENDER_COUNT = (int)(sizeof SENDERS / sizeof *SENDERS),
};

typedef enum elem_kind {
    ELEM_HEADING = 0,
    ELEM_TEXT,
    ELEM_PICTURE,
    ELEM_BUTTON,
    ELEM_CHAT_MSG,
    ELEM_TERM_LINE,
    ELEM_CODE_LINE,
} elem_kind;

typedef struct doc_elem {
    elem_kind kind;
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
    uint32_t block_idx;
    uint32_t picture_idx;
    uint32_t indent_cols;
    uint32_t line_no;
    uint64_t pic_seed;
    sc_rgba colour;
    sc_rgba accent;
    char text[128];
    char meta[48];
} doc_elem;

struct sc_doc {
    sc_doc_config cfg;
    sc_rgba bg;
    sc_font body;
    sc_font heading;
    sc_font small;
    sc_font mono;
    doc_elem *elems;
    size_t elem_count;
    size_t elem_cap;
    sc_block_info *blocks;
    size_t block_count;
    size_t block_cap;
    size_t picture_count;
    uint8_t *map_rgba;
};

static bool push_elem(sc_doc *doc, const doc_elem *e) {
    if (doc->elem_count == doc->elem_cap) {
        size_t next = doc->elem_cap == 0 ? 128 : doc->elem_cap * 2;
        doc_elem *buf = realloc(doc->elems, next * sizeof *buf);
        if (buf == NULL) {
            return false;
        }
        doc->elems = buf;
        doc->elem_cap = next;
    }
    doc->elems[doc->elem_count++] = *e;
    return true;
}

static bool push_block(sc_doc *doc, const sc_block_info *b) {
    if (doc->block_count == doc->block_cap) {
        size_t next = doc->block_cap == 0 ? 64 : doc->block_cap * 2;
        sc_block_info *buf = realloc(doc->blocks, next * sizeof *buf);
        if (buf == NULL) {
            return false;
        }
        doc->blocks = buf;
        doc->block_cap = next;
    }
    doc->blocks[doc->block_count++] = *b;
    return true;
}

static void fill_words_line(sc_rng *rng, const sc_font *font, uint32_t max_w, char *out, size_t cap) {
    size_t len = 0;
    out[0] = '\0';
    while (len + 16 < cap) {
        const char *w = WORDS[sc_rng_u32(rng, WORD_COUNT)];
        char probe[128];
        int n = snprintf(probe, sizeof probe, "%s%s%s", out, len > 0 ? " " : "", w);
        if (n <= 0 || (size_t)n >= cap) {
            break;
        }
        if (len > 0 && sc_font_measure(font, probe) > max_w) {
            break;
        }
        memcpy(out, probe, (size_t)n + 1U);
        len = (size_t)n;
    }
}

static bool add_article_extra(sc_doc *doc, sc_rng *rng, int32_t col_x, uint32_t col_w, int32_t margin, uint32_t text_w,
                              uint32_t y_end, int32_t *io_y) {
    int32_t y = *io_y;
    int32_t pic_h = col_w < 180U ? 36 : 112;
    if (y + pic_h + 24 < (int32_t)y_end && sc_rng_u32(rng, 10U) < 5U) {
        uint32_t pblk = (uint32_t)doc->block_count;
        uint32_t pidx = (uint32_t)doc->picture_count++;
        doc_elem pic = {
            .kind = ELEM_PICTURE,
            .x = col_x + margin,
            .y = y + 6,
            .w = (int32_t)text_w,
            .h = pic_h,
            .block_idx = pblk,
            .picture_idx = pidx,
            .pic_seed = sc_rng_next(rng),
            .colour = {(uint8_t)(80 + sc_rng_u32(rng, 120)), (uint8_t)(90 + sc_rng_u32(rng, 120)),
                       (uint8_t)(100 + sc_rng_u32(rng, 120)), 255},
            .accent = {(uint8_t)(60 + sc_rng_u32(rng, 160)), (uint8_t)(60 + sc_rng_u32(rng, 160)),
                       (uint8_t)(60 + sc_rng_u32(rng, 160)), 255},
        };
        snprintf(pic.text, sizeof pic.text, "fig %u: %s", pidx + 1U, WORDS[sc_rng_u32(rng, WORD_COUNT)]);
        if (!push_elem(doc, &pic)) {
            return false;
        }
        sc_block_info pb = {
            .y0 = (uint32_t)(y + 6),
            .y1 = (uint32_t)(y + 6 + pic_h),
            .x0 = (uint32_t)(col_x + margin),
            .x1 = (uint32_t)(col_x + margin + (int32_t)text_w),
            .is_picture = true,
            .picture_index = pidx,
        };
        if (!push_block(doc, &pb)) {
            return false;
        }
        *io_y = y + pic_h + 16;
        return true;
    }
    if (col_w >= 180U && y + 36 < (int32_t)y_end && sc_rng_u32(rng, 10U) < 5U) {
        uint32_t bblk = (uint32_t)doc->block_count;
        doc_elem btn = {
            .kind = ELEM_BUTTON,
            .x = col_x + margin,
            .y = y + 4,
            .w = 112,
            .h = 28,
            .block_idx = bblk,
            .colour = {46, 98, 178, 255},
            .accent = {246, 248, 252, 255},
        };
        snprintf(btn.text, sizeof btn.text, "%s", BTN_LABELS[sc_rng_u32(rng, BTN_COUNT)]);
        if (!push_elem(doc, &btn)) {
            return false;
        }
        sc_block_info bb = {
            .y0 = (uint32_t)(y + 4),
            .y1 = (uint32_t)(y + 32),
            .x0 = (uint32_t)(col_x + margin),
            .x1 = (uint32_t)(col_x + margin + 112),
        };
        if (!push_block(doc, &bb)) {
            return false;
        }
        *io_y = y + 38;
    }
    return true;
}

static bool build_article_column(sc_doc *doc, sc_rng *rng, int32_t col_x, uint32_t col_w, uint32_t y_start,
                                 uint32_t y_end, bool uniform, uint32_t *sec_num) {
    int32_t margin = col_w < 180U ? 6 : 22;
    uint32_t text_w = col_w > (uint32_t)(margin * 2 + 16) ? col_w - (uint32_t)(margin * 2) : 40U;
    int32_t line_h = (int32_t)(doc->body.size * 1.55f + 0.5f);
    int32_t head_h = (int32_t)(doc->heading.size * 1.65f + 0.5f);
    int32_t y = (int32_t)y_start + (col_w < 180U ? 6 : 16);

    if (uniform) {
        while (y + line_h < (int32_t)y_end) {
            doc_elem e = {
                .kind = ELEM_TEXT,
                .x = col_x + margin,
                .y = y,
                .w = (int32_t)text_w,
                .h = line_h,
                .colour = {52, 54, 62, 255},
            };
            fill_words_line(rng, &doc->body, text_w, e.text, sizeof e.text);
            if (!push_elem(doc, &e)) {
                return false;
            }
            y += line_h;
        }
        return true;
    }

    while (y + head_h + line_h * 2 < (int32_t)y_end) {
        uint32_t blk_idx = (uint32_t)doc->block_count;
        int32_t blk_y0 = y;
        *sec_num += 1U;
        doc_elem h = {
            .kind = ELEM_HEADING,
            .x = col_x + margin,
            .y = y,
            .w = (int32_t)text_w,
            .h = head_h,
            .block_idx = blk_idx,
            .colour = {28, 30, 38, 255},
        };
        snprintf(h.text, sizeof h.text, "%u. %s %s", *sec_num, WORDS[sc_rng_u32(rng, WORD_COUNT)],
                 WORDS[sc_rng_u32(rng, WORD_COUNT)]);
        if (!push_elem(doc, &h)) {
            return false;
        }
        y += head_h;

        uint32_t lines = 3U + sc_rng_u32(rng, 4U);
        for (uint32_t l = 0; l < lines && y + line_h < (int32_t)y_end; ++l) {
            doc_elem p = {
                .kind = ELEM_TEXT,
                .x = col_x + margin,
                .y = y,
                .w = (int32_t)text_w,
                .h = line_h,
                .block_idx = blk_idx,
                .colour = {58, 60, 68, 255},
            };
            fill_words_line(rng, &doc->body, text_w, p.text, sizeof p.text);
            if (!push_elem(doc, &p)) {
                return false;
            }
            y += line_h;
        }
        sc_block_info tb = {
            .y0 = (uint32_t)blk_y0,
            .y1 = (uint32_t)y,
            .x0 = (uint32_t)(col_x + margin),
            .x1 = (uint32_t)(col_x + margin + (int32_t)text_w),
        };
        if (!push_block(doc, &tb)) {
            return false;
        }
        if (!add_article_extra(doc, rng, col_x, col_w, margin, text_w, y_end, &y)) {
            return false;
        }
        y += col_w < 180U ? 6 : 12;
    }
    return true;
}

static bool build_article(sc_doc *doc, sc_rng *rng, bool uniform) {
    uint32_t cols = doc->cfg.width >= 1000U ? doc->cfg.width / 580U : 1U;
    if (cols > 4U) {
        cols = 4U;
    }
    uint32_t col_w = doc->cfg.width / cols;
    uint32_t sec_num = 0;
    for (uint32_t c = 0; c < cols; ++c) {
        if (doc->cfg.kind == SC_DOC_BLANK_STRETCH) {
            if (!build_article_column(doc, rng, (int32_t)(c * col_w), col_w, 0, doc->cfg.blank_y0, false, &sec_num)) {
                return false;
            }
            if (!build_article_column(doc, rng, (int32_t)(c * col_w), col_w, doc->cfg.blank_y1, doc->cfg.height, false,
                                      &sec_num)) {
                return false;
            }
        } else {
            if (!build_article_column(doc, rng, (int32_t)(c * col_w), col_w, 0, doc->cfg.height, uniform, &sec_num)) {
                return false;
            }
        }
    }
    return true;
}

static bool build_terminal(sc_doc *doc, sc_rng *rng) {
    int32_t line_h = 20;
    uint32_t idx = 0;
    for (int32_t y = 10; y + line_h < (int32_t)doc->cfg.height; y += line_h, ++idx) {
        doc_elem e = {
            .kind = ELEM_TERM_LINE,
            .x = 14,
            .y = y,
            .w = (int32_t)doc->cfg.width - 28,
            .h = line_h,
            .line_no = idx,
        };
        uint32_t mode = idx % 5U;
        if (mode == 0U) {
            e.colour = (sc_rgba){118, 224, 146, 255};
            e.accent = (sc_rgba){226, 232, 240, 255};
            snprintf(e.meta, sizeof e.meta, "dev@box:~/src$");
            snprintf(e.text, sizeof e.text, "check --job %03u %s", idx, WORDS[sc_rng_u32(rng, WORD_COUNT)]);
        } else if (mode == 3U) {
            e.colour = (sc_rgba){238, 192, 92, 255};
            e.accent = (sc_rgba){198, 204, 214, 255};
            snprintf(e.meta, sizeof e.meta, "[WARN %04u]", idx);
            snprintf(e.text, sizeof e.text, "%s latency=%u.%02ums", WORDS[sc_rng_u32(rng, WORD_COUNT)],
                     sc_rng_u32(rng, 25U), sc_rng_u32(rng, 100U));
        } else {
            e.colour = (sc_rgba){108, 178, 232, 255};
            e.accent = (sc_rgba){210, 216, 226, 255};
            snprintf(e.meta, sizeof e.meta, "[INFO %04u]", idx);
            snprintf(e.text, sizeof e.text, "%s %s #%04x", WORDS[sc_rng_u32(rng, WORD_COUNT)],
                     WORDS[sc_rng_u32(rng, WORD_COUNT)], sc_rng_u32(rng, 65536U));
        }
        if (!push_elem(doc, &e)) {
            return false;
        }
    }
    return true;
}

static bool build_code(sc_doc *doc, sc_rng *rng) {
    int32_t line_h = 20;
    uint32_t depth = 1U;
    uint32_t line_no = 1U;
    for (int32_t y = 8; y + line_h < (int32_t)doc->cfg.height; y += line_h, ++line_no) {
        if (line_no % 9U == 0U && depth < 5U) {
            depth += 1U;
        } else if (line_no % 17U == 0U && depth > 1U) {
            depth -= 1U;
        }
        doc_elem e = {
            .kind = ELEM_CODE_LINE,
            .x = 64,
            .y = y,
            .w = (int32_t)doc->cfg.width - 80,
            .h = line_h,
            .indent_cols = depth,
            .line_no = line_no,
            .colour = {42, 48, 62, 255},
            .accent = {44, 102, 186, 255},
        };
        uint32_t k = sc_rng_u32(rng, 4U);
        const char *w1 = WORDS[sc_rng_u32(rng, WORD_COUNT)];
        const char *w2 = WORDS[sc_rng_u32(rng, WORD_COUNT)];
        if (k == 0U) {
            snprintf(e.meta, sizeof e.meta, "uint32_t");
            snprintf(e.text, sizeof e.text, "%s_%u = %s + %uU;", w1, line_no, w2, sc_rng_u32(rng, 900U));
        } else if (k == 1U) {
            snprintf(e.meta, sizeof e.meta, "if");
            snprintf(e.text, sizeof e.text, "(%s_len > %u && %s != NULL) {", w1, sc_rng_u32(rng, 64U), w2);
        } else if (k == 2U) {
            snprintf(e.meta, sizeof e.meta, "return");
            snprintf(e.text, sizeof e.text, "step_%s(%s, %u);", w1, w2, line_no);
        } else {
            e.accent = (sc_rgba){98, 128, 92, 255};
            snprintf(e.meta, sizeof e.meta, "/*");
            snprintf(e.text, sizeof e.text, "row %u: %s across %s */", line_no, w1, w2);
        }
        if (!push_elem(doc, &e)) {
            return false;
        }
    }
    return true;
}

static bool add_chat_block(sc_doc *doc, sc_rng *rng, int32_t *io_y, uint32_t count) {
    static const sc_rgba AVATARS[SENDER_COUNT] = {
        {78, 132, 204, 255},  {204, 106, 86, 255}, {84, 168, 122, 255},
        {162, 102, 192, 255}, {208, 152, 64, 255}, {76, 158, 172, 255},
    };
    for (uint32_t i = 0; i < count && *io_y + 106 < (int32_t)doc->cfg.height; ++i) {
        uint32_t s = sc_rng_u32(rng, SENDER_COUNT);
        doc_elem m = {
            .kind = ELEM_CHAT_MSG,
            .x = 18,
            .y = *io_y,
            .w = (int32_t)doc->cfg.width - 36,
            .h = 98,
            .colour = AVATARS[s],
            .accent = {236, 240, 248, 255},
        };
        snprintf(m.meta, sizeof m.meta, "%s  %02u:%02u", SENDERS[s], 9U + sc_rng_u32(rng, 12U), sc_rng_u32(rng, 60U));
        fill_words_line(rng, &doc->body, doc->cfg.width - 110U, m.text, sizeof m.text);
        if (!push_elem(doc, &m)) {
            return false;
        }
        *io_y += 110;
    }
    return true;
}

static bool build_chat(sc_doc *doc, sc_rng *rng) {
    int32_t y = 16;
    if (!add_chat_block(doc, rng, &y, 3U)) {
        return false;
    }
    /* Two identical 4-message (440 px) blocks separated by 6 unique messages. */
    uint64_t repeat_seed = sc_rng_next(rng);
    sc_rng r1 = {.state = repeat_seed};
    if (!add_chat_block(doc, &r1, &y, 4U)) {
        return false;
    }
    if (!add_chat_block(doc, rng, &y, 6U)) {
        return false;
    }
    sc_rng r2 = {.state = repeat_seed};
    if (!add_chat_block(doc, &r2, &y, 4U)) {
        return false;
    }
    while (y + 110 < (int32_t)doc->cfg.height) {
        if (!add_chat_block(doc, rng, &y, 1U)) {
            return false;
        }
    }
    return true;
}

static bool build_ambig_chat(sc_doc *doc, sc_rng *rng) {
    int32_t y = 16;
    if (!add_chat_block(doc, rng, &y, 2U)) {
        return false;
    }
    /* Three identical 7-message (770 px > 560 px view) blocks separated by unique sections. */
    uint64_t repeat_seed = sc_rng_next(rng);
    for (int copy = 0; copy < 3; ++copy) {
        sc_rng rr = {.state = repeat_seed};
        if (!add_chat_block(doc, &rr, &y, 7U)) {
            return false;
        }
        if (copy < 2 && !add_chat_block(doc, rng, &y, 4U)) {
            return false;
        }
    }
    while (y + 110 < (int32_t)doc->cfg.height) {
        if (!add_chat_block(doc, rng, &y, 1U)) {
            return false;
        }
    }
    return true;
}

bool sc_doc_open(const sc_doc_config *cfg, sc_doc **out) {
    if (cfg == NULL || out == NULL || cfg->width == 0 || cfg->height == 0) {
        return false;
    }
    sc_doc *doc = calloc(1, sizeof *doc);
    if (doc == NULL) {
        return false;
    }
    doc->cfg = *cfg;
    float s = cfg->font_scale > 0.0f ? cfg->font_scale : (cfg->width < 180U ? 0.68f : 1.0f);
    bool ok = sc_font_init(&doc->body, 14.0f * s, false, false) &&
              sc_font_init(&doc->heading, 19.0f * s, true, false) &&
              sc_font_init(&doc->small, 11.5f * s, false, false) && sc_font_init(&doc->mono, 13.0f * s, false, true);
    if (!ok) {
        sc_doc_close(doc);
        return false;
    }
    doc->bg = (cfg->kind == SC_DOC_TERMINAL) ? (sc_rgba){20, 22, 28, 255}
              : (cfg->kind == SC_DOC_CODE)   ? (sc_rgba){248, 249, 252, 255}
                                             : (sc_rgba){250, 249, 246, 255};
    sc_rng rng = {.state = cfg->seed ^ UINT64_C(0xD1B54A32D192ED03)};
    switch (cfg->kind) {
    case SC_DOC_ARTICLE:
    case SC_DOC_BLANK_STRETCH:
        ok = build_article(doc, &rng, false);
        break;
    case SC_DOC_ARTICLE_UNIFORM:
        ok = build_article(doc, &rng, true);
        break;
    case SC_DOC_TERMINAL:
        ok = build_terminal(doc, &rng);
        break;
    case SC_DOC_TABLE:
    case SC_DOC_MILLION:
    case SC_DOC_IDENTICAL_TABLE:
    case SC_DOC_CALENDAR_GRID:
        ok = true;
        break;
    case SC_DOC_MAP:
        doc->map_rgba = sc_map_generate(cfg->seed, cfg->width, cfg->height, &doc->small);
        ok = (doc->map_rgba != NULL);
        break;
    case SC_DOC_CHAT:
        ok = build_chat(doc, &rng);
        break;
    case SC_DOC_AMBIG_CHAT:
        ok = build_ambig_chat(doc, &rng);
        break;
    case SC_DOC_CODE:
        ok = build_code(doc, &rng);
        break;
    }
    if (!ok) {
        sc_doc_close(doc);
        return false;
    }
    *out = doc;
    return true;
}

void sc_doc_close(sc_doc *doc) {
    if (doc == NULL) {
        return;
    }
    sc_font_deinit(&doc->body);
    sc_font_deinit(&doc->heading);
    sc_font_deinit(&doc->small);
    sc_font_deinit(&doc->mono);
    free(doc->elems);
    free(doc->blocks);
    free(doc->map_rgba);
    free(doc);
}

uint32_t sc_doc_width(const sc_doc *doc) {
    return doc->cfg.width;
}

uint32_t sc_doc_height(const sc_doc *doc) {
    return doc->cfg.height;
}

sc_rgba sc_doc_background(const sc_doc *doc) {
    return doc->bg;
}

size_t sc_doc_block_count(const sc_doc *doc) {
    return doc->block_count;
}

sc_block_info sc_doc_block(const sc_doc *doc, size_t index) {
    return doc->blocks[index];
}

size_t sc_doc_picture_count(const sc_doc *doc) {
    return doc->picture_count;
}

static void fill_bg(uint8_t *rgba, uint32_t w, uint32_t h, size_t stride, sc_rgba bg) {
    for (uint32_t py = 0; py < h; ++py) {
        uint8_t *row = rgba + (size_t)py * stride;
        for (uint32_t px = 0; px < w; ++px) {
            uint8_t *p = row + (size_t)px * 4U;
            p[0] = bg.r;
            p[1] = bg.g;
            p[2] = bg.b;
            p[3] = 255U;
        }
    }
}

static void draw_picture(const sc_doc *doc, const doc_elem *e, int32_t ox, int32_t oy, uint32_t w, uint32_t h,
                         uint8_t *rgba, size_t stride, uint8_t alpha, bool pending, bool animated,
                         uint32_t anim_frame) {
    int32_t rx = e->x - ox;
    int32_t ry = e->y - oy;
    if (pending) {
        sc_rgba grey = {216, 217, 222, alpha};
        sc_rgba border = {184, 186, 194, alpha};
        sc_fill_rrect(rgba, w, h, stride, rx, ry, e->w, e->h, 8, grey);
        sc_stroke_rrect(rgba, w, h, stride, rx, ry, e->w, e->h, 8, border);
        return;
    }
    sc_rgba base = {e->colour.r, e->colour.g, e->colour.b, alpha};
    sc_fill_rrect(rgba, w, h, stride, rx, ry, e->w, e->h, 8, base);
    sc_rng pr = {.state = e->pic_seed};
    for (int k = 0; k < 4; ++k) {
        int32_t max_r = (e->h / 4 < 22) ? (e->h / 4) : 22;
        if (max_r < 4) {
            max_r = 4;
        }
        int32_t rad_i = 4 + (int32_t)sc_rng_u32(&pr, (uint32_t)max_r);
        int32_t pad_x = rad_i + 4;
        int32_t pad_y = rad_i + 4;
        int32_t span_x = e->w > pad_x * 2 ? e->w - pad_x * 2 : 1;
        int32_t span_y = e->h > pad_y * 2 ? e->h - pad_y * 2 : 1;
        int32_t cx = rx + pad_x + (int32_t)sc_rng_u32(&pr, (uint32_t)span_x);
        int32_t cy = ry + pad_y + (int32_t)sc_rng_u32(&pr, (uint32_t)span_y);
        float rad = (float)rad_i;
        if (animated) {
            float phase = (float)anim_frame * 0.45f + (float)k * 1.57f;
            cx = rx + e->w / 2 + (int32_t)(cosf(phase) * (float)(span_x / 2));
            cy = ry + e->h / 2 + (int32_t)(sinf(phase * 1.3f) * (float)(span_y / 2));
        }
        sc_rgba c = {
            (uint8_t)((e->accent.r + k * 45 + (animated ? (int)anim_frame * 17 : 0)) & 0xFF),
            (uint8_t)((e->accent.g + k * 31 + (animated ? (int)anim_frame * 29 : 0)) & 0xFF),
            (uint8_t)((e->accent.b + k * 59) & 0xFF),
            alpha,
        };
        sc_fill_circle(rgba, w, h, stride, (float)cx, (float)cy, rad, c);
    }
    sc_rgba cap_c = {252, 252, 254, alpha};
    sc_font_draw(&doc->small, rgba, w, h, stride, rx + 10, ry + e->h - 18, e->text, cap_c);
}

static void draw_table_rect(const sc_doc *doc, int32_t ox, int32_t oy, uint32_t w, uint32_t h, uint8_t *rgba,
                            size_t stride) {
    int32_t row_h = 28;
    int32_t r0 = oy / row_h - 1;
    int32_t r1 = (oy + (int32_t)h) / row_h + 1;
    if (r0 < 0) {
        r0 = 0;
    }
    for (int32_t r = r0; r <= r1; ++r) {
        int32_t ry = r * row_h - oy;
        if (ry >= (int32_t)h || ry + row_h <= 0) {
            continue;
        }
        if ((r & 1) != 0) {
            sc_fill_rect(rgba, w, h, stride, 0, ry, (int32_t)w, row_h, (sc_rgba){243, 245, 249, 255});
        }
        sc_fill_rect(rgba, w, h, stride, 0, ry, (int32_t)w, 1, (sc_rgba){206, 210, 218, 255});
        char num[32];
        snprintf(num, sizeof num, "item %04d", r);
        sc_rgba ink = {42, 44, 52, 255};
        sc_font_draw(&doc->body, rgba, w, h, stride, 18 - ox, ry + 6, num, ink);
        sc_font_draw(&doc->body, rgba, w, h, stride, 160 - ox, ry + 6, "active", ink);
        sc_font_draw(&doc->body, rgba, w, h, stride, 280 - ox, ry + 6, "12.00", ink);
        sc_font_draw(&doc->body, rgba, w, h, stride, 380 - ox, ry + 6, "north", ink);
    }
    sc_rgba vline = {216, 220, 228, 255};
    sc_fill_rect(rgba, w, h, stride, 146 - ox, 0, 1, (int32_t)h, vline);
    sc_fill_rect(rgba, w, h, stride, 266 - ox, 0, 1, (int32_t)h, vline);
    sc_fill_rect(rgba, w, h, stride, 366 - ox, 0, 1, (int32_t)h, vline);
}

static void draw_million_rect(const sc_doc *doc, int32_t ox, int32_t oy, uint32_t w, uint32_t h, uint8_t *rgba,
                              size_t stride) {
    int32_t row_h = 24;
    int32_t r0 = oy / row_h - 1;
    int32_t r1 = (oy + (int32_t)h) / row_h + 1;
    if (r0 < 0) {
        r0 = 0;
    }
    for (int32_t r = r0; r <= r1; ++r) {
        int32_t ry = r * row_h - oy;
        if (ry >= (int32_t)h || ry + row_h <= 0) {
            continue;
        }
        sc_rng rr = {.state = doc->cfg.seed ^ ((uint64_t)(uint32_t)r * UINT64_C(0x9E3779B97F4A7C15))};
        char line[128];
        if (r % 12 == 0) {
            sc_fill_rect(rgba, w, h, stride, 16 - ox, ry + 2, (int32_t)doc->cfg.width - 32, 20,
                         (sc_rgba){236, 240, 246, 255});
            snprintf(line, sizeof line, "Section %06d: %s %s", r / 12, WORDS[sc_rng_u32(&rr, WORD_COUNT)],
                     WORDS[sc_rng_u32(&rr, WORD_COUNT)]);
            sc_font_draw(&doc->heading, rgba, w, h, stride, 22 - ox, ry + 2, line, (sc_rgba){28, 34, 48, 255});
        } else {
            sc_rgba tag = {(uint8_t)(70 + sc_rng_u32(&rr, 150)), (uint8_t)(70 + sc_rng_u32(&rr, 150)),
                           (uint8_t)(80 + sc_rng_u32(&rr, 150)), 255};
            sc_fill_rect(rgba, w, h, stride, 20 - ox, ry + 5, 8, 12, tag);
            snprintf(line, sizeof line, "L%06d %s %s %s %s %s %s %s", r, WORDS[sc_rng_u32(&rr, WORD_COUNT)],
                     WORDS[sc_rng_u32(&rr, WORD_COUNT)], WORDS[sc_rng_u32(&rr, WORD_COUNT)],
                     WORDS[sc_rng_u32(&rr, WORD_COUNT)], WORDS[sc_rng_u32(&rr, WORD_COUNT)],
                     WORDS[sc_rng_u32(&rr, WORD_COUNT)], WORDS[sc_rng_u32(&rr, WORD_COUNT)]);
            sc_font_draw(&doc->body, rgba, w, h, stride, 36 - ox, ry + 4, line, (sc_rgba){54, 58, 66, 255});
        }
    }
}

static void draw_elem(const sc_doc *doc, const doc_elem *e, int32_t ox, int32_t oy, uint32_t w, uint32_t h,
                      uint8_t *rgba, size_t stride, const sc_render_opts *opts) {
    uint8_t alpha = 255U;
    if (opts != NULL && opts->block_alpha != NULL && e->block_idx < opts->block_alpha_count) {
        alpha = opts->block_alpha[e->block_idx];
    }
    if (alpha == 0U) {
        return;
    }
    sc_rgba c = {e->colour.r, e->colour.g, e->colour.b, alpha};
    int32_t rx = e->x - ox;
    int32_t ry = e->y - oy;
    switch (e->kind) {
    case ELEM_HEADING:
        sc_font_draw(&doc->heading, rgba, w, h, stride, rx, ry, e->text, c);
        break;
    case ELEM_TEXT:
        sc_font_draw(&doc->body, rgba, w, h, stride, rx, ry, e->text, c);
        break;
    case ELEM_PICTURE: {
        bool pending = (opts != NULL && opts->picture_pending != NULL && e->picture_idx < opts->picture_pending_count &&
                        opts->picture_pending[e->picture_idx]);
        bool anim = (opts != NULL && opts->anim_picture_idx >= 0 && (uint32_t)opts->anim_picture_idx == e->picture_idx);
        draw_picture(doc, e, ox, oy, w, h, rgba, stride, alpha, pending, anim, opts != NULL ? opts->anim_frame : 0U);
        break;
    }
    case ELEM_BUTTON:
        sc_fill_rrect(rgba, w, h, stride, rx, ry, e->w, e->h, 6, c);
        sc_font_draw(&doc->small, rgba, w, h, stride, rx + 14, ry + 7, e->text,
                     (sc_rgba){e->accent.r, e->accent.g, e->accent.b, alpha});
        break;
    case ELEM_CHAT_MSG:
        sc_fill_circle(rgba, w, h, stride, (float)(rx + 20), (float)(ry + 24), 16.0f, c);
        sc_fill_rrect(rgba, w, h, stride, rx + 46, ry + 4, e->w - 50, e->h - 10, 10,
                      (sc_rgba){e->accent.r, e->accent.g, e->accent.b, alpha});
        sc_font_draw(&doc->small, rgba, w, h, stride, rx + 58, ry + 12, e->meta, (sc_rgba){84, 90, 106, alpha});
        sc_font_draw(&doc->body, rgba, w, h, stride, rx + 58, ry + 36, e->text, (sc_rgba){36, 40, 48, alpha});
        break;
    case ELEM_TERM_LINE: {
        sc_font_draw(&doc->mono, rgba, w, h, stride, rx, ry + 2, e->meta, c);
        int32_t mx = rx + (int32_t)sc_font_measure(&doc->mono, e->meta) + 10;
        sc_font_draw(&doc->mono, rgba, w, h, stride, mx, ry + 2, e->text,
                     (sc_rgba){e->accent.r, e->accent.g, e->accent.b, alpha});
        break;
    }
    case ELEM_CODE_LINE: {
        char num[16];
        snprintf(num, sizeof num, "%4u", e->line_no);
        sc_font_draw(&doc->mono, rgba, w, h, stride, 8 - ox, ry + 2, num, (sc_rgba){142, 148, 162, alpha});
        for (uint32_t d = 0; d < e->indent_cols; ++d) {
            sc_fill_rect(rgba, w, h, stride, rx + (int32_t)(d * 24U), ry, 1, e->h, (sc_rgba){212, 218, 228, alpha});
        }
        int32_t tx = rx + (int32_t)(e->indent_cols * 24U) + 6;
        sc_font_draw(&doc->mono, rgba, w, h, stride, tx, ry + 2, e->meta,
                     (sc_rgba){e->accent.r, e->accent.g, e->accent.b, alpha});
        tx += (int32_t)sc_font_measure(&doc->mono, e->meta) + 8;
        sc_font_draw(&doc->mono, rgba, w, h, stride, tx, ry + 2, e->text, c);
        break;
    }
    }
}

void sc_doc_render_rect(const sc_doc *doc, int32_t x, int32_t y, uint32_t w, uint32_t h, uint8_t *rgba, size_t stride,
                        const sc_render_opts *opts) {
    if (doc == NULL || rgba == NULL || w == 0 || h == 0) {
        return;
    }
    if (doc->cfg.kind == SC_DOC_MAP) {
        fill_bg(rgba, w, h, stride, doc->bg);
        int32_t sx0 = x < 0 ? 0 : x;
        int32_t sy0 = y < 0 ? 0 : y;
        int32_t sx1 = x + (int32_t)w > (int32_t)doc->cfg.width ? (int32_t)doc->cfg.width : x + (int32_t)w;
        int32_t sy1 = y + (int32_t)h > (int32_t)doc->cfg.height ? (int32_t)doc->cfg.height : y + (int32_t)h;
        if (sx0 < sx1 && sy0 < sy1) {
            size_t copy_bytes = (size_t)(sx1 - sx0) * 4U;
            size_t map_stride = (size_t)doc->cfg.width * 4U;
            for (int32_t py = sy0; py < sy1; ++py) {
                memcpy(rgba + (size_t)(py - y) * stride + (size_t)(sx0 - x) * 4U,
                       doc->map_rgba + (size_t)py * map_stride + (size_t)sx0 * 4U, copy_bytes);
            }
        }
        return;
    }

    fill_bg(rgba, w, h, stride, doc->bg);
    if (doc->cfg.kind == SC_DOC_CODE) {
        sc_fill_rect(rgba, w, h, stride, -x, 0, 56, (int32_t)h, (sc_rgba){238, 240, 246, 255});
        sc_fill_rect(rgba, w, h, stride, 56 - x, 0, 1, (int32_t)h, (sc_rgba){212, 216, 226, 255});
    }
    if (doc->cfg.kind == SC_DOC_TABLE) {
        draw_table_rect(doc, x, y, w, h, rgba, stride);
        return;
    }
    if (doc->cfg.kind == SC_DOC_IDENTICAL_TABLE) {
        sc_draw_identical_table_rect(&doc->body, doc->cfg.height, x, y, w, h, rgba, stride);
        return;
    }
    if (doc->cfg.kind == SC_DOC_CALENDAR_GRID) {
        sc_draw_calendar_grid_rect(&doc->body, &doc->small, doc->cfg.width, doc->cfg.height, x, y, w, h, rgba, stride);
        return;
    }
    if (doc->cfg.kind == SC_DOC_MILLION) {
        draw_million_rect(doc, x, y, w, h, rgba, stride);
        return;
    }

    for (size_t i = 0; i < doc->elem_count; ++i) {
        const doc_elem *e = &doc->elems[i];
        if (e->y + e->h + 24 < y || e->y - 24 > y + (int32_t)h) {
            continue;
        }
        if (e->x + e->w + 24 < x || e->x - 24 > x + (int32_t)w) {
            continue;
        }
        draw_elem(doc, e, x, y, w, h, rgba, stride, opts);
    }
}

void sc_doc_render_fractional(const sc_doc *doc, double fx, double fy, uint32_t w, uint32_t h, uint8_t *rgba,
                              size_t stride) {
    if (doc == NULL || rgba == NULL || w == 0 || h == 0) {
        return;
    }
    fill_bg(rgba, w, h, stride, doc->bg);
    for (size_t i = 0; i < doc->elem_count; ++i) {
        const doc_elem *e = &doc->elems[i];
        if ((double)(e->y + e->h + 8) < fy || (double)(e->y - 8) > fy + (double)h) {
            continue;
        }
        float rx = (float)((double)e->x - fx);
        float ry = (float)((double)e->y - fy);
        if (e->kind == ELEM_HEADING) {
            sc_draw_text_subpixel(doc->heading.size, true, false, rgba, w, h, stride, rx, ry, e->text, e->colour);
        } else if (e->kind == ELEM_TEXT) {
            sc_draw_text_subpixel(doc->body.size, false, false, rgba, w, h, stride, rx, ry, e->text, e->colour);
        } else if (e->kind == ELEM_PICTURE) {
            draw_picture(doc, e, (int32_t)floor(fx + 0.5), (int32_t)floor(fy + 0.5), w, h, rgba, stride, 255U, false,
                         false, 0U);
        } else if (e->kind == ELEM_BUTTON) {
            int32_t ix = (int32_t)floorf(rx + 0.5f);
            int32_t iy = (int32_t)floorf(ry + 0.5f);
            sc_fill_rrect(rgba, w, h, stride, ix, iy, e->w, e->h, 6, e->colour);
            sc_draw_text_subpixel(doc->small.size, false, false, rgba, w, h, stride, rx + 14.0f, ry + 7.0f, e->text,
                                  e->accent);
        }
    }
}
