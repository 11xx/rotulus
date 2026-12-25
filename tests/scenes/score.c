#define _POSIX_C_SOURCE 200809L

#include "score.h"
#include "video_pipe.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

enum {
    MAX_TRACKED_PARTS = 128,
    VERIFY_BAND_ROWS = 128,
};

typedef struct part_track {
    bool active;
    bool absorbed;
    uint32_t part_id;
    uint32_t doc_index;
    uint32_t truth_group;
    double origin_x;
    double origin_y;
    size_t first_frame;
    size_t last_frame;
} part_track;

typedef struct step_tracker {
    part_track parts[MAX_TRACKED_PARTS];
    size_t count;
    bool has_prev;
    uint32_t prev_part;
    double prev_tx;
    double prev_ty;
    uint32_t prev_group;
    uint32_t prev_doc;
    double max_err;
    double sum_err;
    uint32_t followed;
    uint32_t lost;
    uint32_t false_joins;
} step_tracker;

static double now_ms(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

double sc_peak_rss_mb(void) {
    FILE *fp = fopen("/proc/self/status", "r");
    if (fp != NULL) {
        char line[256];
        while (fgets(line, sizeof line, fp) != NULL) {
            unsigned long kb = 0;
            if (sscanf(line, "VmHWM: %lu kB", &kb) == 1) {
                fclose(fp);
                return (double)kb / 1024.0;
            }
        }
        fclose(fp);
    }
    struct rusage ru = {0};
    if (getrusage(RUSAGE_SELF, &ru) == 0) {
        return (double)ru.ru_maxrss / 1024.0;
    }
    return 0.0;
}

static part_track *find_track(step_tracker *tr, uint32_t part_id) {
    for (size_t i = 0; i < tr->count; ++i) {
        if (tr->parts[i].active && tr->parts[i].part_id == part_id) {
            return &tr->parts[i];
        }
    }
    return NULL;
}

static part_track *open_track(step_tracker *tr, uint32_t part_id, sc_step_truth st, rot_page_step step, size_t frame) {
    part_track *pt = find_track(tr, part_id);
    if (pt == NULL) {
        if (tr->count >= MAX_TRACKED_PARTS) {
            return NULL;
        }
        pt = &tr->parts[tr->count++];
    }
    *pt = (part_track){
        .active = true,
        .absorbed = false,
        .part_id = part_id,
        .doc_index = st.doc_index,
        .truth_group = st.truth_group,
        .origin_x = st.x - (double)step.x,
        .origin_y = st.y - (double)step.y,
        .first_frame = frame,
        .last_frame = frame,
    };
    return pt;
}

static void record_step(step_tracker *tr, const sc_spec *sp, size_t idx, sc_step_truth st, rot_page_step step) {
    double fj_thresh = sp->req.require_exact_pixels ? 4.0 : 12.0;
    switch (step.event) {
    case ROT_PAGE_LOST:
        tr->lost += 1U;
        return;
    case ROT_PAGE_SAME:
        if (!tr->has_prev) {
            open_track(tr, step.part, st, step, idx);
        } else if (!st.blank_view) {
            if (st.truth_group != tr->prev_group || st.doc_index != tr->prev_doc) {
                tr->false_joins += 1U;
            }
            double err = hypot(st.x - tr->prev_tx, st.y - tr->prev_ty);
            if (err > tr->max_err) {
                tr->max_err = err;
            }
            tr->sum_err += err;
            tr->followed += 1U;
            if (err >= fj_thresh) {
                tr->false_joins += 1U;
            }
        }
        tr->has_prev = true;
        tr->prev_part = step.part;
        tr->prev_tx = st.x;
        tr->prev_ty = st.y;
        tr->prev_group = st.truth_group;
        tr->prev_doc = st.doc_index;
        return;
    case ROT_PAGE_BROKEN:
        open_track(tr, step.part, st, step, idx);
        tr->has_prev = true;
        tr->prev_part = step.part;
        tr->prev_tx = st.x;
        tr->prev_ty = st.y;
        tr->prev_group = st.truth_group;
        tr->prev_doc = st.doc_index;
        return;
    case ROT_PAGE_FOLLOWED:
    case ROT_PAGE_JOINED: {
        if (step.event == ROT_PAGE_JOINED && tr->has_prev && tr->prev_part != step.part) {
            part_track *old = find_track(tr, tr->prev_part);
            if (old != NULL) {
                old->absorbed = true;
                if (old->truth_group != st.truth_group || old->doc_index != st.doc_index) {
                    tr->false_joins += 1U;
                }
            }
        }
        part_track *pt = find_track(tr, step.part);
        if (pt == NULL) {
            open_track(tr, step.part, st, step, idx);
        } else {
            if (st.truth_group != pt->truth_group || st.doc_index != pt->doc_index) {
                tr->false_joins += 1U;
            }
            double ex = ((double)step.x + pt->origin_x) - st.x;
            double ey = ((double)step.y + pt->origin_y) - st.y;
            double err = hypot(ex, ey);
            if (err > tr->max_err) {
                tr->max_err = err;
            }
            tr->sum_err += err;
            tr->followed += 1U;
            if (err >= fj_thresh) {
                tr->false_joins += 1U;
            }
            pt->last_frame = idx;
        }
        tr->has_prev = true;
        tr->prev_part = step.part;
        tr->prev_tx = st.x;
        tr->prev_ty = st.y;
        tr->prev_group = st.truth_group;
        tr->prev_doc = st.doc_index;
        return;
    }
    }
}

typedef struct shown_info {
    uint64_t shown_pixels;
    uint8_t *mask_2d; /* non-NULL only for 2D map scenes (1 bit per pixel) */
    uint32_t mask_w;
    uint32_t mask_h;
} shown_info;

static bool build_shown_map(const sc_scene *sc, shown_info *out) {
    const sc_spec *sp = sc_scene_spec(sc);
    size_t n = sc_scene_frame_count(sc);
    size_t bits = (size_t)sp->doc_w * sp->doc_h;
    uint8_t *mask = calloc((bits + 7U) / 8U, 1U);
    if (mask == NULL) {
        return false;
    }
    uint64_t count = 0;
    for (size_t i = 0; i < n; ++i) {
        sc_step_truth st = sc_scene_step(sc, i);
        int32_t ix = (int32_t)floor(st.x + 0.5);
        int32_t iy = (int32_t)floor(st.y + 0.5);
        for (uint32_t r = 0; r < sp->view_h; ++r) {
            int32_t gy = iy + (int32_t)r;
            if (gy < 0 || gy >= (int32_t)sp->doc_h) {
                continue;
            }
            for (uint32_t c = 0; c < sp->view_w; ++c) {
                int32_t gx = ix + (int32_t)c;
                if (gx < 0 || gx >= (int32_t)sp->doc_w) {
                    continue;
                }
                size_t bit = (size_t)gy * sp->doc_w + (size_t)gx;
                if ((mask[bit >> 3] & (1U << (bit & 7U))) == 0U) {
                    mask[bit >> 3] |= (uint8_t)(1U << (bit & 7U));
                    count += 1U;
                }
            }
        }
    }
    out->shown_pixels = count;
    out->mask_2d = mask;
    out->mask_w = sp->doc_w;
    out->mask_h = sp->doc_h;
    return true;
}

static uint64_t shown_vertical_doc_rows(const sc_scene *sc, uint32_t doc_idx) {
    const sc_spec *sp = sc_scene_spec(sc);
    size_t n = sc_scene_frame_count(sc);
    int32_t seg0_a = 0x7FFFFFFF;
    int32_t seg0_b = -1;
    int32_t seg1_a = 0x7FFFFFFF;
    int32_t seg1_b = -1;
    for (size_t i = 0; i < n; ++i) {
        sc_step_truth st = sc_scene_step(sc, i);
        if (st.doc_index != doc_idx) {
            continue;
        }
        int32_t y0 = (int32_t)floor(st.y + 0.5);
        int32_t y1 = y0 + (int32_t)sp->view_h;
        if (st.truth_group == 0U) {
            if (y0 < seg0_a) {
                seg0_a = y0;
            }
            if (y1 > seg0_b) {
                seg0_b = y1;
            }
        } else {
            if (y0 < seg1_a) {
                seg1_a = y0;
            }
            if (y1 > seg1_b) {
                seg1_b = y1;
            }
        }
    }
    if (seg0_b > seg0_a && seg1_b > seg1_a) {
        if (seg1_a <= seg0_b && seg0_a <= seg1_b) {
            int32_t lo = seg0_a < seg1_a ? seg0_a : seg1_a;
            int32_t hi = seg0_b > seg1_b ? seg0_b : seg1_b;
            return (uint64_t)(hi - lo);
        }
        return (uint64_t)(seg0_b - seg0_a) + (uint64_t)(seg1_b - seg1_a);
    }
    if (seg0_b > seg0_a) {
        return (uint64_t)(seg0_b - seg0_a);
    }
    return seg1_b > seg1_a ? (uint64_t)(seg1_b - seg1_a) : 0U;
}

static bool build_shown_info(const sc_scene *sc, shown_info *out) {
    *out = (shown_info){0};
    const sc_spec *sp = sc_scene_spec(sc);
    if (sp->doc_kind == SC_DOC_MAP) {
        return build_shown_map(sc, out);
    }
    size_t n = sc_scene_frame_count(sc);
    for (uint32_t d = 0; d < 2U; ++d) {
        if (sp->path_kind == SC_PATH_SIDEWAYS) {
            int32_t min_x = 0x7FFFFFFF;
            int32_t max_x = -1;
            for (size_t i = 0; i < n; ++i) {
                sc_step_truth st = sc_scene_step(sc, i);
                if (st.doc_index != d) {
                    continue;
                }
                int32_t x0 = (int32_t)floor(st.x + 0.5);
                int32_t x1 = x0 + (int32_t)sp->view_w;
                if (x0 < min_x) {
                    min_x = x0;
                }
                if (x1 > max_x) {
                    max_x = x1;
                }
            }
            if (max_x > min_x) {
                out->shown_pixels += (uint64_t)(max_x - min_x) * sp->view_h;
            }
        } else {
            out->shown_pixels += shown_vertical_doc_rows(sc, d) * sp->view_w;
        }
    }
    return true;
}

static bool mask_is_shown(const shown_info *si, int32_t gx, int32_t gy) {
    if (si->mask_2d == NULL) {
        return true;
    }
    if (gx < 0 || gy < 0 || gx >= (int32_t)si->mask_w || gy >= (int32_t)si->mask_h) {
        return false;
    }
    size_t bit = (size_t)gy * si->mask_w + (size_t)gx;
    return (si->mask_2d[bit >> 3] & (1U << (bit & 7U))) != 0U;
}

static void resolve_part_aligns(const step_tracker *tr, size_t part_count, sc_part_align *aligns) {
    size_t out_i = 0;
    if (part_count == 1U && tr->has_prev) {
        for (size_t i = 0; i < tr->count; ++i) {
            if (tr->parts[i].active && tr->parts[i].part_id == tr->prev_part) {
                aligns[0] = (sc_part_align){
                    .doc_index = tr->parts[i].doc_index,
                    .origin_x = (int32_t)floor(tr->parts[i].origin_x + 0.5),
                    .origin_y = (int32_t)floor(tr->parts[i].origin_y + 0.5),
                };
                return;
            }
        }
    }
    for (size_t i = 0; i < tr->count && out_i < part_count; ++i) {
        if (tr->parts[i].active && !tr->parts[i].absorbed) {
            aligns[out_i++] = (sc_part_align){
                .doc_index = tr->parts[i].doc_index,
                .origin_x = (int32_t)floor(tr->parts[i].origin_x + 0.5),
                .origin_y = (int32_t)floor(tr->parts[i].origin_y + 0.5),
            };
        }
    }
    while (out_i < part_count) {
        aligns[out_i++] = (sc_part_align){0};
    }
}

static bool verify_pixels(const sc_scene *sc, const rot_row_source *src, const rot_page_part *parts, size_t part_count,
                          const sc_part_align *aligns, const shown_info *shown, sc_result *res) {
    uint8_t tol = sc_scene_spec(sc)->req.pixel_tol;
    size_t got_stride = (size_t)src->width * 4U;
    uint8_t *got_buf = calloc((size_t)VERIFY_BAND_ROWS, got_stride);
    uint8_t *truth_buf = calloc((size_t)VERIFY_BAND_ROWS, got_stride);
    if (got_buf == NULL || truth_buf == NULL) {
        free(got_buf);
        free(truth_buf);
        return false;
    }

    for (size_t k = 0; k < part_count; ++k) {
        rot_box b = parts[k].bounds;
        if (b.x1 <= b.x0 || b.y1 <= b.y0) {
            continue;
        }
        uint32_t pw = (uint32_t)(b.x1 - b.x0);
        uint32_t ph = (uint32_t)(b.y1 - b.y0);
        if (pw > src->width || parts[k].y_start + ph > src->height) {
            snprintf(res->reason, sizeof res->reason, "part %zu bounds exceed finished picture", k);
            free(got_buf);
            free(truth_buf);
            return false;
        }
        uint32_t doc_idx = aligns[k].doc_index;
        int32_t tx0 = b.x0 + aligns[k].origin_x;
        int32_t ty0 = b.y0 + aligns[k].origin_y;
        size_t t_stride = (size_t)pw * 4U;

        for (uint32_t ry = 0; ry < ph; ry += VERIFY_BAND_ROWS) {
            uint32_t bh = (ry + VERIFY_BAND_ROWS <= ph) ? VERIFY_BAND_ROWS : (ph - ry);
            if (src->read(src->context, parts[k].y_start + ry, bh, got_buf, got_stride) != ROT_OK) {
                snprintf(res->reason, sizeof res->reason, "row source read failed at row %u", parts[k].y_start + ry);
                free(got_buf);
                free(truth_buf);
                return false;
            }
            sc_scene_truth_band(sc, doc_idx, tx0, ty0 + (int32_t)ry, pw, bh, truth_buf, t_stride);
            bool exact_req = sc_scene_spec(sc)->req.require_exact_pixels;
            for (uint32_t r = 0; r < bh; ++r) {
                const uint8_t *grow = got_buf + (size_t)r * got_stride;
                const uint8_t *trow = truth_buf + (size_t)r * t_stride;
                uint64_t row_diff_px = 0;
                uint64_t row_err_sum = 0;
                uint64_t row_seen = 0;
                for (uint32_t c = 0; c < pw; ++c) {
                    const uint8_t *gp = grow + (size_t)c * 4U;
                    const uint8_t *tp = trow + (size_t)c * 4U;
                    int32_t gx = tx0 + (int32_t)c;
                    int32_t gy = ty0 + (int32_t)(ry + r);
                    if (gp[3] != 0U) {
                        res->seen_pixels += 1U;
                        res->total_pixels += 1U;
                        row_seen += 1U;
                        int m = 0;
                        for (int ch = 0; ch < 3; ++ch) {
                            int d = (int)gp[ch] - (int)tp[ch];
                            if (d < 0) {
                                d = -d;
                            }
                            if (d > m) {
                                m = d;
                            }
                        }
                        row_err_sum += (uint64_t)m;
                        if (!mask_is_shown(shown, gx, gy) ||
                            !sc_scene_pixel_matches(sc, doc_idx, gx, gy, gp, tp, tol)) {
                            res->diff_pixels += 1U;
                            row_diff_px += 1U;
                        }
                    }
                }
                res->total_rows += 1U;
                bool row_bad =
                    exact_req ? (row_diff_px > 0U) : (row_seen > 0U && row_err_sum > row_seen * (uint64_t)(tol / 2U));
                if (row_bad) {
                    res->diff_rows += 1U;
                }
            }
        }
    }
    free(got_buf);
    free(truth_buf);
    return true;
}

static void evaluate_requirements(sc_result *res, bool ignore_rss) {
    const sc_requirement *req = &res->spec->req;
    if (res->reason[0] != '\0') {
        res->passed = false;
        return;
    }
    if (res->false_joins > req->max_false_joins) {
        snprintf(res->reason, sizeof res->reason, "false joins %u (max %u)", res->false_joins, req->max_false_joins);
        return;
    }
    if (res->parts != req->expected_parts || res->breaks != req->expected_breaks) {
        snprintf(res->reason, sizeof res->reason, "parts %u breaks %u (expected %u/%u)", res->parts, res->breaks,
                 req->expected_parts, req->expected_breaks);
        return;
    }
    if (res->max_place_err_px > req->max_place_err_px + 1e-9) {
        snprintf(res->reason, sizeof res->reason, "place err %.2f px (max %.2f)", res->max_place_err_px,
                 req->max_place_err_px);
        return;
    }
    if (res->lost_frames > req->max_lost_frames) {
        snprintf(res->reason, sizeof res->reason, "lost %u frames (max %u)", res->lost_frames, req->max_lost_frames);
        return;
    }
    if (req->require_exact_pixels && (res->diff_pixels > 0U || res->diff_rows > 0U)) {
        snprintf(res->reason, sizeof res->reason, "diff %llu px / %llu rows (tol %u)",
                 (unsigned long long)res->diff_pixels, (unsigned long long)res->diff_rows, req->pixel_tol);
        return;
    }
    double px_frac = res->total_pixels > 0U ? (double)res->diff_pixels / (double)res->total_pixels : 1.0;
    double row_frac = res->total_rows > 0U ? (double)res->diff_rows / (double)res->total_rows : 1.0;
    if (px_frac > req->max_diff_px_frac + 1e-9 || row_frac > req->max_diff_row_frac + 1e-9) {
        snprintf(res->reason, sizeof res->reason, "diff %.2f%% px / %.1f%% rows (max %.2f%%/%.1f%%)", px_frac * 100.0,
                 row_frac * 100.0, req->max_diff_px_frac * 100.0, req->max_diff_row_frac * 100.0);
        return;
    }
    double seen_frac = res->shown_pixels > 0U ? (double)res->seen_pixels / (double)res->shown_pixels : 0.0;
    if (seen_frac + 1e-6 < req->min_seen_frac) {
        snprintf(res->reason, sizeof res->reason, "seen %.1f%% (min %.1f%%)", seen_frac * 100.0,
                 req->min_seen_frac * 100.0);
        return;
    }
    if (!ignore_rss && res->peak_rss_mb > req->max_peak_rss_mb) {
        snprintf(res->reason, sizeof res->reason, "peak memory %.1f MB (max %.1f MB)", res->peak_rss_mb,
                 req->max_peak_rss_mb);
        return;
    }
    res->passed = true;
}

static bool video_producer_cb(void *ctx, size_t idx, uint8_t *rgb24) {
    return sc_scene_render_video_input((sc_scene *)ctx, idx, rgb24);
}

static const sc_page_ops DEFAULT_OPS = {
    .open = rot_page_open,
    .close = rot_page_close,
    .add = rot_page_add,
    .statistics = rot_page_statistics,
    .finish = rot_page_finish,
    .parts = rot_page_parts,
};

static bool feed_frames(sc_scene *sc, const sc_spec *sp, const sc_page_ops *ops, rot_page *page, sc_video_pipe *vpipe,
                        uint8_t *frame_buf, size_t stride, step_tracker *tracker, sc_result *res) {
    size_t nframes = sc_scene_frame_count(sc);
    double sum_add_ms = 0.0;
    for (size_t i = 0; i < nframes; ++i) {
        double tg0 = now_ms();
        if (vpipe != NULL) {
            if (!sc_video_pipe_next(vpipe, frame_buf, stride)) {
                snprintf(res->reason, sizeof res->reason, "ffmpeg pipe ended early at frame %zu", i);
                return false;
            }
        } else {
            sc_scene_render_frame(sc, i, frame_buf, stride);
        }
        res->gen_ms += now_ms() - tg0;

        rot_frame rf = {
            .width = sp->view_w,
            .height = sp->view_h,
            .stride = stride,
            .pixels = frame_buf,
            .bgr = false,
        };
        rot_page_step step = {0};
        double ta0 = now_ms();
        rot_status st = ops->add(page, &rf, &step);
        double dt = now_ms() - ta0;
        sum_add_ms += dt;
        if (dt > res->worst_ms) {
            res->worst_ms = dt;
        }
        if (st != ROT_OK) {
            snprintf(res->reason, sizeof res->reason, "rot_page_add failed at frame %zu (%s)", i, rot_status_name(st));
            return false;
        }
        record_step(tracker, sp, i, sc_scene_step(sc, i), step);
    }
    res->avg_ms = nframes > 0U ? sum_add_ms / (double)nframes : 0.0;
    return true;
}

static void finish_and_score(const sc_scene *sc, const sc_spec *spec, const sc_page_ops *ops, rot_page *page,
                             const step_tracker *tracker, const sc_run_opts *opts, sc_result *res) {
    rot_row_source src = {0};
    rot_status fst = ops->finish(page, true, 1.0, &src);
    if (fst != ROT_OK) {
        snprintf(res->reason, sizeof res->reason, "rot_page_finish failed (%s)", rot_status_name(fst));
        return;
    }
    size_t part_count = 0;
    const rot_page_part *parts = ops->parts(page, &part_count);
    res->parts = (uint32_t)part_count;
    res->breaks = part_count > 0U ? (uint32_t)(part_count - 1U) : 0U;
    res->max_place_err_px = tracker->max_err;
    res->mean_place_err_px = tracker->followed > 0U ? tracker->sum_err / (double)tracker->followed : 0.0;
    res->false_joins = tracker->false_joins;
    if (res->parts < spec->req.expected_parts && res->false_joins == 0U) {
        res->false_joins = spec->req.expected_parts - res->parts;
    }
    res->lost_frames = tracker->lost;

    sc_part_align aligns[MAX_TRACKED_PARTS];
    size_t cap_parts = part_count < MAX_TRACKED_PARTS ? part_count : MAX_TRACKED_PARTS;
    resolve_part_aligns(tracker, cap_parts, aligns);
    shown_info shown = {0};
    if (!build_shown_info(sc, &shown)) {
        snprintf(res->reason, sizeof res->reason, "out of memory building shown mask");
        return;
    }
    res->shown_pixels = shown.shown_pixels;
    verify_pixels(sc, &src, parts, cap_parts, aligns, &shown, res);
    res->peak_rss_mb = sc_peak_rss_mb();
    evaluate_requirements(res, opts != NULL && opts->ignore_rss_limit);
    if (!res->passed && !res->skipped && opts != NULL && opts->pictures_dir != NULL) {
        sc_write_diff_pngs(opts->pictures_dir, sc, &src, parts, cap_parts, aligns, spec->req.pixel_tol);
    }
    free(shown.mask_2d);
}

sc_result sc_run_scene(const sc_spec *spec, const sc_run_opts *opts) {
    sc_result res = {.spec = spec};
    if (spec == NULL) {
        snprintf(res.reason, sizeof res.reason, "null scene spec");
        return res;
    }
    if (spec->req.uses_ffmpeg && !sc_ffmpeg_available()) {
        res.skipped = true;
        snprintf(res.reason, sizeof res.reason, "ffmpeg not found in PATH");
        return res;
    }
    const sc_page_ops *ops = (opts != NULL && opts->ops != NULL) ? opts->ops : &DEFAULT_OPS;
    sc_scene *sc = NULL;
    double t_open = now_ms();
    if (!sc_scene_open(spec, &sc)) {
        snprintf(res.reason, sizeof res.reason, "failed to open scene");
        return res;
    }
    res.gen_ms += now_ms() - t_open;

    size_t nframes = sc_scene_frame_count(sc);
    res.frames = (uint32_t)nframes;
    size_t stride = (size_t)spec->view_w * 4U;
    uint8_t *frame_buf = malloc(stride * spec->view_h);
    rot_page *page = NULL;
    sc_video_pipe *vpipe = NULL;
    rot_page_config pcfg = {.memory_bytes = 0, .spill_dir = opts != NULL ? opts->spill_dir : NULL};

    if (frame_buf == NULL || ops->open(&pcfg, &page) != ROT_OK) {
        snprintf(res.reason, sizeof res.reason, "failed to allocate frame or open page");
        goto cleanup;
    }
    if (spec->req.uses_ffmpeg &&
        !sc_video_pipe_open(spec->view_w, spec->view_h, spec->crf, nframes, video_producer_cb, sc, &vpipe)) {
        snprintf(res.reason, sizeof res.reason, "failed to open ffmpeg video pipe");
        goto cleanup;
    }

    step_tracker tracker = {0};
    if (!feed_frames(sc, spec, ops, page, vpipe, frame_buf, stride, &tracker, &res)) {
        goto cleanup;
    }
    free(frame_buf);
    frame_buf = NULL;
    if (vpipe != NULL) {
        bool v_ok = sc_video_pipe_close(vpipe);
        vpipe = NULL;
        if (!v_ok) {
            snprintf(res.reason, sizeof res.reason, "ffmpeg process failed");
            goto cleanup;
        }
    }
    finish_and_score(sc, spec, ops, page, &tracker, opts, &res);

cleanup:
    if (vpipe != NULL) {
        sc_video_pipe_close(vpipe);
    }
    free(frame_buf);
    if (page != NULL) {
        ops->close(page);
    }
    sc_scene_close(sc);
    if (res.peak_rss_mb == 0.0) {
        res.peak_rss_mb = sc_peak_rss_mb();
    }
    return res;
}

bool sc_bench_generator(const sc_spec *spec, size_t *out_frames, double *out_gen_ms, bool *out_skipped) {
    *out_frames = 0;
    *out_gen_ms = 0.0;
    *out_skipped = false;
    if (spec->req.uses_ffmpeg && !sc_ffmpeg_available()) {
        *out_skipped = true;
        return true;
    }
    double t0 = now_ms();
    sc_scene *sc = NULL;
    if (!sc_scene_open(spec, &sc)) {
        return false;
    }
    size_t n = sc_scene_frame_count(sc);
    size_t stride = (size_t)spec->view_w * 4U;
    uint8_t *buf = malloc(stride * spec->view_h);
    if (buf == NULL) {
        sc_scene_close(sc);
        return false;
    }
    bool ok = true;
    if (spec->req.uses_ffmpeg) {
        sc_video_pipe *vp = NULL;
        ok = sc_video_pipe_open(spec->view_w, spec->view_h, spec->crf, n, video_producer_cb, sc, &vp);
        for (size_t i = 0; ok && i < n; ++i) {
            ok = sc_video_pipe_next(vp, buf, stride);
        }
        if (vp != NULL) {
            ok = sc_video_pipe_close(vp) && ok;
        }
    } else {
        for (size_t i = 0; i < n; ++i) {
            sc_scene_render_frame(sc, i, buf, stride);
        }
    }
    free(buf);
    sc_scene_close(sc);
    *out_frames = n;
    *out_gen_ms = now_ms() - t0;
    return ok;
}

void sc_format_result_line(const sc_result *res, char *buf, size_t cap) {
    const char *tag = res->skipped ? "SKIP" : (res->passed ? "PASS" : "FAIL");
    if (res->skipped) {
        snprintf(buf, cap, "%-4s %-22s %s", tag, res->spec->name, res->reason);
        return;
    }
    double seen_pct = res->shown_pixels > 0U ? (double)res->seen_pixels * 100.0 / (double)res->shown_pixels : 0.0;
    snprintf(buf, cap,
             "%-4s %-22s p=%u/%u b=%u/%u err=%.2fpx diff=%llur/%llupx seen=%.1f%% fj=%u lost=%u %.2f/%.2fms %.1fMB%s%s",
             tag, res->spec->name, res->parts, res->spec->req.expected_parts, res->breaks,
             res->spec->req.expected_breaks, res->max_place_err_px, (unsigned long long)res->diff_rows,
             (unsigned long long)res->diff_pixels, seen_pct, res->false_joins, res->lost_frames, res->avg_ms,
             res->worst_ms, res->peak_rss_mb, res->reason[0] != '\0' ? " [" : "", res->reason);
    if (res->reason[0] != '\0') {
        size_t len = strlen(buf);
        if (len + 2U < cap) {
            buf[len] = ']';
            buf[len + 1U] = '\0';
        }
    }
}
