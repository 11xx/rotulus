#define _POSIX_C_SOURCE 200809L

#include "content.h"
#include "glyphs.h"
#include "rotulus/rotulus.h"
#include "scenes.h"
#include "score.h"
#include "video_pipe.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef enum mock_mode {
    MOCK_ORACLE = 0,
    MOCK_ORACLE_BLEND,
    MOCK_FALSE_JOIN,
    MOCK_BAD_PIXEL,
    MOCK_BAD_PLACE,
    MOCK_NO_JOIN,
    MOCK_DROP_FRAMES,
    MOCK_SNAP_REPEAT,
} mock_mode;

typedef struct mock_part_buf {
    int32_t x0, y0, x1, y1;
    uint32_t w, h;
    uint8_t *rgba;
    float *accum;
    float *weight;
    uint32_t truth_group;
    uint32_t doc_index;
} mock_part_buf;

typedef struct mock_page_state {
    const sc_spec *spec;
    sc_scene *oracle_sc;
    mock_mode mode;
    size_t frame_idx;
    mock_part_buf parts[4];
    rot_page_part out_parts[4];
    size_t part_count;
    uint32_t width;
    uint32_t total_h;
    rot_page_stats stats;
} mock_page_state;

static struct {
    const sc_spec *spec;
    mock_mode mode;
} MOCK_CFG;

static rot_status mock_open(const rot_page_config *cfg, rot_page **out) {
    (void)cfg;
    mock_page_state *m = calloc(1, sizeof *m);
    if (m == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    m->spec = MOCK_CFG.spec;
    m->mode = MOCK_CFG.mode;
    if (!sc_scene_open(m->spec, &m->oracle_sc)) {
        free(m);
        return ROT_ERR_NO_MEMORY;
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
        free(m->parts[i].accum);
        free(m->parts[i].weight);
    }
    sc_scene_close(m->oracle_sc);
    free(m);
}

static void mock_blend_frame(mock_page_state *m, const rot_frame *frame, double ty) {
    mock_part_buf *pb = &m->parts[0];
    if (pb->accum == NULL) {
        pb->x0 = 0;
        pb->y0 = 0;
        pb->x1 = (int32_t)m->spec->doc_w;
        pb->y1 = (int32_t)m->spec->doc_h;
        pb->w = m->spec->doc_w;
        pb->h = m->spec->doc_h;
        pb->accum = calloc((size_t)pb->w * pb->h * 3U, sizeof *pb->accum);
        pb->weight = calloc((size_t)pb->w * pb->h, sizeof *pb->weight);
        assert(pb->accum != NULL && pb->weight != NULL);
    }
    int32_t base_y = (int32_t)floor(ty);
    float fy = (float)(ty - (double)base_y);
    for (uint32_t y = 0; y < frame->height; ++y) {
        int32_t dy = base_y + (int32_t)y;
        if (dy < 0 || dy >= (int32_t)pb->h) {
            continue;
        }
        uint32_t dist_edge = y < frame->height - 1U - y ? y : frame->height - 1U - y;
        float wt = (float)(dist_edge + 1U);
        const uint8_t *r0 = frame->pixels + (size_t)y * frame->stride;
        const uint8_t *r1 = (y > 0U) ? (frame->pixels + (size_t)(y - 1U) * frame->stride) : r0;
        for (uint32_t x = 0; x < frame->width && x < pb->w; ++x) {
            size_t idx = (size_t)dy * pb->w + x;
            for (int c = 0; c < 3; ++c) {
                float v = (float)r0[x * 4U + (size_t)c] * (1.0f - fy) + (float)r1[x * 4U + (size_t)c] * fy;
                pb->accum[idx * 3U + (size_t)c] += v * wt;
            }
            pb->weight[idx] += wt;
        }
    }
}

static bool mock_record_box(mock_part_buf *pb, int32_t x, int32_t y, uint32_t vw, uint32_t vh, bool first) {
    int32_t nx0 = x;
    int32_t ny0 = y;
    int32_t nx1 = x + (int32_t)vw;
    int32_t ny1 = y + (int32_t)vh;
    if (first) {
        pb->x0 = nx0;
        pb->y0 = ny0;
        pb->x1 = nx1;
        pb->y1 = ny1;
    } else {
        if (nx0 < pb->x0) {
            pb->x0 = nx0;
        }
        if (ny0 < pb->y0) {
            pb->y0 = ny0;
        }
        if (nx1 > pb->x1) {
            pb->x1 = nx1;
        }
        if (ny1 > pb->y1) {
            pb->y1 = ny1;
        }
    }
    return true;
}

static rot_status mock_add(rot_page *page, const rot_frame *frame, rot_page_step *out) {
    mock_page_state *m = (mock_page_state *)page;
    size_t i = m->frame_idx++;
    sc_step_truth st = sc_scene_step(m->oracle_sc, i);
    m->stats.frames += 1U;

    if (m->mode == MOCK_DROP_FRAMES && i >= 2U && i < 6U) {
        m->stats.lost += 1U;
        *out = (rot_page_step){.event = ROT_PAGE_LOST, .part = 0U, .x = 0, .y = 0, .exact = false};
        return ROT_OK;
    }

    int32_t ix = (int32_t)floor(st.x + 0.5);
    int32_t iy = (int32_t)floor(st.y + 0.5);
    if (m->mode == MOCK_BAD_PLACE && i == 3U) {
        iy += 2;
    }
    if (m->mode == MOCK_SNAP_REPEAT && i == 25U) {
        iy -= 1100;
    }

    if (m->mode == MOCK_ORACLE_BLEND) {
        m->part_count = 1U;
        m->parts[0].truth_group = 0U;
        m->parts[0].doc_index = 0U;
        mock_blend_frame(m, frame, st.y);
        *out = (rot_page_step){.event = ROT_PAGE_FOLLOWED, .part = 0U, .x = ix, .y = iy, .exact = false};
        return ROT_OK;
    }

    uint32_t part_idx = 0U;
    rot_page_event ev = ROT_PAGE_FOLLOWED;
    if (m->part_count == 0U) {
        m->part_count = 1U;
        m->parts[0].truth_group = st.truth_group;
        m->parts[0].doc_index = st.doc_index;
        mock_record_box(&m->parts[0], ix, iy, frame->width, frame->height, true);
    } else if (m->mode == MOCK_NO_JOIN && i == 10U) {
        part_idx = (uint32_t)m->part_count++;
        m->parts[part_idx].truth_group = st.truth_group;
        m->parts[part_idx].doc_index = st.doc_index;
        mock_record_box(&m->parts[part_idx], ix, iy, frame->width, frame->height, true);
        ev = ROT_PAGE_BROKEN;
    } else if (m->mode == MOCK_NO_JOIN && i > 10U) {
        part_idx = (uint32_t)(m->part_count - 1U);
        mock_record_box(&m->parts[part_idx], ix, iy, frame->width, frame->height, false);
    } else if (m->mode != MOCK_FALSE_JOIN && (st.truth_group != m->parts[m->part_count - 1U].truth_group ||
                                              st.doc_index != m->parts[m->part_count - 1U].doc_index)) {
        part_idx = (uint32_t)m->part_count++;
        m->parts[part_idx].truth_group = st.truth_group;
        m->parts[part_idx].doc_index = st.doc_index;
        mock_record_box(&m->parts[part_idx], ix, iy, frame->width, frame->height, true);
        ev = ROT_PAGE_BROKEN;
    } else {
        part_idx = (uint32_t)(m->part_count - 1U);
        mock_record_box(&m->parts[part_idx], ix, iy, frame->width, frame->height, false);
        if (i > 0U && m->spec->path_kind == SC_PATH_STILL) {
            ev = ROT_PAGE_SAME;
        }
    }

    *out = (rot_page_step){.event = ev, .part = part_idx, .x = ix, .y = iy, .exact = true};
    return ROT_OK;
}

static rot_page_stats mock_stats(const rot_page *page) {
    return ((const mock_page_state *)page)->stats;
}

static rot_status mock_read(void *ctx, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    mock_page_state *m = ctx;
    for (uint32_t r = 0; r < rows; ++r) {
        uint32_t cy = y + r;
        uint8_t *dst = rgba + (size_t)r * stride;
        memset(dst, 0, (size_t)m->width * 4U);
        for (size_t k = 0; k < m->part_count; ++k) {
            const rot_page_part *op = &m->out_parts[k];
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

static void mask_unshown_map_pixels(mock_page_state *m, mock_part_buf *pb) {
    if (m->spec->doc_kind != SC_DOC_MAP) {
        return;
    }
    size_t n = sc_scene_frame_count(m->oracle_sc);
    uint8_t *seen = calloc((size_t)pb->w * pb->h, 1U);
    assert(seen != NULL);
    for (size_t i = 0; i < n; ++i) {
        sc_step_truth st = sc_scene_step(m->oracle_sc, i);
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
    (void)scale;
    mock_page_state *m = (mock_page_state *)page;
    uint32_t max_w = 0;
    uint32_t cur_y = 0;
    for (size_t k = 0; k < m->part_count; ++k) {
        mock_part_buf *pb = &m->parts[k];
        pb->w = (uint32_t)(pb->x1 - pb->x0);
        pb->h = (uint32_t)(pb->y1 - pb->y0);
        if (pb->w > max_w) {
            max_w = pb->w;
        }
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
        } else {
            sc_scene_truth_band(m->oracle_sc, pb->doc_index, pb->x0, pb->y0, pb->w, pb->h, pb->rgba,
                                (size_t)pb->w * 4U);
            mask_unshown_map_pixels(m, pb);
        }
        if (m->mode == MOCK_BAD_PIXEL && k == 0U) {
            pb->rgba[10 * pb->w * 4U + 10 * 4U] ^= 1U;
        }
        uint32_t mh = (marks && k > 0U) ? 24U : 0U;
        uint32_t my = cur_y;
        cur_y += mh;
        m->out_parts[k] = (rot_page_part){
            .bounds = {.x0 = pb->x0, .y0 = pb->y0, .x1 = pb->x1, .y1 = pb->y1},
            .y_start = cur_y,
            .mark_y = my,
            .mark_height = mh,
        };
        cur_y += pb->h;
    }
    m->width = max_w;
    m->total_h = cur_y;
    *out_source = (rot_row_source){
        .width = max_w,
        .height = cur_y,
        .has_unseen = (m->spec->doc_kind == SC_DOC_MAP),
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
    .statistics = mock_stats,
    .finish = mock_finish,
    .parts = mock_parts,
};

static void test_glyphs_and_subpixel(void) {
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
}

static void test_content_determinism_and_million(void) {
    sc_doc_config cfg = {.kind = SC_DOC_MILLION, .seed = 999, .width = 900, .height = 1000000};
    sc_doc *d1 = NULL;
    sc_doc *d2 = NULL;
    assert(sc_doc_open(&cfg, &d1));
    assert(sc_doc_open(&cfg, &d2));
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

static void test_specs_table_invariants(void) {
    size_t n = sc_scene_spec_count();
    assert(n >= 35U);
    for (size_t i = 0; i < n; ++i) {
        const sc_spec *sp = sc_scene_spec_at(i);
        assert(sp != NULL && sp->name != NULL);
        assert(sp->req.max_false_joins == 0U);
        assert(sp->req.expected_parts >= 1U);
        assert(sp->req.expected_breaks == sp->req.expected_parts - 1U);
        assert(sp->req.max_peak_rss_mb <= 100.0);
        if (sp->effect_kind != SC_EFF_VIDEO && sp->effect_kind != SC_EFF_FRACTIONAL) {
            assert(sp->req.require_exact_pixels);
            assert(sp->req.max_place_err_px == 0.0);
            if (sp->effect_kind == SC_EFF_FLICKER) {
                assert(sp->req.pixel_tol == 1U);
            } else {
                assert(sp->req.pixel_tol == 0U);
            }
        }
    }
}

static void test_generator_all_scenes(void) {
    size_t n = sc_scene_spec_count();
    for (size_t i = 0; i < n; ++i) {
        const sc_spec *sp = sc_scene_spec_at(i);
        if (sp->req.uses_ffmpeg || strcmp(sp->name, "04_map_diag_l") == 0 || strcmp(sp->name, "08_floating_ui") == 0) {
            continue;
        }
        sc_scene *sc = NULL;
        assert(sc_scene_open(sp, &sc));
        size_t nf = sc_scene_frame_count(sc);
        assert(nf > 0U);
        uint8_t *buf = malloc((size_t)sp->view_w * sp->view_h * 4U);
        assert(buf != NULL);
        sc_scene_render_frame(sc, 0, buf, (size_t)sp->view_w * 4U);
        if (nf > 1U) {
            sc_scene_render_frame(sc, nf - 1U, buf, (size_t)sp->view_w * 4U);
        }
        free(buf);
        sc_scene_close(sc);
    }
}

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

static sc_result run_mock(const char *name, mock_mode mode, const char *pic_dir) {
    const sc_spec *sp = sc_scene_spec_find(name);
    assert(sp != NULL);
    MOCK_CFG.spec = sp;
    MOCK_CFG.mode = mode;
    sc_run_opts opts = {.pictures_dir = pic_dir, .ops = &MOCK_OPS, .ignore_rss_limit = running_under_asan()};
    return sc_run_scene(sp, &opts);
}

static void test_scorer_passes_and_fails(void) {
    static const char *const GOOD_SCENES[] = {
        "01_plain_down",       "04_map_diag_l",         "07c_fixed_both",     "08_floating_ui",
        "10_animated_picture", "13_moving_scrollbar",   "14_jump_no_overlap", "15_jump_then_fill",
        "18_unrelated_pages",  "23_brightness_flicker", "24_still_view",      "25_repeated_chat",
    };
    for (size_t i = 0; i < sizeof GOOD_SCENES / sizeof *GOOD_SCENES; ++i) {
        sc_result r = run_mock(GOOD_SCENES[i], MOCK_ORACLE, NULL);
        assert(r.passed);
        assert(r.false_joins == 0U);
        assert(r.diff_pixels == 0U);
    }

    sc_result fj1 = run_mock("14_jump_no_overlap", MOCK_FALSE_JOIN, NULL);
    assert(!fj1.passed && fj1.false_joins > 0U);

    sc_result fj2 = run_mock("18_unrelated_pages", MOCK_FALSE_JOIN, NULL);
    assert(!fj2.passed && fj2.false_joins > 0U);

    char pic_dir[256];
    snprintf(pic_dir, sizeof pic_dir, "/tmp/rotulus-scene-test-%d", (int)getpid());
    sc_result bp = run_mock("01_plain_down", MOCK_BAD_PIXEL, pic_dir);
    assert(!bp.passed && bp.diff_pixels == 1U && bp.diff_rows == 1U);

    static const char *const SUFFIXES[3] = {"truth", "result", "diff"};
    for (int k = 0; k < 3; ++k) {
        char path[512];
        snprintf(path, sizeof path, "%s/01_plain_down_%s.png", pic_dir, SUFFIXES[k]);
        rot_image img = {0};
        assert(rot_png_read(path, &img) == ROT_OK);
        assert(img.width == 480U && img.height == 2600U);
        rot_image_free(&img);
        unlink(path);
    }
    rmdir(pic_dir);

    sc_result bpl = run_mock("01_plain_down", MOCK_BAD_PLACE, NULL);
    assert(!bpl.passed && fabs(bpl.max_place_err_px - 2.0) < 1e-6);

    sc_result nj = run_mock("15_jump_then_fill", MOCK_NO_JOIN, NULL);
    assert(!nj.passed && nj.parts == 2U && nj.breaks == 1U);

    sc_result dr = run_mock("01_plain_down", MOCK_DROP_FRAMES, NULL);
    assert(!dr.passed && dr.lost_frames == 4U);

    sc_result sr = run_mock("25_repeated_chat", MOCK_SNAP_REPEAT, NULL);
    assert(!sr.passed && sr.false_joins > 0U);

    static const char *const APPROX[] = {"20_fractional_scale", "19c_video_crf34"};
    for (size_t i = 0; i < sizeof APPROX / sizeof *APPROX; ++i) {
        sc_result ar = run_mock(APPROX[i], MOCK_ORACLE_BLEND, NULL);
        if (!ar.skipped) {
            assert(ar.passed);
            assert(ar.false_joins == 0U);
        }
    }
}

static void test_linked_page_smoke(void) {
    static const char *const SMOKE[] = {"01_plain_down", "14_jump_no_overlap", "18_unrelated_pages", "24_still_view"};
    sc_run_opts opts = {.ignore_rss_limit = running_under_asan()};
    for (size_t i = 0; i < sizeof SMOKE / sizeof *SMOKE; ++i) {
        const sc_spec *sp = sc_scene_spec_find(SMOKE[i]);
        assert(sp != NULL);
        sc_result r = sc_run_scene(sp, &opts);
        assert(r.passed);
        assert(r.false_joins == 0U);
    }
}

int main(void) {
    test_glyphs_and_subpixel();
    test_content_determinism_and_million();
    test_specs_table_invariants();
    test_generator_all_scenes();
    test_scorer_passes_and_fails();
    test_linked_page_smoke();
    puts("test_scenes: OK");
    return 0;
}
