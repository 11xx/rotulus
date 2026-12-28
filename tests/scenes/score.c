#define _POSIX_C_SOURCE 200809L

#include "score.h"
#include "video_pipe.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>

enum {
    MAX_TRACKED_PARTS = 128,
    VERIFY_BAND_ROWS = 128,
    MAX_COUNTED_PIXELS = 16 * 1024 * 1024,
};

/* The engine accepts no match on less than a sixteenth of the view. */
static const double MIN_JOIN_OVERLAP_PCT = 100.0 / 16.0;

typedef struct part_track {
    bool active;
    bool absorbed;
    uint32_t part_id;
    uint32_t doc_index;
    uint32_t truth_group;
    double origin_x;
    double origin_y;
    double doc_min_x;
    double doc_min_y;
    double doc_max_x;
    double doc_max_y;
    int32_t min_x;
    int32_t min_y;
    int32_t max_x;
    int32_t max_y;
    size_t first_frame;
    size_t last_frame;
} part_track;

typedef struct step_tracker {
    part_track parts[MAX_TRACKED_PARTS];
    part_track **placed;
    size_t count;
    bool has_prev;
    uint32_t prev_part;
    double prev_tx;
    double prev_ty;
    uint32_t prev_group;
    uint32_t prev_doc;
    double max_err;
    uint32_t lost;
    uint32_t false_joins;
    uint32_t good_joins;
    sc_first_wrong first_wrong;
} step_tracker;

static double now_ms(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static bool is_2d_doc(const sc_spec *sp) {
    return sp->doc_kind == SC_DOC_MAP || sp->doc_kind == SC_DOC_CALENDAR_GRID;
}

static bool is_horizontal_doc(const sc_spec *sp) {
    return sp->path_kind == SC_PATH_SIDEWAYS || (!is_2d_doc(sp) && sp->doc_w > sp->view_w && sp->doc_h == sp->view_h);
}

static const char *event_name(rot_page_event ev) {
    switch (ev) {
    case ROT_PAGE_SAME:
        return "same";
    case ROT_PAGE_FOLLOWED:
        return "followed";
    case ROT_PAGE_LOST:
        return "lost";
    case ROT_PAGE_BROKEN:
        return "broken";
    case ROT_PAGE_JOINED:
        return "joined";
    }
    return "unknown";
}

int sc_wait_child(pid_t pid) {
    int st = 0;
    pid_t got = 0;
    do {
        got = waitpid(pid, &st, 0);
    } while (got < 0 && errno == EINTR);
    return got == pid && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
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

/* Computes percentage of frame idx overlapping any earlier frame on the same document. */
static double compute_prev_overlap_pct(const sc_scene *sc, size_t idx, const step_tracker *tr, const part_track *pt) {
    if (idx == 0U) {
        return 0.0;
    }
    const sc_spec *sp = sc_scene_spec(sc);
    sc_step_truth cur = sc_scene_step(sc, idx);
    /* Diagnostics can sample. Join credit requires counting every overlapping pixel. */
    uint32_t step = tr != NULL ? 1U : (sp->view_w > 640U || sp->view_h > 640U) ? 8U : 4U;
    uint64_t hit = 0;
    uint64_t tot = 0;
    size_t start = idx > 128U ? idx - 128U : 0U;
    for (uint32_t py = 0; py < sp->view_h; py += step) {
        double gy = cur.y + (double)py;
        for (uint32_t px = 0; px < sp->view_w; px += step) {
            double gx = cur.x + (double)px;
            tot += 1U;
            for (size_t j = idx; j-- > start;) {
                if (tr != NULL && tr->placed[j] != pt) {
                    continue;
                }
                sc_step_truth prev = sc_scene_step(sc, j);
                if (prev.doc_index == cur.doc_index && gx >= prev.x && gx < prev.x + (double)sp->view_w &&
                    gy >= prev.y && gy < prev.y + (double)sp->view_h) {
                    hit += 1U;
                    break;
                }
            }
        }
    }
    return tot > 0U ? (double)hit * 100.0 / (double)tot : 0.0;
}

static void note_first_wrong(step_tracker *tr, const sc_scene *sc, size_t idx, double exp_x, double exp_y,
                             rot_page_step step, const char *why) {
    if (tr->first_wrong.valid) {
        return;
    }
    tr->first_wrong = (sc_first_wrong){
        .valid = true,
        .frame = (uint32_t)idx,
        .expected_x = exp_x,
        .expected_y = exp_y,
        .reported_x = step.x,
        .reported_y = step.y,
        .reported_part = step.part,
        .event = step.event,
        .overlap_prev_pct = compute_prev_overlap_pct(sc, idx, NULL, NULL),
        .why = why,
    };
}

static part_track *find_track(step_tracker *tr, uint32_t part_id) {
    for (size_t i = 0; i < tr->count; ++i) {
        if (tr->parts[i].active && tr->parts[i].part_id == part_id) {
            return &tr->parts[i];
        }
    }
    return NULL;
}

static bool has_group_track(const step_tracker *tr, uint32_t doc_idx, uint32_t group) {
    for (size_t i = 0; i < tr->count; ++i) {
        if (tr->parts[i].active && !tr->parts[i].absorbed && tr->parts[i].doc_index == doc_idx &&
            tr->parts[i].truth_group == group) {
            return true;
        }
    }
    return false;
}

static void expand_track_bounds(part_track *pt, const sc_spec *sp, sc_step_truth st, rot_page_step step) {
    double dx1 = st.x + (double)sp->view_w;
    double dy1 = st.y + (double)sp->view_h;
    if (st.x < pt->doc_min_x) {
        pt->doc_min_x = st.x;
    }
    if (st.y < pt->doc_min_y) {
        pt->doc_min_y = st.y;
    }
    if (dx1 > pt->doc_max_x) {
        pt->doc_max_x = dx1;
    }
    if (dy1 > pt->doc_max_y) {
        pt->doc_max_y = dy1;
    }
    int32_t lx1 = step.x + (int32_t)sp->view_w;
    int32_t ly1 = step.y + (int32_t)sp->view_h;
    if (step.x < pt->min_x) {
        pt->min_x = step.x;
    }
    if (step.y < pt->min_y) {
        pt->min_y = step.y;
    }
    if (lx1 > pt->max_x) {
        pt->max_x = lx1;
    }
    if (ly1 > pt->max_y) {
        pt->max_y = ly1;
    }
}

static void absorb_track(step_tracker *tr, part_track *keep, part_track *drop, size_t idx) {
    for (size_t i = 0; i < idx; ++i) {
        if (tr->placed[i] == drop) {
            tr->placed[i] = keep;
        }
    }
    drop->absorbed = true;
    if (keep == NULL) {
        return;
    }
    if (drop->doc_min_x < keep->doc_min_x) {
        keep->doc_min_x = drop->doc_min_x;
    }
    if (drop->doc_min_y < keep->doc_min_y) {
        keep->doc_min_y = drop->doc_min_y;
    }
    if (drop->doc_max_x > keep->doc_max_x) {
        keep->doc_max_x = drop->doc_max_x;
    }
    if (drop->doc_max_y > keep->doc_max_y) {
        keep->doc_max_y = drop->doc_max_y;
    }
    int32_t dx = (int32_t)llround(drop->origin_x - keep->origin_x);
    int32_t dy = (int32_t)llround(drop->origin_y - keep->origin_y);
    if (drop->min_x + dx < keep->min_x) {
        keep->min_x = drop->min_x + dx;
    }
    if (drop->min_y + dy < keep->min_y) {
        keep->min_y = drop->min_y + dy;
    }
    if (drop->max_x + dx > keep->max_x) {
        keep->max_x = drop->max_x + dx;
    }
    if (drop->max_y + dy > keep->max_y) {
        keep->max_y = drop->max_y + dy;
    }
}

static part_track *open_track(step_tracker *tr, const sc_spec *sp, uint32_t part_id, sc_step_truth st,
                              rot_page_step step, size_t frame) {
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
        .doc_min_x = st.x,
        .doc_min_y = st.y,
        .doc_max_x = st.x + (double)sp->view_w,
        .doc_max_y = st.y + (double)sp->view_h,
        .min_x = step.x,
        .min_y = step.y,
        .max_x = step.x + (int32_t)sp->view_w,
        .max_y = step.y + (int32_t)sp->view_h,
        .first_frame = frame,
        .last_frame = frame,
    };
    return pt;
}

static void update_prev_state(step_tracker *tr, sc_step_truth st, uint32_t part_id) {
    tr->has_prev = true;
    tr->prev_part = part_id;
    tr->prev_tx = st.x;
    tr->prev_ty = st.y;
    tr->prev_group = st.truth_group;
    tr->prev_doc = st.doc_index;
}

static bool frame_overlaps_track(const sc_spec *sp, sc_step_truth st, const part_track *pt) {
    if (pt->doc_index != st.doc_index) {
        return false;
    }
    double fx1 = st.x + (double)sp->view_w;
    double fy1 = st.y + (double)sp->view_h;
    return st.x < pt->doc_max_x && fx1 > pt->doc_min_x && st.y < pt->doc_max_y && fy1 > pt->doc_min_y;
}

static void record_join_absorptions(step_tracker *tr, const sc_scene *sc, size_t idx, sc_step_truth st,
                                    rot_page_step step, part_track *keep) {
    const sc_spec *sp = sc_scene_spec(sc);
    if (tr->has_prev && tr->prev_part > step.part) {
        part_track *old = find_track(tr, tr->prev_part);
        if (old != NULL && !old->absorbed) {
            absorb_track(tr, keep, old, idx);
            if (old->truth_group != st.truth_group || old->doc_index != st.doc_index) {
                tr->false_joins += 1U;
                note_first_wrong(tr, sc, idx, st.x, st.y, step, "false-join");
            }
        }
    }
    for (size_t i = 0; i < tr->count; ++i) {
        part_track *other = &tr->parts[i];
        if (!other->active || other->absorbed || other->part_id <= step.part) {
            continue;
        }
        if (frame_overlaps_track(sp, st, other)) {
            absorb_track(tr, keep, other, idx);
            if (other->truth_group != st.truth_group || other->doc_index != st.doc_index) {
                tr->false_joins += 1U;
                note_first_wrong(tr, sc, idx, st.x, st.y, step, "false-join");
            }
        }
    }
}

static void record_placed_step(step_tracker *tr, const sc_scene *sc, size_t idx, sc_step_truth st, rot_page_step step) {
    const sc_spec *sp = sc_scene_spec(sc);
    double fj_thresh = sp->req.require_exact_pixels ? 4.0 : 12.0;
    part_track *pt = find_track(tr, step.part);
    if (pt == NULL) {
        pt = open_track(tr, sp, step.part, st, step, idx);
    } else {
        pt->absorbed = false;
        double exp_x = st.x - pt->origin_x;
        double exp_y = st.y - pt->origin_y;
        double err = hypot((double)step.x - exp_x, (double)step.y - exp_y);
        /* A short overlap does not demand a join, but one placed right on shared content is no mistake. */
        bool good_join = st.doc_index == pt->doc_index && st.truth_group != pt->truth_group &&
                         err <= sp->req.max_place_err_px + 1e-9 &&
                         compute_prev_overlap_pct(sc, idx, tr, pt) >= MIN_JOIN_OVERLAP_PCT;
        if (good_join) {
            pt->truth_group = st.truth_group;
            bool revisit = false;
            for (size_t i = 0; i < idx; ++i) {
                if (tr->placed[i] == pt && sc_scene_step(sc, i).truth_group == st.truth_group) {
                    revisit = true;
                    break;
                }
            }
            if (!revisit) {
                tr->good_joins += 1U;
            }
        } else if (st.truth_group != pt->truth_group || st.doc_index != pt->doc_index) {
            tr->false_joins += 1U;
            note_first_wrong(tr, sc, idx, st.x, st.y, step, "false-join");
        }
        if (err > tr->max_err) {
            tr->max_err = err;
        }
        if (err >= fj_thresh) {
            tr->false_joins += 1U;
            note_first_wrong(tr, sc, idx, exp_x, exp_y, step, "false-join");
        } else if (err > sp->req.max_place_err_px + 1e-9) {
            note_first_wrong(tr, sc, idx, exp_x, exp_y, step, "place-err");
        }
        expand_track_bounds(pt, sp, st, step);
        pt->last_frame = idx;
    }
    if (step.event == ROT_PAGE_JOINED) {
        record_join_absorptions(tr, sc, idx, st, step, pt);
    }
    update_prev_state(tr, st, step.part);
}

static void record_step(step_tracker *tr, const sc_scene *sc, size_t idx, sc_step_truth st, rot_page_step step) {
    const sc_spec *sp = sc_scene_spec(sc);
    double fj_thresh = sp->req.require_exact_pixels ? 4.0 : 12.0;
    part_track *prev_pt = tr->has_prev ? find_track(tr, tr->prev_part) : NULL;
    double rel_x = prev_pt != NULL ? (st.x - prev_pt->origin_x) : st.x;
    double rel_y = prev_pt != NULL ? (st.y - prev_pt->origin_y) : st.y;

    switch (step.event) {
    case ROT_PAGE_LOST:
        tr->lost += 1U;
        if (tr->lost > sp->req.max_lost_frames) {
            note_first_wrong(tr, sc, idx, rel_x, rel_y, step, "lost");
        }
        return;
    case ROT_PAGE_SAME:
        if (!tr->has_prev) {
            open_track(tr, sp, step.part, st, step, idx);
        } else if (!st.blank_view) {
            if (st.truth_group != tr->prev_group || st.doc_index != tr->prev_doc) {
                tr->false_joins += 1U;
                note_first_wrong(tr, sc, idx, st.x, st.y, step, "false-join");
            }
            double err = hypot(st.x - tr->prev_tx, st.y - tr->prev_ty);
            if (err > tr->max_err) {
                tr->max_err = err;
            }
            if (err >= fj_thresh) {
                tr->false_joins += 1U;
                note_first_wrong(tr, sc, idx, rel_x, rel_y, step, "false-join");
            } else if (err > sp->req.max_place_err_px + 1e-9) {
                note_first_wrong(tr, sc, idx, rel_x, rel_y, step, "place-err");
            }
        }
        update_prev_state(tr, st, step.part);
        return;
    case ROT_PAGE_BROKEN:
        if (sp->req.expected_breaks == 0U && sp->req.max_parts <= 1U &&
            has_group_track(tr, st.doc_index, st.truth_group)) {
            note_first_wrong(tr, sc, idx, rel_x, rel_y, step, "unexpected-break");
        }
        open_track(tr, sp, step.part, st, step, idx);
        update_prev_state(tr, st, step.part);
        return;
    case ROT_PAGE_FOLLOWED:
    case ROT_PAGE_JOINED:
        record_placed_step(tr, sc, idx, st, step);
        return;
    }
}

typedef struct span_1d {
    int32_t lo;
    int32_t hi;
} span_1d;

typedef struct shown_info {
    uint64_t shown_pixels;
    bool is_2d;
    bool horiz;
    uint32_t cross_len;
    uint32_t mask_w;
    uint32_t mask_h;
    uint8_t *mask_2d; /* non-NULL only for 2D scenes (1 bit per pixel) */
    uint8_t *counted[2]; /* deduplicates seen_pixels across overlapping parts */
    span_1d *spans[2];
    size_t span_counts[2];
} shown_info;

static void shown_info_free(shown_info *si) {
    free(si->mask_2d);
    free(si->counted[0]);
    free(si->counted[1]);
    free(si->spans[0]);
    free(si->spans[1]);
    *si = (shown_info){0};
}

static bool build_shown_2d(const sc_scene *sc, shown_info *out) {
    const sc_spec *sp = sc_scene_spec(sc);
    size_t n = sc_scene_frame_count(sc);
    size_t bits = (size_t)sp->doc_w * sp->doc_h;
    size_t bytes = (bits + 7U) / 8U;
    uint8_t *mask = calloc(bytes, 1U);
    uint8_t *counted = calloc(bytes, 1U);
    if (mask == NULL || counted == NULL) {
        free(mask);
        free(counted);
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
    out->is_2d = true;
    out->shown_pixels = count;
    out->mask_2d = mask;
    out->counted[0] = counted;
    out->mask_w = sp->doc_w;
    out->mask_h = sp->doc_h;
    return true;
}

static int cmp_span(const void *a, const void *b) {
    const span_1d *sa = a;
    const span_1d *sb = b;
    return (sa->lo > sb->lo) - (sa->lo < sb->lo);
}

static uint64_t merge_1d_spans(span_1d *spans, size_t count, size_t *out_merged) {
    if (count == 0U) {
        *out_merged = 0U;
        return 0U;
    }
    qsort(spans, count, sizeof *spans, cmp_span);
    size_t w = 0U;
    uint64_t total = 0U;
    int32_t cur_lo = spans[0].lo;
    int32_t cur_hi = spans[0].hi;
    for (size_t i = 1U; i < count; ++i) {
        if (spans[i].lo <= cur_hi) {
            if (spans[i].hi > cur_hi) {
                cur_hi = spans[i].hi;
            }
        } else {
            spans[w++] = (span_1d){.lo = cur_lo, .hi = cur_hi};
            total += (uint64_t)(cur_hi - cur_lo);
            cur_lo = spans[i].lo;
            cur_hi = spans[i].hi;
        }
    }
    spans[w++] = (span_1d){.lo = cur_lo, .hi = cur_hi};
    *out_merged = w;
    return total + (uint64_t)(cur_hi - cur_lo);
}

static bool build_shown_info(const sc_scene *sc, size_t part_count, shown_info *out) {
    *out = (shown_info){0};
    const sc_spec *sp = sc_scene_spec(sc);
    if (is_2d_doc(sp)) {
        return build_shown_2d(sc, out);
    }
    size_t n = sc_scene_frame_count(sc);
    bool horiz = is_horizontal_doc(sp);
    out->horiz = horiz;
    out->cross_len = horiz ? sp->view_h : sp->view_w;
    out->mask_w = sp->doc_w;
    out->mask_h = sp->doc_h;
    uint64_t doc_pixels = (uint64_t)sp->doc_w * sp->doc_h;
    bool need_dedup = (part_count > 1U && doc_pixels > 0U && doc_pixels <= (uint64_t)MAX_COUNTED_PIXELS);
    for (uint32_t d = 0; d < 2U; ++d) {
        span_1d *spans = malloc((n > 0U ? n : 1U) * sizeof *spans);
        if (spans == NULL) {
            shown_info_free(out);
            return false;
        }
        size_t scount = 0;
        for (size_t i = 0; i < n; ++i) {
            sc_step_truth st = sc_scene_step(sc, i);
            if (st.doc_index != d) {
                continue;
            }
            int32_t p0 = horiz ? (int32_t)floor(st.x + 0.5) : (int32_t)floor(st.y + 0.5);
            int32_t len = (int32_t)(horiz ? sp->view_w : sp->view_h);
            spans[scount++] = (span_1d){.lo = p0, .hi = p0 + len};
        }
        size_t merged = 0U;
        uint64_t extent = merge_1d_spans(spans, scount, &merged);
        out->spans[d] = spans;
        out->span_counts[d] = merged;
        out->shown_pixels += extent * out->cross_len;
        if (need_dedup && merged > 0U) {
            out->counted[d] = calloc(((size_t)doc_pixels + 7U) / 8U, 1U);
            if (out->counted[d] == NULL) {
                shown_info_free(out);
                return false;
            }
        }
    }
    return true;
}

static bool mask_is_shown(const shown_info *si, uint32_t doc_idx, int32_t gx, int32_t gy) {
    if (si->is_2d) {
        if (gx < 0 || gy < 0 || gx >= (int32_t)si->mask_w || gy >= (int32_t)si->mask_h) {
            return false;
        }
        size_t bit = (size_t)gy * si->mask_w + (size_t)gx;
        return (si->mask_2d[bit >> 3] & (1U << (bit & 7U))) != 0U;
    }
    if (doc_idx >= 2U) {
        return false;
    }
    int32_t cross = si->horiz ? gy : gx;
    int32_t along = si->horiz ? gx : gy;
    if (cross < 0 || cross >= (int32_t)si->cross_len) {
        return false;
    }
    for (size_t i = 0; i < si->span_counts[doc_idx]; ++i) {
        if (along >= si->spans[doc_idx][i].lo && along < si->spans[doc_idx][i].hi) {
            return true;
        }
    }
    return false;
}

static bool mark_counted_once(shown_info *si, uint32_t doc_idx, int32_t gx, int32_t gy) {
    uint32_t slot = si->is_2d ? 0U : doc_idx;
    if (slot >= 2U || si->counted[slot] == NULL) {
        return true;
    }
    if (gx < 0 || gy < 0 || gx >= (int32_t)si->mask_w || gy >= (int32_t)si->mask_h) {
        return false;
    }
    size_t bit = (size_t)gy * si->mask_w + (size_t)gx;
    uint8_t flag = (uint8_t)(1U << (bit & 7U));
    if ((si->counted[slot][bit >> 3] & flag) != 0U) {
        return false;
    }
    si->counted[slot][bit >> 3] |= flag;
    return true;
}

static sc_part_align track_to_align(const part_track *pt) {
    return (sc_part_align){
        .part_id = pt->part_id,
        .doc_index = pt->doc_index,
        .origin_x = (int32_t)floor(pt->origin_x + 0.5),
        .origin_y = (int32_t)floor(pt->origin_y + 0.5),
    };
}

static bool bounds_match_track(rot_box b, const part_track *pt) {
    return abs(b.x0 - pt->min_x) <= 2 && abs(b.y0 - pt->min_y) <= 2 && abs(b.x1 - pt->max_x) <= 2 &&
           abs(b.y1 - pt->max_y) <= 2;
}

static void resolve_part_aligns(const step_tracker *tr, const rot_page_part *parts, size_t part_count,
                                sc_part_align *aligns) {
    size_t alive_idx[MAX_TRACKED_PARTS];
    size_t alive_n = 0U;
    for (size_t i = 0; i < tr->count && alive_n < MAX_TRACKED_PARTS; ++i) {
        if (tr->parts[i].active && !tr->parts[i].absorbed) {
            alive_idx[alive_n++] = i;
        }
    }
    for (size_t i = 1U; i < alive_n; ++i) {
        size_t key = alive_idx[i];
        size_t j = i;
        while (j > 0U && tr->parts[alive_idx[j - 1U]].part_id > tr->parts[key].part_id) {
            alive_idx[j] = alive_idx[j - 1U];
            j -= 1U;
        }
        alive_idx[j] = key;
    }
    if (alive_n == part_count) {
        for (size_t k = 0; k < part_count; ++k) {
            aligns[k] = track_to_align(&tr->parts[alive_idx[k]]);
        }
        return;
    }
    if (part_count == 1U && tr->has_prev) {
        for (size_t i = 0; i < tr->count; ++i) {
            if (tr->parts[i].active && tr->parts[i].part_id == tr->prev_part) {
                aligns[0] = track_to_align(&tr->parts[i]);
                return;
            }
        }
    }
    size_t cursor = 0U;
    for (size_t k = 0; k < part_count; ++k) {
        size_t picked = alive_n;
        for (size_t j = cursor; j < alive_n; ++j) {
            if (parts != NULL && bounds_match_track(parts[k].bounds, &tr->parts[alive_idx[j]])) {
                picked = j;
                break;
            }
        }
        if (picked < alive_n) {
            aligns[k] = track_to_align(&tr->parts[alive_idx[picked]]);
            cursor = picked + 1U;
        } else if (cursor < alive_n) {
            aligns[k] = track_to_align(&tr->parts[alive_idx[cursor++]]);
        } else {
            aligns[k] = (sc_part_align){0};
        }
    }
}

/* How many pixels at the edge of a frame an inexact placement leaves in doubt. */
static int32_t doubtful_edge(const sc_spec *sp) {
    return sp->req.require_exact_pixels ? 0 : 1 + (int32_t)ceil(sp->req.max_place_err_px);
}

/* Where frame lies in the part's own coordinates, less its doubtful edge. */
static bool frame_box_on_part(const sc_scene *sc, const step_tracker *tr, size_t frame, const sc_part_align *align,
                              rot_box *out) {
    const sc_spec *sp = sc_scene_spec(sc);
    const part_track *pt = tr->placed[frame];
    sc_step_truth st = sc_scene_step(sc, frame);
    if (pt == NULL || pt->part_id != align->part_id || st.doc_index != align->doc_index || st.blank_view) {
        return false;
    }
    int32_t slack = doubtful_edge(sp);
    int32_t x = (int32_t)floor(st.x + 0.5) - align->origin_x;
    int32_t y = (int32_t)floor(st.y + 0.5) - align->origin_y;
    *out = (rot_box){x + slack, y + slack, x + (int32_t)sp->view_w - slack, y + (int32_t)sp->view_h - slack};
    return true;
}

typedef struct part_check {
    const sc_scene *sc;
    const step_tracker *tracker;
    const sc_part_align *align;
    rot_box bounds;
    shown_info *shown;
    uint8_t *covered; /* the pixels of one row that some frame placed on this part has shown */
} part_check;

/* Whether the view only ever moves up and down, or only sideways. Its parts then have no corner that nothing showed. */
static bool moves_one_way(const sc_scene *sc) {
    bool same_x = true;
    bool same_y = true;
    sc_step_truth first = sc_scene_step(sc, 0);
    for (size_t i = 1; i < sc_scene_frame_count(sc); ++i) {
        sc_step_truth st = sc_scene_step(sc, i);
        same_x = same_x && fabs(st.x - first.x) < 1e-9;
        same_y = same_y && fabs(st.y - first.y) < 1e-9;
    }
    return same_x || same_y;
}

static void find_covered_pixels(const part_check *pc, int32_t y) {
    size_t width = (size_t)(pc->bounds.x1 - pc->bounds.x0);
    if (sc_scene_spec(pc->sc)->req.require_exact_pixels && moves_one_way(pc->sc)) {
        memset(pc->covered, 1, width);
        return;
    }
    memset(pc->covered, 0, width);
    for (size_t i = 0; i < sc_scene_frame_count(pc->sc); ++i) {
        rot_box fb = {0};
        if (!frame_box_on_part(pc->sc, pc->tracker, i, pc->align, &fb) || y < fb.y0 || y >= fb.y1) {
            continue;
        }
        int32_t x0 = fb.x0 > pc->bounds.x0 ? fb.x0 : pc->bounds.x0;
        int32_t x1 = fb.x1 < pc->bounds.x1 ? fb.x1 : pc->bounds.x1;
        if (x0 < x1) {
            memset(pc->covered + (x0 - pc->bounds.x0), 1, (size_t)(x1 - x0));
        }
    }
}

static int max_channel_diff(const uint8_t a[4], const uint8_t b[4]) {
    int m = 0;
    for (int ch = 0; ch < 3; ++ch) {
        int d = abs((int)a[ch] - (int)b[ch]);
        m = d > m ? d : m;
    }
    return m;
}

/* Compares one row of a part, y rows below the origin of its coordinates. */
static void compare_row(const part_check *pc, int32_t y, const uint8_t *got, const uint8_t *truth, sc_result *res) {
    const sc_requirement *req = &sc_scene_spec(pc->sc)->req;
    uint8_t tol = req->pixel_tol;
    uint32_t doc_idx = pc->align->doc_index;
    int32_t gy = y + pc->align->origin_y;
    uint32_t pw = (uint32_t)(pc->bounds.x1 - pc->bounds.x0);
    uint64_t row_diff_px = 0;
    uint64_t row_err_sum = 0;
    uint64_t row_seen = 0;
    bool covered_known = false;
    for (uint32_t c = 0; c < pw; ++c) {
        const uint8_t *gp = got + (size_t)c * 4U;
        const uint8_t *tp = truth + (size_t)c * 4U;
        int32_t gx = pc->bounds.x0 + (int32_t)c + pc->align->origin_x;
        if (gp[3] == 0U) {
            if (!covered_known) {
                find_covered_pixels(pc, y);
                covered_known = true;
            }
            if (pc->covered[c] == 0U) {
                continue;
            }
        }
        res->total_pixels += 1U;
        row_seen += 1U;
        if (gp[3] != 255U) {
            row_diff_px += 1U;
            row_err_sum += 255U;
            continue;
        }
        bool shown_ok = mask_is_shown(pc->shown, doc_idx, gx, gy);
        if (shown_ok && mark_counted_once(pc->shown, doc_idx, gx, gy)) {
            res->seen_pixels += 1U;
        }
        int m = max_channel_diff(gp, tp);
        bool direct_ok = (m <= (int)tol);
        bool px_ok = shown_ok && (direct_ok || sc_scene_pixel_matches(pc->sc, doc_idx, gx, gy, gp, tp, tol));
        if (direct_ok || !px_ok) {
            row_err_sum += (uint64_t)m;
        }
        row_diff_px += px_ok ? 0U : 1U;
    }
    res->diff_pixels += row_diff_px;
    res->total_rows += 1U;
    if (req->require_exact_pixels ? row_diff_px > 0U
                                  : (row_seen > 0U && row_err_sum > row_seen * (uint64_t)(tol / 2U))) {
        res->diff_rows += 1U;
    }
}

/* Parts follow one another without a gap, each but the first below its bar, and nothing comes after the last. */
static bool verify_layout(const rot_row_source *src, const rot_page_part *parts, size_t part_count, sc_result *res) {
    uint64_t y = 0U;
    uint32_t width = 0U;
    for (size_t k = 0; k < part_count; ++k) {
        rot_box b = parts[k].bounds;
        uint32_t bar = k > 0U ? rot_mark_height(src->width, 1.0) : 0U;
        if (b.x1 <= b.x0 || b.y1 <= b.y0 || parts[k].mark_height != bar || (bar > 0U && parts[k].mark_y != y) ||
            parts[k].y_start != y + bar) {
            snprintf(res->reason, sizeof res->reason, "part %zu is out of place in the picture", k);
            return false;
        }
        y += bar + (uint32_t)(b.y1 - b.y0);
        width = (uint32_t)(b.x1 - b.x0) > width ? (uint32_t)(b.x1 - b.x0) : width;
    }
    if (src->width != width || src->height != y) {
        snprintf(res->reason, sizeof res->reason, "picture is %ux%u, its parts fill %ux%llu", src->width, src->height,
                 width, (unsigned long long)y);
        return false;
    }
    return true;
}

static bool verify_bar_pixels(const rot_row_source *src, const rot_page_part *parts, size_t part_count) {
    size_t stride = (size_t)src->width * 4U;
    size_t bytes = stride * rot_mark_height(src->width, 1.0);
    uint8_t *got = malloc(bytes);
    uint8_t *want = malloc(bytes);
    bool ok = got != NULL && want != NULL;
    uint32_t rows_above = 0U;
    for (size_t k = 1U; ok && k < part_count; ++k) {
        rows_above += (uint32_t)(parts[k - 1U].bounds.y1 - parts[k - 1U].bounds.y0);
        rot_mark mark = {
            .break_number = (uint32_t)k,
            .break_count = (uint32_t)(part_count - 1U),
            .lost_frames = parts[k].lost_before,
            .rows_above = rows_above,
        };
        ok = src->read(src->context, parts[k].mark_y, parts[k].mark_height, got, stride) == ROT_OK &&
             rot_mark_draw(&mark, src->width, 1.0, want, stride) == ROT_OK && memcmp(got, want, bytes) == 0;
    }
    free(got);
    free(want);
    return ok;
}

static bool verify_break_marks(const rot_row_source *src, const rot_page_part *parts, size_t part_count,
                               sc_result *res) {
    if (part_count <= 1U) {
        return true;
    }
    size_t found_count = part_count - 1U;
    bool ok = verify_bar_pixels(src, parts, part_count);
    if (ok && src->width >= 80U) {
        rot_mark_found *found = NULL;
        rot_status st = rot_marks_find(src, &found, &found_count);
        if (st != ROT_OK) {
            snprintf(res->reason, sizeof res->reason, "rot_marks_find failed (%s)", rot_status_name(st));
            return false;
        }
        ok = (found_count == part_count - 1U);
        for (size_t k = 1U; ok && k < part_count; ++k) {
            const rot_mark_found *mf = &found[k - 1U];
            ok = mf->rows.y0 == parts[k].mark_y && mf->rows.y1 == parts[k].mark_y + parts[k].mark_height &&
                 mf->mark.break_number == (uint32_t)k && mf->mark.break_count == (uint32_t)(part_count - 1U);
        }
        rot_marks_free(found);
    }
    if (!ok) {
        snprintf(res->reason, sizeof res->reason, "break marks invalid (found %zu, expected %zu)", found_count,
                 part_count - 1U);
    }
    return ok;
}

static uint32_t count_clipped_frames(const part_check *pc) {
    uint32_t clipped = 0U;
    for (size_t i = 0; i < sc_scene_frame_count(pc->sc); ++i) {
        rot_box fb = {0};
        if (frame_box_on_part(pc->sc, pc->tracker, i, pc->align, &fb) &&
            (fb.x0 < pc->bounds.x0 || fb.y0 < pc->bounds.y0 || fb.x1 > pc->bounds.x1 || fb.y1 > pc->bounds.y1)) {
            clipped += 1U;
        }
    }
    return clipped;
}

/* The edges of a part at which some pixel is set. Bounds that reach past the content leave one out. */
enum { EDGE_TOP = 1, EDGE_BOTTOM = 2, EDGE_LEFT = 4, EDGE_RIGHT = 8, EDGE_ALL = 15 };

static bool verify_part(const part_check *pc, const rot_row_source *src, uint32_t y_start, uint8_t *got_buf,
                        uint8_t *truth_buf, bool *io_unseen, sc_result *res) {
    size_t got_stride = (size_t)src->width * 4U;
    uint32_t pw = (uint32_t)(pc->bounds.x1 - pc->bounds.x0);
    uint32_t ph = (uint32_t)(pc->bounds.y1 - pc->bounds.y0);
    size_t t_stride = (size_t)pw * 4U;
    uint32_t inset = (uint32_t)doubtful_edge(sc_scene_spec(pc->sc));
    int edges = 0;
    res->clipped_frames += count_clipped_frames(pc);
    for (uint32_t ry = 0; ry < ph; ry += VERIFY_BAND_ROWS) {
        uint32_t bh = (ry + VERIFY_BAND_ROWS <= ph) ? VERIFY_BAND_ROWS : (ph - ry);
        if (src->read(src->context, y_start + ry, bh, got_buf, got_stride) != ROT_OK) {
            snprintf(res->reason, sizeof res->reason, "row source read failed at row %u", y_start + ry);
            return false;
        }
        sc_scene_truth_band(pc->sc, pc->align->doc_index, pc->bounds.x0 + pc->align->origin_x,
                            pc->bounds.y0 + pc->align->origin_y + (int32_t)ry, pw, bh, truth_buf, t_stride);
        for (uint32_t r = 0; r < bh; ++r) {
            const uint8_t *row = got_buf + (size_t)r * got_stride;
            compare_row(pc, pc->bounds.y0 + (int32_t)(ry + r), row, truth_buf + (size_t)r * t_stride, res);
            for (uint32_t c = 0; c < src->width; ++c) {
                bool set = row[(size_t)c * 4U + 3U] != 0U;
                *io_unseen = *io_unseen || !set;
                if (set && c >= pw) {
                    snprintf(res->reason, sizeof res->reason, "pixels beside the part at row %u", y_start + ry + r);
                    return false;
                }
                if (set) {
                    edges |= (c == inset ? EDGE_LEFT : 0) | (c + 1U + inset == pw ? EDGE_RIGHT : 0) |
                             (ry + r == inset ? EDGE_TOP : 0) | (ry + r + 1U + inset == ph ? EDGE_BOTTOM : 0);
                }
            }
        }
    }
    if (edges != EDGE_ALL) {
        snprintf(res->reason, sizeof res->reason, "the part at row %u ends in empty rows or columns", y_start);
        return false;
    }
    return true;
}

static bool verify_pixels(const sc_scene *sc, const step_tracker *tracker, const rot_row_source *src,
                          const rot_page_part *parts, size_t part_count, const sc_part_align *aligns, shown_info *shown,
                          sc_result *res) {
    if (!verify_layout(src, parts, part_count, res) || !verify_break_marks(src, parts, part_count, res)) {
        return false;
    }
    size_t band_bytes = (size_t)VERIFY_BAND_ROWS * src->width * 4U;
    uint8_t *got_buf = calloc(band_bytes, 1U);
    uint8_t *truth_buf = calloc(band_bytes, 1U);
    uint8_t *covered = malloc(src->width);
    bool ok = got_buf != NULL && truth_buf != NULL && covered != NULL;
    bool unseen = false;
    for (size_t k = 0; ok && k < part_count; ++k) {
        part_check pc = {
            .sc = sc,
            .tracker = tracker,
            .align = &aligns[k],
            .bounds = parts[k].bounds,
            .shown = shown,
            .covered = covered,
        };
        ok = verify_part(&pc, src, parts[k].y_start, got_buf, truth_buf, &unseen, res);
    }
    if (ok && unseen && !src->has_unseen) {
        snprintf(res->reason, sizeof res->reason, "the picture has unseen pixels and does not say so");
        ok = false;
    }
    free(got_buf);
    free(truth_buf);
    free(covered);
    return ok;
}

static void evaluate_requirements(sc_result *res, bool ignore_rss) {
    const sc_requirement *req = &res->spec->req;
    if (res->false_joins > req->max_false_joins) {
        snprintf(res->reason, sizeof res->reason, "false joins %u (max %u)", res->false_joins, req->max_false_joins);
        return;
    }
    if (res->reason[0] != '\0') {
        return;
    }
    uint32_t max_parts = req->max_parts > req->expected_parts ? req->max_parts : req->expected_parts;
    uint32_t exp_breaks_for_parts = res->parts > 0U ? res->parts - 1U : 0U;
    if (res->parts + res->good_joins < req->expected_parts || res->parts > max_parts ||
        res->breaks != exp_breaks_for_parts) {
        snprintf(res->reason, sizeof res->reason, "parts %u breaks %u (expected %u..%u)", res->parts, res->breaks,
                 req->expected_parts, max_parts);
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
    bool all_due = req->min_seen_frac >= 1.0;
    if (all_due ? res->seen_pixels < res->shown_pixels : seen_frac + 1e-9 < req->min_seen_frac) {
        snprintf(res->reason, sizeof res->reason, "seen %.1f%% (min %.1f%%)", seen_frac * 100.0,
                 req->min_seen_frac * 100.0);
        return;
    }
    if (res->clipped_frames > 0U) {
        snprintf(res->reason, sizeof res->reason, "clipped %u frames", res->clipped_frames);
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

static rot_status default_page_open(void *ctx, const rot_page_config *cfg, rot_page **out) {
    (void)ctx;
    return rot_page_open(cfg, out);
}

static const sc_page_ops DEFAULT_OPS = {
    .open = default_page_open,
    .close = rot_page_close,
    .add = rot_page_add,
    .finish = rot_page_finish,
    .parts = rot_page_parts,
};

static bool feed_frames(sc_scene *sc, const sc_spec *sp, const sc_page_ops *ops, rot_page *page, sc_video_pipe *vpipe,
                        uint8_t *frame_buf, size_t stride, step_tracker *tracker, sc_result *res) {
    size_t nframes = sc_scene_frame_count(sc);
    double sum_add_ms = 0.0;
    for (size_t i = 0; i < nframes; ++i) {
        if (vpipe != NULL) {
            if (!sc_video_pipe_next(vpipe, frame_buf, stride)) {
                snprintf(res->reason, sizeof res->reason, "ffmpeg pipe ended early at frame %zu", i);
                return false;
            }
        } else {
            sc_scene_render_frame(sc, i, frame_buf, stride);
        }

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
            sc_step_truth cur = sc_scene_step(sc, i);
            note_first_wrong(tracker, sc, i, cur.x, cur.y, step, "add-err");
            snprintf(res->reason, sizeof res->reason, "rot_page_add failed at frame %zu (%s)", i, rot_status_name(st));
            return false;
        }
        record_step(tracker, sc, i, sc_scene_step(sc, i), step);
        if (step.event != ROT_PAGE_LOST) {
            tracker->placed[i] = find_track(tracker, step.part);
        }
    }
    res->avg_ms = nframes > 0U ? sum_add_ms / (double)nframes : 0.0;
    return true;
}

static void finish_and_score(const sc_scene *sc, const sc_spec *spec, const sc_page_ops *ops, rot_page *page,
                             const step_tracker *tracker, const sc_run_opts *opts, sc_result *res) {
    res->first_wrong = tracker->first_wrong;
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
    res->false_joins = tracker->false_joins;
    res->lost_frames = tracker->lost;
    res->good_joins = tracker->good_joins;
    if (part_count > MAX_TRACKED_PARTS) {
        snprintf(res->reason, sizeof res->reason, "part count %zu exceeds scorer limit %d", part_count,
                 MAX_TRACKED_PARTS);
        return;
    }

    sc_part_align aligns[MAX_TRACKED_PARTS];
    resolve_part_aligns(tracker, parts, part_count, aligns);
    shown_info shown = {0};
    if (!build_shown_info(sc, part_count, &shown)) {
        snprintf(res->reason, sizeof res->reason, "out of memory building shown mask");
        return;
    }
    res->shown_pixels = shown.shown_pixels;
    verify_pixels(sc, tracker, &src, parts, part_count, aligns, &shown, res);
    res->peak_rss_mb = sc_peak_rss_mb();
    evaluate_requirements(res, opts != NULL && opts->ignore_rss_limit);
    if (!res->passed && !res->skipped && opts != NULL && opts->pictures_dir != NULL) {
        sc_write_diff_pngs(opts->pictures_dir, sc, &src, parts, part_count, aligns, spec->req.pixel_tol);
    }
    shown_info_free(&shown);
}

sc_result sc_run_scene_open(sc_scene *sc, const sc_run_opts *opts) {
    const sc_spec *spec = sc_scene_spec(sc);
    sc_result res = {.spec = spec};
    if (spec->req.uses_ffmpeg && !sc_ffmpeg_available()) {
        res.skipped = true;
        snprintf(res.reason, sizeof res.reason, "ffmpeg with libx264 not available");
        return res;
    }
    const sc_page_ops *ops = (opts != NULL && opts->ops != NULL) ? opts->ops : &DEFAULT_OPS;
    void *ops_ctx = (opts != NULL && opts->ops != NULL) ? opts->ops_ctx : NULL;
    size_t nframes = sc_scene_frame_count(sc);
    res.frames = (uint32_t)nframes;
    size_t stride = (size_t)spec->view_w * 4U;
    uint8_t *frame_buf = malloc(stride * spec->view_h);
    rot_page *page = NULL;
    sc_video_pipe *vpipe = NULL;
    step_tracker tracker = {.placed = calloc(nframes, sizeof *tracker.placed)};
    rot_page_config pcfg = {.memory_bytes = 0, .spill_dir = opts != NULL ? opts->spill_dir : NULL};

    if (tracker.placed == NULL || frame_buf == NULL || ops->open(ops_ctx, &pcfg, &page) != ROT_OK) {
        snprintf(res.reason, sizeof res.reason, "failed to allocate frame or open page");
        goto cleanup;
    }
    if (spec->req.uses_ffmpeg &&
        !sc_video_pipe_open(spec->view_w, spec->view_h, spec->crf, nframes, video_producer_cb, sc, &vpipe)) {
        snprintf(res.reason, sizeof res.reason, "failed to open ffmpeg video pipe");
        goto cleanup;
    }

    if (!feed_frames(sc, spec, ops, page, vpipe, frame_buf, stride, &tracker, &res)) {
        res.first_wrong = tracker.first_wrong;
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
    free(tracker.placed);
    if (vpipe != NULL) {
        sc_video_pipe_close(vpipe);
    }
    free(frame_buf);
    if (page != NULL) {
        ops->close(page);
    }
    if (res.peak_rss_mb == 0.0) {
        res.peak_rss_mb = sc_peak_rss_mb();
    }
    return res;
}

sc_result sc_run_scene(const sc_spec *spec, const sc_run_opts *opts) {
    sc_result res = {.spec = spec};
    if (spec == NULL) {
        snprintf(res.reason, sizeof res.reason, "null scene spec");
        return res;
    }
    if (spec->req.uses_ffmpeg && !sc_ffmpeg_available()) {
        res.skipped = true;
        snprintf(res.reason, sizeof res.reason, "ffmpeg with libx264 not available");
        return res;
    }
    sc_scene *sc = NULL;
    if (!sc_scene_open(spec, &sc)) {
        snprintf(res.reason, sizeof res.reason, "failed to open scene");
        return res;
    }
    res = sc_run_scene_open(sc, opts);
    res.spec = spec;
    sc_scene_close(sc);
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
        snprintf(buf, cap, "%-4s %-24s %s", tag, res->spec->name, res->reason);
        return;
    }
    double seen_pct = res->shown_pixels > 0U ? (double)res->seen_pixels * 100.0 / (double)res->shown_pixels : 0.0;
    int n = snprintf(
        buf, cap,
        "%-4s %-24s p=%u/%u b=%u/%u err=%.2fpx diff=%llur/%llupx seen=%.1f%% fj=%u lost=%u %.2f/%.2fms %.1fMB", tag,
        res->spec->name, res->parts, res->spec->req.expected_parts, res->breaks, res->spec->req.expected_breaks,
        res->max_place_err_px, (unsigned long long)res->diff_rows, (unsigned long long)res->diff_pixels, seen_pct,
        res->false_joins, res->lost_frames, res->avg_ms, res->worst_ms, res->peak_rss_mb);
    if (n < 0 || (size_t)n >= cap) {
        return;
    }
    size_t pos = (size_t)n;
    if (res->reason[0] != '\0' && pos + 4U < cap) {
        int m = snprintf(buf + pos, cap - pos, " [%s]", res->reason);
        if (m > 0) {
            pos += (size_t)m;
        }
    }
    if (!res->passed && res->first_wrong.valid && pos + 8U < cap) {
        const sc_first_wrong *fw = &res->first_wrong;
        snprintf(buf + pos, cap - pos, " f#%u exp=(%.1f,%.1f) got=p%u(%d,%d) ev=%s ov=%.1f%% why=%s", fw->frame,
                 fw->expected_x, fw->expected_y, fw->reported_part, fw->reported_x, fw->reported_y,
                 event_name(fw->event), fw->overlap_prev_pct, fw->why != NULL ? fw->why : "unknown");
    }
}
