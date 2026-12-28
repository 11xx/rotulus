#define _POSIX_C_SOURCE 200809L

#include "content.h"
#include "glyphs.h"
#include "random_scene.h"
#include "rotulus/rotulus.h"
#include "scenes.h"
#include "score.h"
#include "video_pipe.h"

#include <assert.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef enum mock_mode {
    MOCK_ORACLE = 0,
    MOCK_ORACLE_BLEND,
    MOCK_FALSE_JOIN,
    MOCK_JOIN_WITH_LOSS,
    MOCK_BAD_PIXEL,
    MOCK_BAD_ALPHA,
    MOCK_BAD_MARK,
    MOCK_BAD_PLACE,
    MOCK_NO_JOIN,
    MOCK_DROP_FRAMES,
    MOCK_SNAP_REPEAT,
    MOCK_JOIN_LOWER_KEPT,
    MOCK_HOLE,
    MOCK_EXTRA_ROWS,
    MOCK_EMPTY_ROWS,
    MOCK_BAD_GLASS,
} mock_mode;

typedef struct mock_part_buf {
    int32_t x0, y0, x1, y1;
    uint32_t w, h;
    uint8_t *rgba;
    uint8_t *mark_rgba;
    uint32_t mark_w;
    uint32_t mark_h;
    float *accum;
    float *weight;
    uint32_t truth_group;
    uint32_t doc_index;
} mock_part_buf;

typedef struct mock_cfg {
    const sc_spec *spec;
    sc_scene *borrowed_sc;
    mock_mode mode;
} mock_cfg;

typedef struct mock_page_state {
    const sc_spec *spec;
    sc_scene *oracle_sc;
    bool owns_sc;
    mock_mode mode;
    size_t frame_idx;
    mock_part_buf parts[8];
    rot_page_part out_parts[8];
    size_t part_count;
    uint32_t width;
    uint32_t total_h;
} mock_page_state;

static bool running_under_asan(void) {
#if defined(__SANITIZE_ADDRESS__)
    return true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
    return true;
#else
    return false;
#endif
#else
    return false;
#endif
}

static rot_status mock_open(void *ctx, const rot_page_config *cfg, rot_page **out) {
    (void)cfg;
    const mock_cfg *mc = ctx;
    mock_page_state *m = calloc(1, sizeof *m);
    if (m == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    m->spec = mc->spec;
    m->mode = mc->mode;
    if (mc->borrowed_sc != NULL) {
        m->oracle_sc = mc->borrowed_sc;
        m->owns_sc = false;
    } else {
        if (!sc_scene_open(m->spec, &m->oracle_sc)) {
            free(m);
            return ROT_ERR_NO_MEMORY;
        }
        m->owns_sc = true;
    }
    *out = (rot_page *)m;
    return ROT_OK;
}

static void mock_close(rot_page *page) {
    mock_page_state *m = (mock_page_state *)page;
    if (m == NULL) {
        return;
    }
    for (size_t i = 0; i < m->part_count; ++i) {
        free(m->parts[i].rgba);
        free(m->parts[i].mark_rgba);
        free(m->parts[i].accum);
        free(m->parts[i].weight);
    }
    if (m->owns_sc) {
        sc_scene_close(m->oracle_sc);
    }
    free(m);
}

static void mock_record_box(mock_part_buf *pb, int32_t x, int32_t y, uint32_t vw, uint32_t vh, bool first) {
    int32_t nx1 = x + (int32_t)vw;
    int32_t ny1 = y + (int32_t)vh;
    if (first) {
        pb->x0 = x;
        pb->y0 = y;
        pb->x1 = nx1;
        pb->y1 = ny1;
    } else {
        if (x < pb->x0) {
            pb->x0 = x;
        }
        if (y < pb->y0) {
            pb->y0 = y;
        }
        if (nx1 > pb->x1) {
            pb->x1 = nx1;
        }
        if (ny1 > pb->y1) {
            pb->y1 = ny1;
        }
    }
}

static bool in_floating_box(const sc_spec *sp, uint32_t x, uint32_t y) {
    if ((sp->effects & SC_EFF_FLOATING_UI) == 0U) {
        return false;
    }
    int32_t sw = (int32_t)sp->view_w > SC_SEARCH_W + 40 ? SC_SEARCH_W : (int32_t)sp->view_w / 2;
    int32_t fx = (int32_t)sp->view_w - SC_FAB_W - SC_FAB_MARGIN;
    int32_t fy = (int32_t)sp->view_h - SC_FAB_H - SC_FAB_MARGIN;
    bool in_s = ((int32_t)x >= SC_SEARCH_X - 2 && (int32_t)x < SC_SEARCH_X + sw + 2 && (int32_t)y >= SC_SEARCH_Y - 2 &&
                 (int32_t)y < SC_SEARCH_Y + SC_SEARCH_H + 2);
    bool in_f = (fx > 0 && fy > 0 && (int32_t)x >= fx - 2 && (int32_t)x < fx + SC_FAB_W + 2 && (int32_t)y >= fy - 2 &&
                 (int32_t)y < fy + SC_FAB_H + 2);
    return in_s || in_f;
}

static void mock_blend_frame(mock_page_state *m, const rot_frame *frame, double tx, double ty) {
    mock_part_buf *pb = &m->parts[0];
    if (pb->accum == NULL) {
        for (size_t i = 0; i < sc_scene_frame_count(m->oracle_sc); ++i) {
            sc_step_truth st = sc_scene_step(m->oracle_sc, i);
            mock_record_box(pb, (int32_t)floor(st.x), (int32_t)floor(st.y), frame->width, frame->height, i == 0U);
        }
        pb->w = (uint32_t)(pb->x1 - pb->x0);
        pb->h = (uint32_t)(pb->y1 - pb->y0);
        pb->accum = calloc((size_t)pb->w * pb->h * 3U, sizeof *pb->accum);
        pb->weight = calloc((size_t)pb->w * pb->h, sizeof *pb->weight);
        assert(pb->accum != NULL && pb->weight != NULL);
    }
    int32_t bx = (int32_t)floor(tx);
    int32_t by = (int32_t)floor(ty);
    float fx = (float)(tx - (double)bx);
    float fy = (float)(ty - (double)by);
    for (uint32_t y = 0; y < frame->height; ++y) {
        int32_t dy = by + (int32_t)y - pb->y0;
        if (dy < 0 || dy >= (int32_t)pb->h) {
            continue;
        }
        uint32_t dist_y = y < frame->height - 1U - y ? y : frame->height - 1U - y;
        const uint8_t *r0 = frame->pixels + (size_t)y * frame->stride;
        const uint8_t *r1 = (y > 0U) ? (frame->pixels + (size_t)(y - 1U) * frame->stride) : r0;
        for (uint32_t x = 0; x < frame->width; ++x) {
            int32_t dx = bx + (int32_t)x - pb->x0;
            if (dx < 0 || dx >= (int32_t)pb->w) {
                continue;
            }
            uint32_t dist_x = x < frame->width - 1U - x ? x : frame->width - 1U - x;
            float wt = (float)((dist_x < dist_y ? dist_x : dist_y) + 1U);
            if (in_floating_box(m->spec, x, y)) {
                wt = 0.001f;
            }
            uint32_t xm = x > 0U ? x - 1U : x;
            size_t idx = (size_t)dy * pb->w + (size_t)dx;
            for (int c = 0; c < 3; ++c) {
                float top = (float)r0[x * 4U + (size_t)c] * (1.0f - fx) + (float)r0[xm * 4U + (size_t)c] * fx;
                float bot = (float)r1[x * 4U + (size_t)c] * (1.0f - fx) + (float)r1[xm * 4U + (size_t)c] * fx;
                pb->accum[idx * 3U + (size_t)c] += (top * (1.0f - fy) + bot * fy) * wt;
            }
            pb->weight[idx] += wt;
        }
    }
}

static int32_t find_or_open_mock_part(mock_page_state *m, sc_step_truth st, int32_t ix, int32_t iy, uint32_t vw,
                                      uint32_t vh, rot_page_event *out_ev) {
    for (size_t p = 0; p < m->part_count; ++p) {
        if (m->parts[p].truth_group == st.truth_group && m->parts[p].doc_index == st.doc_index) {
            mock_record_box(&m->parts[p], ix, iy, vw, vh, false);
            *out_ev = ROT_PAGE_FOLLOWED;
            return (int32_t)p;
        }
    }
    size_t p = m->part_count++;
    m->parts[p].truth_group = st.truth_group;
    m->parts[p].doc_index = st.doc_index;
    mock_record_box(&m->parts[p], ix, iy, vw, vh, true);
    *out_ev = (p == 0U) ? ROT_PAGE_FOLLOWED : ROT_PAGE_BROKEN;
    return (int32_t)p;
}

static uint32_t mock_add_join_lower_kept(mock_page_state *m, size_t i, sc_step_truth st, int32_t ix, int32_t iy,
                                         uint32_t vw, uint32_t vh, rot_page_event *out_ev) {
    if (i < 3U) {
        m->part_count = i + 1U;
        m->parts[i].truth_group = st.truth_group;
        m->parts[i].doc_index = st.doc_index;
        mock_record_box(&m->parts[i], ix, iy, vw, vh, true);
        *out_ev = (i == 0U) ? ROT_PAGE_FOLLOWED : ROT_PAGE_BROKEN;
        return (uint32_t)i;
    }
    if (i == 3U) {
        mock_record_box(&m->parts[0], ix, iy, vw, vh, false);
        *out_ev = ROT_PAGE_FOLLOWED;
        return 0U;
    }
    mock_record_box(&m->parts[0], ix, iy, vw, vh, false);
    mock_record_box(&m->parts[0], m->parts[1].x0, m->parts[1].y0, (uint32_t)(m->parts[1].x1 - m->parts[1].x0),
                    (uint32_t)(m->parts[1].y1 - m->parts[1].y0), false);
    m->parts[1] = m->parts[2];
    m->part_count = 2U;
    *out_ev = ROT_PAGE_JOINED;
    return 0U;
}

static rot_status mock_add(rot_page *page, const rot_frame *frame, rot_page_step *out) {
    mock_page_state *m = (mock_page_state *)page;
    size_t i = m->frame_idx++;
    sc_step_truth st = sc_scene_step(m->oracle_sc, i);

    if ((m->mode == MOCK_DROP_FRAMES && i >= 2U && i < 6U) || (m->mode == MOCK_JOIN_WITH_LOSS && i == 3U)) {
        *out = (rot_page_step){.event = ROT_PAGE_LOST, .part = 0U, .x = 0, .y = 0, .exact = false};
        return ROT_OK;
    }
    if (m->mode == MOCK_ORACLE && st.blank_view) {
        *out = (rot_page_step){.event = ROT_PAGE_LOST, .part = 0U, .x = 0, .y = 0, .exact = false};
        return ROT_OK;
    }
    int32_t ix = (int32_t)floor(st.x + 0.5);
    int32_t iy = (int32_t)floor(st.y + 0.5);
    if (m->mode == MOCK_ORACLE_BLEND) {
        m->part_count = 1U;
        m->parts[0].truth_group = 0U;
        m->parts[0].doc_index = 0U;
        mock_blend_frame(m, frame, st.x, st.y);
        *out = (rot_page_step){.event = ROT_PAGE_FOLLOWED, .part = 0U, .x = ix, .y = iy, .exact = false};
        return ROT_OK;
    }
    if (m->mode == MOCK_BAD_PLACE && i == 3U) {
        iy += 2;
    }
    if (m->mode == MOCK_SNAP_REPEAT && i == 25U) {
        iy -= 1100;
    }
    uint32_t part_idx = 0U;
    rot_page_event ev = ROT_PAGE_FOLLOWED;
    if (m->mode == MOCK_FALSE_JOIN || m->mode == MOCK_JOIN_WITH_LOSS) {
        if (m->part_count == 0U) {
            m->part_count = 1U;
            m->parts[0].truth_group = st.truth_group;
            m->parts[0].doc_index = st.doc_index;
            mock_record_box(&m->parts[0], ix, iy, frame->width, frame->height, true);
        } else {
            mock_record_box(&m->parts[0], ix, iy, frame->width, frame->height, false);
        }
    } else if (m->mode == MOCK_NO_JOIN && i >= 10U) {
        if (i == 10U) {
            part_idx = (uint32_t)m->part_count++;
            m->parts[part_idx].truth_group = st.truth_group;
            m->parts[part_idx].doc_index = st.doc_index;
            mock_record_box(&m->parts[part_idx], ix, iy, frame->width, frame->height, true);
            ev = ROT_PAGE_BROKEN;
        } else {
            part_idx = (uint32_t)(m->part_count - 1U);
            mock_record_box(&m->parts[part_idx], ix, iy, frame->width, frame->height, false);
        }
    } else if (m->mode == MOCK_JOIN_LOWER_KEPT) {
        part_idx = mock_add_join_lower_kept(m, i, st, ix, iy, frame->width, frame->height, &ev);
    } else {
        part_idx = (uint32_t)find_or_open_mock_part(m, st, ix, iy, frame->width, frame->height, &ev);
        if (i > 0U && m->spec->path_kind == SC_PATH_STILL) {
            ev = ROT_PAGE_SAME;
        }
    }
    *out = (rot_page_step){.event = ev, .part = part_idx, .x = ix, .y = iy, .exact = true};
    return ROT_OK;
}

static rot_status mock_read(void *ctx, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    mock_page_state *m = ctx;
    for (uint32_t r = 0; r < rows; ++r) {
        uint32_t cy = y + r;
        uint8_t *dst = rgba + (size_t)r * stride;
        memset(dst, 0, (size_t)m->width * 4U);
        for (size_t k = 0; k < m->part_count; ++k) {
            const rot_page_part *op = &m->out_parts[k];
            if (op->mark_height > 0U && cy >= op->mark_y && cy < op->mark_y + op->mark_height &&
                m->parts[k].mark_rgba != NULL) {
                memcpy(dst, m->parts[k].mark_rgba + (size_t)(cy - op->mark_y) * m->parts[k].mark_w * 4U,
                       (size_t)m->parts[k].mark_w * 4U);
                break;
            }
            uint32_t ph = m->parts[k].h;
            if (cy >= op->y_start && cy < op->y_start + ph) {
                memcpy(dst, m->parts[k].rgba + (size_t)(cy - op->y_start) * m->parts[k].w * 4U,
                       (size_t)m->parts[k].w * 4U);
                break;
            }
        }
    }
    return ROT_OK;
}

static void mask_unshown_2d_pixels(mock_page_state *m, mock_part_buf *pb) {
    if (m->spec->doc_kind != SC_DOC_MAP && m->spec->doc_kind != SC_DOC_CALENDAR_GRID) {
        return;
    }
    size_t n = sc_scene_frame_count(m->oracle_sc);
    uint8_t *seen = calloc((size_t)pb->w * pb->h, 1U);
    assert(seen != NULL);
    for (size_t i = 0; i < n; ++i) {
        sc_step_truth st = sc_scene_step(m->oracle_sc, i);
        if (st.truth_group != pb->truth_group || st.doc_index != pb->doc_index) {
            continue;
        }
        int32_t sx = (int32_t)floor(st.x + 0.5) - pb->x0;
        int32_t sy = (int32_t)floor(st.y + 0.5) - pb->y0;
        for (uint32_t r = 0; r < m->spec->view_h; ++r) {
            int32_t py = sy + (int32_t)r;
            if (py < 0 || py >= (int32_t)pb->h) {
                continue;
            }
            for (uint32_t c = 0; c < m->spec->view_w; ++c) {
                int32_t px = sx + (int32_t)c;
                if (px >= 0 && px < (int32_t)pb->w) {
                    seen[(size_t)py * pb->w + (size_t)px] = 1U;
                }
            }
        }
    }
    for (size_t p = 0; p < (size_t)pb->w * pb->h; ++p) {
        if (seen[p] == 0U) {
            memset(pb->rgba + p * 4U, 0, 4U);
        }
    }
    free(seen);
}

static rot_status mock_finish(rot_page *page, bool marks, double scale, rot_row_source *out_source) {
    mock_page_state *m = (mock_page_state *)page;
    uint32_t max_w = 0;
    for (size_t k = 0; k < m->part_count; ++k) {
        uint32_t pw = (uint32_t)(m->parts[k].x1 - m->parts[k].x0);
        if (pw > max_w) {
            max_w = pw;
        }
    }
    uint32_t cur_y = 0;
    uint32_t rows_above = 0;
    bool unseen = false;
    uint32_t break_count = m->part_count > 1U ? (uint32_t)(m->part_count - 1U) : 0U;
    uint32_t bar_h = (marks && break_count > 0U) ? rot_mark_height(max_w, scale) : 0U;
    for (size_t k = 0; k < m->part_count; ++k) {
        mock_part_buf *pb = &m->parts[k];
        pb->w = (uint32_t)(pb->x1 - pb->x0);
        pb->h = (uint32_t)(pb->y1 - pb->y0);
        pb->rgba = calloc((size_t)pb->w * pb->h, 4U);
        if (pb->rgba == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        if (m->mode == MOCK_ORACLE_BLEND) {
            for (size_t p = 0; p < (size_t)pb->w * pb->h; ++p) {
                if (pb->weight[p] > 0.0f) {
                    for (int c = 0; c < 3; ++c) {
                        int v = (int)(pb->accum[p * 3U + (size_t)c] / pb->weight[p] + 0.5f);
                        pb->rgba[p * 4U + (size_t)c] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
                    }
                    pb->rgba[p * 4U + 3U] = 255U;
                }
            }
            mask_unshown_2d_pixels(m, pb);
        } else {
            sc_scene_truth_band(m->oracle_sc, pb->doc_index, pb->x0, pb->y0, pb->w, pb->h, pb->rgba,
                                (size_t)pb->w * 4U);
            mask_unshown_2d_pixels(m, pb);
        }
        if (m->mode == MOCK_BAD_PIXEL && k == 0U) {
            pb->rgba[10 * pb->w * 4U + 10 * 4U] ^= 1U;
        }
        if (m->mode == MOCK_BAD_ALPHA && k == 0U) {
            pb->rgba[10 * pb->w * 4U + 10 * 4U + 3U] = 128U;
        }
        if (m->mode == MOCK_HOLE && k == 0U) {
            sc_step_truth st = sc_scene_step(m->oracle_sc, 0U);
            size_t x = (size_t)((int32_t)st.x - pb->x0) + m->spec->view_w / 2U;
            size_t y = (size_t)((int32_t)st.y - pb->y0) + m->spec->view_h / 2U;
            memset(pb->rgba + (y * pb->w + x) * 4U, 0, 4U);
        }
        if (m->mode == MOCK_EMPTY_ROWS && k == 0U) {
            uint8_t *grown = realloc(pb->rgba, (size_t)pb->w * (pb->h + 200U) * 4U);
            if (grown == NULL) {
                return ROT_ERR_NO_MEMORY;
            }
            memset(grown + (size_t)pb->w * pb->h * 4U, 0, (size_t)pb->w * 200U * 4U);
            pb->rgba = grown;
            pb->h += 200U;
            pb->y1 += 200;
        }
        if (m->mode == MOCK_BAD_GLASS && k == 0U) {
            for (size_t i = 0; i < (size_t)pb->w * sc_header_height(m->spec->view_h); ++i) {
                memcpy(pb->rgba + i * 4U, (const uint8_t[4]){255U, 0U, 255U, 255U}, 4U);
            }
        }
        for (size_t i = 0; i < (size_t)pb->w * pb->h; ++i) {
            unseen = unseen || pb->rgba[i * 4U + 3U] == 0U;
        }
        uint32_t mh = (k > 0U) ? bar_h : 0U;
        uint32_t my = cur_y;
        if (mh > 0U) {
            pb->mark_w = max_w;
            pb->mark_h = mh;
            pb->mark_rgba = calloc((size_t)max_w * mh, 4U);
            if (pb->mark_rgba == NULL) {
                return ROT_ERR_NO_MEMORY;
            }
            rot_mark mk = {
                .break_number = (uint32_t)k,
                .break_count = break_count,
                .lost_frames = 0U,
                .rows_above = rows_above,
            };
            rot_status mst = rot_mark_draw(&mk, max_w, scale, pb->mark_rgba, (size_t)max_w * 4U);
            if (mst != ROT_OK) {
                return mst;
            }
            if (m->mode == MOCK_BAD_MARK) {
                memset(pb->mark_rgba, 0, (size_t)max_w * mh * 4U);
            }
        }
        cur_y += mh;
        m->out_parts[k] = (rot_page_part){
            .bounds = {.x0 = pb->x0, .y0 = pb->y0, .x1 = pb->x1, .y1 = pb->y1},
            .y_start = cur_y,
            .mark_y = my,
            .mark_height = mh,
        };
        cur_y += pb->h;
        rows_above += pb->h;
    }
    if (m->mode == MOCK_EXTRA_ROWS) {
        cur_y += 200U;
    }
    m->width = max_w;
    m->total_h = cur_y;
    *out_source = (rot_row_source){
        .width = max_w,
        .height = cur_y,
        .has_unseen = unseen,
        .context = m,
        .read = mock_read,
    };
    return ROT_OK;
}

static const rot_page_part *mock_parts(const rot_page *page, size_t *out_count) {
    const mock_page_state *m = (const mock_page_state *)page;
    *out_count = m->part_count;
    return m->out_parts;
}

static const sc_page_ops MOCK_OPS = {
    .open = mock_open,
    .close = mock_close,
    .add = mock_add,
    .finish = mock_finish,
    .parts = mock_parts,
};

static sc_result run_mock_named(const char *name, mock_mode mode, const char *pic_dir) {
    const sc_spec *sp = sc_scene_spec_find(name);
    assert(sp != NULL);
    sc_scene *sc = NULL;
    assert(sc_scene_open(sp, &sc));
    mock_cfg mc = {
        .spec = sc_scene_spec(sc),
        .borrowed_sc = sc,
        .mode = mode,
    };
    sc_run_opts opts = {.pictures_dir = pic_dir, .ops = &MOCK_OPS, .ops_ctx = &mc, .ignore_rss_limit = true};
    sc_result res = sc_run_scene_open(sc, &opts);
    res.spec = sp;
    sc_scene_close(sc);
    return res;
}

static void test_glyphs_and_million(void) {
    sc_font prop = {0};
    sc_font mono = {0};
    assert(sc_font_init(&prop, 16.0f, false, false));
    assert(sc_font_init(&mono, 16.0f, false, true));
    assert(sc_font_measure(&prop, "iii") < sc_font_measure(&prop, "WWW"));
    assert(sc_font_measure(&mono, "iii") == sc_font_measure(&mono, "WWW"));
    uint8_t a[120 * 32 * 4];
    uint8_t b[120 * 32 * 4];
    memset(a, 250, sizeof a);
    memset(b, 250, sizeof b);
    sc_draw_text_subpixel(16.0f, false, false, a, 120, 32, 120 * 4, 4.0f, 4.0f, "Harbour 01",
                          (sc_rgba){30, 30, 36, 255});
    sc_draw_text_subpixel(16.0f, false, false, b, 120, 32, 120 * 4, 4.0f, 4.35f, "Harbour 01",
                          (sc_rgba){30, 30, 36, 255});
    assert(memcmp(a, b, sizeof a) != 0);
    sc_font_deinit(&prop);
    sc_font_deinit(&mono);

    sc_doc_config cfg = {.kind = SC_DOC_MILLION, .seed = 999, .width = 900, .height = 1000000};
    sc_doc *d1 = NULL;
    sc_doc *d2 = NULL;
    assert(sc_doc_open(&cfg, &d1) && sc_doc_open(&cfg, &d2));
    uint8_t *b1 = malloc(900U * 64U * 4U);
    uint8_t *b2 = malloc(900U * 64U * 4U);
    assert(b1 != NULL && b2 != NULL);
    sc_doc_render_rect(d1, 0, 999000, 900, 64, b1, 900U * 4U, NULL);
    sc_doc_render_rect(d2, 0, 999000, 900, 64, b2, 900U * 4U, NULL);
    assert(memcmp(b1, b2, 900U * 64U * 4U) == 0);
    sc_doc_render_rect(d2, 0, 999024, 900, 64, b2, 900U * 4U, NULL);
    assert(memcmp(b1, b2, 900U * 64U * 4U) != 0);
    free(b1);
    free(b2);
    sc_doc_close(d1);
    sc_doc_close(d2);
}

static void test_specs_and_oracle_all(void) {
    size_t n = sc_scene_spec_count();
    assert(n >= 52U);
    for (size_t i = 0; i < n; ++i) {
        const sc_spec *sp = sc_scene_spec_at(i);
        assert(sp != NULL && sp->name != NULL);
        assert(sp->req.max_false_joins == 0U);
        assert(sp->req.expected_parts >= 1U);
        assert(sp->req.expected_breaks == sp->req.expected_parts - 1U);
        assert(sp->req.max_peak_rss_mb <= 100.0);
    }
    /* Run all 51 non-million named scenes against the oracle across 4 workers. */
    bool asan = running_under_asan();
    pid_t pids[4] = {-1, -1, -1, -1};
    for (int w = 0; w < 4; ++w) {
        pid_t pid = fork();
        assert(pid >= 0);
        if (pid == 0) {
            for (size_t i = (size_t)w; i < n; i += 4U) {
                const sc_spec *sp = sc_scene_spec_at(i);
                if (strcmp(sp->name, "22_million_rows") == 0) {
                    continue;
                }
                if (asan && (strcmp(sp->name, "21b_large_2560x1440") == 0 ||
                             (sp->req.uses_ffmpeg && strcmp(sp->name, "30_combo_map_btn_video") != 0 &&
                              strcmp(sp->name, "19c_video_crf34") != 0))) {
                    continue;
                }
                mock_mode mode = sp->req.require_exact_pixels ? MOCK_ORACLE : MOCK_ORACLE_BLEND;
                sc_result r = run_mock_named(sp->name, mode, NULL);
                if (!r.skipped && (!r.passed || r.false_joins != 0U)) {
                    char line[768];
                    sc_format_result_line(&r, line, sizeof line);
                    fprintf(stderr, "ORACLE FAIL: %s\n", line);
                    _exit(1);
                }
            }
            _exit(0);
        }
        pids[w] = pid;
    }
    for (int w = 0; w < 4; ++w) {
        int st = 0;
        assert(waitpid(pids[w], &st, 0) == pids[w]);
        assert(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
}

static void test_oracle_random_scenes(void) {
    uint64_t count = running_under_asan() ? 24U : 60U;
    pid_t pids[4] = {-1, -1, -1, -1};
    for (int w = 0; w < 4; ++w) {
        pid_t pid = fork();
        assert(pid >= 0);
        if (pid == 0) {
            for (uint64_t i = (uint64_t)w; i < count; i += 4U) {
                uint64_t seed = sc_random_case_seed(42U, i);
                char name[64];
                sc_scene *sc = NULL;
                if (!sc_random_open(seed, name, sizeof name, &sc)) {
                    _exit(1);
                }
                const sc_spec *sp = sc_scene_spec(sc);
                mock_cfg mc = {
                    .spec = sp,
                    .borrowed_sc = sc,
                    .mode = sp->req.require_exact_pixels ? MOCK_ORACLE : MOCK_ORACLE_BLEND,
                };
                sc_run_opts opts = {.ops = &MOCK_OPS, .ops_ctx = &mc, .ignore_rss_limit = true};
                sc_result r = sc_run_scene_open(sc, &opts);
                sc_scene_close(sc);
                if (!r.passed || r.false_joins != 0U) {
                    char line[768];
                    sc_format_result_line(&r, line, sizeof line);
                    fprintf(stderr, "RANDOM ORACLE FAIL seed=0x%016llx: %s\n", (unsigned long long)seed, line);
                    _exit(1);
                }
            }
            _exit(0);
        }
        pids[w] = pid;
    }
    for (int w = 0; w < 4; ++w) {
        int st = 0;
        assert(waitpid(pids[w], &st, 0) == pids[w]);
        assert(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
}

static void test_short_join_credit(void) {
    sc_spec spec = {
        .name = "short_join",
        .summary = "short overlap with a lost frame",
        .seed = 88,
        .doc_kind = SC_DOC_ARTICLE,
        .doc_w = 240,
        .doc_h = 1200,
        .view_w = 240,
        .view_h = 240,
        .path_kind = SC_PATH_CUSTOM,
        .req =
            {
                .expected_parts = 3U,
                .expected_breaks = 2U,
                .max_lost_frames = 1U,
                .require_exact_pixels = true,
            },
    };
    sc_step_truth steps[] = {
        {.y = 0.0, .truth_group = 0U},   {.y = 216.0, .truth_group = 1U}, {.y = 0.0, .truth_group = 0U},
        {.y = 800.0, .truth_group = 2U}, {.y = 820.0, .truth_group = 2U},
    };
    sc_scene *sc = NULL;
    mock_cfg mc = {.mode = MOCK_JOIN_WITH_LOSS};
    sc_run_opts opts = {.ops = &MOCK_OPS, .ops_ctx = &mc, .ignore_rss_limit = true};
    for (size_t count = 4U; count <= 5U; ++count) {
        assert(sc_scene_open_custom(&spec, steps, count, false, &sc));
        mc.borrowed_sc = sc;
        mc.spec = sc_scene_spec(sc);
        sc_result res = sc_run_scene_open(sc, &opts);
        sc_scene_close(sc);
        if (count == 4U) {
            assert(!res.passed && res.good_joins == 1U && res.false_joins == 0U);
            assert(strstr(res.reason, "parts ") != NULL);
        } else {
            assert(!res.passed && res.good_joins == 1U && res.false_joins > 0U);
        }
    }

    spec.req.expected_parts = 2U;
    spec.req.expected_breaks = 1U;
    for (size_t rows = 14U; rows <= 15U; ++rows) {
        steps[1].y = (double)(spec.view_h - rows);
        assert(sc_scene_open_custom(&spec, steps, 2U, false, &sc));
        mc.borrowed_sc = sc;
        mc.spec = sc_scene_spec(sc);
        sc_result res = sc_run_scene_open(sc, &opts);
        sc_scene_close(sc);
        if (rows == 14U) {
            assert(!res.passed && res.false_joins > 0U);
        } else {
            assert(res.passed && res.good_joins == 1U);
        }
    }
}

static void test_scorer_failures_and_diagnostics(void) {
    static const char *const FJ_SCENES[] = {
        "14_jump_no_overlap",   "18_unrelated_pages",  "26b_ambig_chat_jump",
        "27b_ambig_table_jump", "28b_ambig_grid_jump",
    };
    for (size_t i = 0; i < sizeof FJ_SCENES / sizeof *FJ_SCENES; ++i) {
        sc_result fj = run_mock_named(FJ_SCENES[i], MOCK_FALSE_JOIN, NULL);
        assert(!fj.passed && fj.false_joins > 0U);
        assert(fj.first_wrong.valid && fj.first_wrong.overlap_prev_pct < 1.0);
    }

    char pic_dir[] = "/tmp/rotulus-scene-test-XXXXXX";
    assert(mkdtemp(pic_dir) != NULL);
    sc_result bp = run_mock_named("01_plain_down", MOCK_BAD_PIXEL, pic_dir);
    assert(!bp.passed && bp.diff_pixels == 1U && bp.diff_rows == 1U);
    static const char *const SUFFIXES[3] = {"truth", "result", "diff"};
    for (int k = 0; k < 3; ++k) {
        char path[512];
        int pn = snprintf(path, sizeof path, "%s/01_plain_down_%s.png", pic_dir, SUFFIXES[k]);
        assert(pn > 0 && (size_t)pn < sizeof path);
        rot_image img = {0};
        assert(rot_png_read(path, &img) == ROT_OK && img.width == 480U && img.height == 2600U);
        rot_image_free(&img);
        unlink(path);
    }
    rmdir(pic_dir);

    sc_result ba = run_mock_named("01_plain_down", MOCK_BAD_ALPHA, NULL);
    assert(!ba.passed && ba.diff_pixels == 1U && ba.diff_rows == 1U);

    /* A map shows its page in part, so a hole counts only where a frame was. */
    static const char *const HOLE_SCENES[] = {"01_plain_down", "04_map_diag_l"};
    for (size_t i = 0; i < sizeof HOLE_SCENES / sizeof *HOLE_SCENES; ++i) {
        sc_result hole = run_mock_named(HOLE_SCENES[i], MOCK_HOLE, NULL);
        assert(!hole.passed && hole.diff_pixels == 1U && hole.diff_rows == 1U);
    }
    sc_result extra = run_mock_named("01_plain_down", MOCK_EXTRA_ROWS, NULL);
    assert(!extra.passed && strstr(extra.reason, "its parts fill") != NULL);
    sc_result empty = run_mock_named("01_plain_down", MOCK_EMPTY_ROWS, NULL);
    assert(!empty.passed && strstr(empty.reason, "empty rows") != NULL);
    sc_result glass = run_mock_named("31_combo_dark_glass_hdr", MOCK_BAD_GLASS, NULL);
    assert(!glass.passed && glass.diff_rows == SC_HEADER_H);

    sc_result bm = run_mock_named("14_jump_no_overlap", MOCK_BAD_MARK, NULL);
    assert(!bm.passed && strstr(bm.reason, "break marks") != NULL);

    sc_result bpl = run_mock_named("01_plain_down", MOCK_BAD_PLACE, NULL);
    assert(!bpl.passed && fabs(bpl.max_place_err_px - 2.0) < 1e-6);
    assert(bpl.first_wrong.valid && bpl.first_wrong.frame == 3U);

    sc_result nj = run_mock_named("15_jump_then_fill", MOCK_NO_JOIN, NULL);
    assert(!nj.passed && nj.parts == 2U && nj.breaks == 1U && nj.first_wrong.valid);

    sc_result dr = run_mock_named("01_plain_down", MOCK_DROP_FRAMES, NULL);
    assert(!dr.passed && dr.lost_frames == 4U);
    assert(dr.first_wrong.valid && dr.first_wrong.frame == 2U && dr.first_wrong.event == ROT_PAGE_LOST &&
           dr.first_wrong.overlap_prev_pct > 70.0);

    sc_result sr = run_mock_named("25_repeated_chat", MOCK_SNAP_REPEAT, NULL);
    assert(!sr.passed && sr.false_joins > 0U && sr.first_wrong.valid && sr.first_wrong.frame == 25U);
}

/* A runner that cannot learn how a child ended must not take that for success. */
static void test_child_status(void) {
    for (int ignored = 0; ignored < 2; ++ignored) {
        void (*before)(int) = signal(SIGCHLD, ignored ? SIG_IGN : SIG_DFL);
        for (int code = 0; code < 2; ++code) {
            pid_t pid = fork();
            assert(pid >= 0);
            if (pid == 0) {
                _exit(code);
            }
            assert(sc_wait_child(pid) == (ignored ? -1 : code));
        }
        signal(SIGCHLD, before);
    }
}

static void test_random_consistency_and_pointer_rules(void) {
    /* Every non-fractional random scene must emit strictly integer coordinates. */
    for (uint64_t i = 0; i < 80U; ++i) {
        uint64_t seed = sc_random_case_seed(1337U, i);
        char name[64];
        sc_scene *sc = NULL;
        assert(sc_random_open(seed, name, sizeof name, &sc));
        const sc_spec *sp = sc_scene_spec(sc);
        bool frac = (sp->effects & SC_EFF_FRACTIONAL) != 0U;
        size_t n = sc_scene_frame_count(sc);
        for (size_t f = 0; f < n; ++f) {
            sc_step_truth st = sc_scene_step(sc, f);
            if (!frac) {
                assert(fabs(st.x - floor(st.x + 0.5)) < 1e-9);
                assert(fabs(st.y - floor(st.y + 0.5)) < 1e-9);
            }
        }
        sc_scene_close(sc);
    }

    /* Pointer pixel is exempt only when never uncovered by any frame. */
    sc_spec still_ptr = {
        .name = "still_ptr_test",
        .summary = "still pointer test",
        .seed = 77,
        .doc_kind = SC_DOC_ARTICLE,
        .doc_w = 240,
        .doc_h = 240,
        .view_w = 240,
        .view_h = 240,
        .path_kind = SC_PATH_CUSTOM,
        .effects = SC_EFF_POINTER_STILL,
    };
    sc_step_truth still_steps[4] = {0};
    sc_scene *sc_still = NULL;
    assert(sc_scene_open_custom(&still_ptr, still_steps, 4U, false, &sc_still));
    uint8_t white_px[4] = {255, 255, 255, 255};
    uint8_t bad_px[4] = {12, 200, 34, 255};
    uint8_t truth_px[4] = {40, 40, 40, 255};
    assert(sc_scene_pixel_matches(sc_still, 0U, 120, 120, white_px, truth_px, 0U));
    assert(!sc_scene_pixel_matches(sc_still, 0U, 120, 120, bad_px, truth_px, 0U));
    sc_scene_close(sc_still);

    const sc_spec *moving_sp = sc_scene_spec_find("09a_pointer_still");
    assert(moving_sp != NULL);
    sc_scene *sc_scroll = NULL;
    assert(sc_scene_open(moving_sp, &sc_scroll));
    assert(!sc_scene_pixel_matches(sc_scroll, 0U, 240, 280, white_px, truth_px, 0U));
    sc_scene_close(sc_scroll);

    /* Lower-ID kept part bridging a higher-ID part in a 3-to-2 join must not misalign part 2. */
    sc_spec join_spec = {
        .name = "join_lower_kept_test",
        .summary = "3-to-2 join with lower-ID kept part",
        .seed = 88,
        .doc_kind = SC_DOC_ARTICLE,
        .doc_w = 240,
        .doc_h = 1400,
        .view_w = 240,
        .view_h = 240,
        .path_kind = SC_PATH_CUSTOM,
        .effects = SC_EFF_NONE,
        .req =
            {
                .expected_parts = 2U,
                .expected_breaks = 1U,
                .max_place_err_px = 0.0,
                .pixel_tol = 0U,
                .min_seen_frac = 1.0,
                .max_false_joins = 0U,
                .max_lost_frames = 0U,
                .max_peak_rss_mb = 100.0,
                .require_exact_pixels = true,
            },
    };
    sc_step_truth join_steps[5] = {
        {.x = 0.0, .y = 0.0, .doc_index = 0U, .truth_group = 0U},
        {.x = 0.0, .y = 300.0, .doc_index = 0U, .truth_group = 0U},
        {.x = 0.0, .y = 900.0, .doc_index = 0U, .truth_group = 1U},
        {.x = 0.0, .y = 20.0, .doc_index = 0U, .truth_group = 0U},
        {.x = 0.0, .y = 140.0, .doc_index = 0U, .truth_group = 0U},
    };
    sc_scene *sc_join = NULL;
    assert(sc_scene_open_custom(&join_spec, join_steps, 5U, false, &sc_join));
    mock_cfg mc = {.spec = sc_scene_spec(sc_join), .borrowed_sc = sc_join, .mode = MOCK_JOIN_LOWER_KEPT};
    sc_run_opts opts = {.ops = &MOCK_OPS, .ops_ctx = &mc, .ignore_rss_limit = true};
    sc_result jr = sc_run_scene_open(sc_join, &opts);
    sc_scene_close(sc_join);
    assert(jr.passed && jr.parts == 2U && jr.breaks == 1U && jr.diff_pixels == 0U && jr.false_joins == 0U);
}

static void test_table_scrolls(void) {
    static const uint64_t seeds[] = {
        UINT64_C(0x0cbf66dfa0007529),
        UINT64_C(0x10eaaf6dce710421),
        UINT64_C(0xb59fe9c0590b99d9),
    };
    sc_run_opts opts = {.ignore_rss_limit = running_under_asan()};
    for (size_t i = 0; i < sizeof seeds / sizeof *seeds; ++i) {
        char name[64];
        sc_scene *sc = NULL;
        assert(sc_random_open(seeds[i], name, sizeof name, &sc));
        sc_result res = sc_run_scene_open(sc, &opts);
        assert(res.passed);
        sc_scene_close(sc);
    }
}

/* Content that repeats, with the most parts and lost frames each scene may end with. */
static void test_repeating_content(void) {
    static const struct {
        uint64_t seed;
        uint32_t parts; /* most that may remain */
        uint32_t lost;
        bool passes;
    } cases[] = {
        /* a calendar that jumps by several cells */
        {UINT64_C(0x7613d872b612aa76), 2U, 3U, true},
        /* a terminal and a chat of which a thin strip also fits elsewhere */
        {UINT64_C(0x0c5706153e27c23e), 1U, 0U, true},
        {UINT64_C(0x03814401371e3370), 1U, 0U, true},
        /* a chat with a thin, unlike copy in an earlier part */
        {UINT64_C(0xe58f91ff71481423), 4U, 19U, false},
        /* a flickering article whose parts contradict each other */
        {UINT64_C(0x22ee241e68c98bc5), 1U, 1U, true},
        /* two chats whose lines share columns and rows with other lines, but are no grid */
        {UINT64_C(0x7675280b8ff2e806), 1U, 0U, true},
        {UINT64_C(0xa3e11e4346f95ccc), 1U, 0U, true},
    };
    sc_run_opts opts = {.ignore_rss_limit = running_under_asan()};
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        char name[64];
        sc_scene *sc = NULL;
        assert(sc_random_open(cases[i].seed, name, sizeof name, &sc));
        sc_result res = sc_run_scene_open(sc, &opts);
        assert(res.false_joins == 0U && res.parts > 0U && res.passed == cases[i].passes);
        assert(res.parts <= cases[i].parts && res.lost_frames <= cases[i].lost);
        sc_scene_close(sc);
    }
}

/* A sheet of ruled cells repeats both ways, but the few filled ones tell its places apart. */
static void test_sparse_sheet(void) {
    enum { DOC_W = 1600, DOC_H = 2400, VIEW_W = 320, VIEW_H = 240, CELL_W = 88, CELL_H = 25, STEPS = 24 };
    const size_t stride = (size_t)DOC_W * 4U;
    uint8_t *doc = malloc(stride * DOC_H);
    assert(doc != NULL);
    memset(doc, 255, stride * DOC_H);
    for (int y = 0; y < DOC_H; y += CELL_H) {
        sc_fill_rect(doc, DOC_W, DOC_H, stride, 0, y, DOC_W, 1, (sc_rgba){212U, 212U, 212U, 255U});
    }
    for (int x = 0; x < DOC_W; x += CELL_W) {
        sc_fill_rect(doc, DOC_W, DOC_H, stride, x, 0, 1, DOC_H, (sc_rgba){212U, 212U, 212U, 255U});
    }
    sc_font font = {0};
    assert(sc_font_init(&font, 13.0f, false, false));
    sc_rng rng = {.state = 3U};
    for (int y = 0; y + CELL_H <= DOC_H; y += CELL_H) {
        for (int x = 0; x + CELL_W <= DOC_W; x += CELL_W) {
            if (sc_rng_u32(&rng, 100U) < 12U) {
                char text[16];
                (void)snprintf(text, sizeof text, "%u", sc_rng_u32(&rng, 100000U));
                sc_font_draw(&font, doc, DOC_W, DOC_H, stride, x + 5, y + 3, text, (sc_rgba){30U, 30U, 30U, 255U});
            }
        }
    }
    sc_font_deinit(&font);
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    int x = 0;
    int y = 0;
    int lost = 0;
    /* A part counts from its own first view. */
    bool known[STEPS] = {false};
    int origin_x[STEPS] = {0};
    int origin_y[STEPS] = {0};
    for (int i = 0; i < STEPS; ++i) {
        rot_frame frame = {
            .width = VIEW_W, .height = VIEW_H, .stride = stride, .pixels = doc + (size_t)y * stride + (size_t)x * 4U};
        rot_page_step step = {0};
        assert(rot_page_add(page, &frame, &step) == ROT_OK);
        lost += step.event == ROT_PAGE_LOST ? 1 : 0;
        if (step.event != ROT_PAGE_LOST) {
            assert(step.part < STEPS);
            if (!known[step.part]) {
                known[step.part] = true;
                origin_x[step.part] = x - step.x;
                origin_y[step.part] = y - step.y;
            }
            assert(step.x + origin_x[step.part] == x && step.y + origin_y[step.part] == y);
        }
        x += (int)sc_rng_u32(&rng, 50U);
        y += 8 + (int)sc_rng_u32(&rng, 72U);
    }
    assert(lost <= 3); /* a view of hardly more than rules cannot be placed */
    rot_page_close(page);
    free(doc);
}

static void test_flicker_placement(void) {
    char name[64];
    sc_scene *sc = NULL;
    assert(sc_random_open(UINT64_C(0x334168a204977d6b), name, sizeof name, &sc));
    const sc_spec *spec = sc_scene_spec(sc);
    size_t stride = (size_t)spec->view_w * 4U;
    uint8_t *pixels = malloc(stride * spec->view_h);
    assert(pixels != NULL);
    rot_frame frame = {
        .width = spec->view_w,
        .height = spec->view_h,
        .stride = stride,
        .pixels = pixels,
    };
    rot_page *page = NULL;
    assert(rot_page_open(NULL, &page) == ROT_OK);
    rot_page_step previous = {0};
    size_t count = sc_scene_frame_count(sc);
    assert(count >= 2U);
    for (size_t i = 0; i < count; ++i) {
        sc_scene_render_frame(sc, i, pixels, stride);
        rot_page_step step = {0};
        assert(rot_page_add(page, &frame, &step) == ROT_OK);
        if (i == count - 1U) {
            assert(previous.event == ROT_PAGE_FOLLOWED && step.event == ROT_PAGE_FOLLOWED);
            assert(step.part == previous.part && step.x == previous.x);
            assert(step.y - previous.y == sc_scene_step(sc, i).y - sc_scene_step(sc, i - 1U).y);
        }
        previous = step;
    }
    rot_page_close(page);
    free(pixels);
    sc_scene_close(sc);
}

static void test_linked_page_smoke(void) {
    static const char *const SMOKE[] = {"01_plain_down", "14_jump_no_overlap", "24_still_view", "35_real_wheel_60fps"};
    sc_run_opts opts = {.ignore_rss_limit = running_under_asan()};
    for (size_t i = 0; i < sizeof SMOKE / sizeof *SMOKE; ++i) {
        const sc_spec *sp = sc_scene_spec_find(SMOKE[i]);
        assert(sp != NULL);
        sc_result r = sc_run_scene(sp, &opts);
        assert(r.passed && r.false_joins == 0U);
    }
}

int main(void) {
    test_glyphs_and_million();
    test_specs_and_oracle_all();
    test_oracle_random_scenes();
    test_short_join_credit();
    test_scorer_failures_and_diagnostics();
    test_child_status();
    test_random_consistency_and_pointer_rules();
    test_table_scrolls();
    test_repeating_content();
    test_sparse_sheet();
    test_flicker_placement();
    test_linked_page_smoke();
    puts("test_scenes: OK");
    return 0;
}
