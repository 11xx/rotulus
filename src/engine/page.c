#include "engine/page_internal.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
    CREW_PIXELS = 512 * 1024, /* from which a view is worth more than one thread */
};

static char *dup_cstr(const char *s) {
    size_t len = strlen(s) + 1U;
    char *copy = malloc(len);
    if (copy != NULL) {
        memcpy(copy, s, len);
    }
    return copy;
}

static bool coord_in_limit(int64_t v) {
    return v >= -ROT_COORD_LIMIT && v <= ROT_COORD_LIMIT;
}

static bool round_shift_in_limit(double v, int32_t *out) {
    if (!isfinite(v) || v < -(double)ROT_COORD_LIMIT - 0.5 || v > (double)ROT_COORD_LIMIT + 0.5) {
        return false;
    }
    int64_t iv = (int64_t)llround(v);
    if (!coord_in_limit(iv)) {
        return false;
    }
    *out = (int32_t)iv;
    return true;
}

static void close_held(rot_page *page) {
    if (page->held_canvas != NULL && page->ref_cache_canvas == page->held_canvas) {
        rot_page_invalidate_ref_cache(page);
    }
    rot_canvas_close(page->held_canvas);
    page->held_canvas = NULL;
    rot_anchor_index_close(page->held_index);
    page->held_index = NULL;
    page->has_held = false;
    page->held_x = 0;
    page->held_y = 0;
    page->held_fx = 0.0;
    page->held_fy = 0.0;
    page->held_has_vel = false;
    page->held_vx = 0.0;
    page->held_vy = 0.0;
    page->held_moves = 0U;
    page->held_averaged = false;
    page->held_pos_count = 0U;
}

static size_t estimate_page_memory(const rot_page *page, uint64_t *out_spilled) {
    size_t mem = sizeof *page;
    size_t plane_sz = (size_t)page->width * (size_t)page->height;
    if (page->curr_plane.luma != NULL) {
        mem += plane_sz;
    }
    if (page->prev_plane.luma != NULL) {
        mem += plane_sz;
    }
    if (page->ref_plane.luma != NULL) {
        mem += plane_sz;
    }
    if (page->ref_qual != NULL) {
        mem += plane_sz;
    }
    if (page->ref_mask != NULL) {
        mem += plane_sz;
    }
    if (page->view_mask != NULL) {
        mem += plane_sz;
    }
    if (page->foot_mask != NULL) {
        mem += plane_sz;
    }
    if (page->period_scratch != NULL) {
        mem += rot_page_period_scratch_bytes(page);
    }
    if (page->cell_looks != NULL) {
        mem += rot_page_cell_scratch_bytes(page);
    }
    if (page->cells != NULL) {
        mem += page->cell_count * (sizeof *page->cells + 2U);
    }
    mem += page->curr_anchors.capacity * sizeof *page->curr_anchors.items;
    mem += page->part_cap * sizeof *page->parts;
    mem += page->bar_cache_bytes;
    if (page->index != NULL) {
        mem += page->index_budget;
    }
    if (page->motion != NULL) {
        const size_t max_motion = 4U * 1024U * 1024U;
        mem += plane_sz <= max_motion / 3U ? 3U * plane_sz : max_motion;
    }

    uint64_t spilled = 0U;
    for (size_t i = 0; i < page->part_count; ++i) {
        if (page->parts[i].alive && page->parts[i].canvas != NULL) {
            rot_canvas_stats cs = rot_canvas_statistics(page->parts[i].canvas);
            mem += cs.memory_bytes;
            spilled += cs.spilled_bytes;
        }
    }
    if (page->held_canvas != NULL) {
        rot_canvas_stats cs = rot_canvas_statistics(page->held_canvas);
        mem += cs.memory_bytes;
        spilled += cs.spilled_bytes;
    }
    if (out_spilled != NULL) {
        *out_spilled = spilled;
    }
    return mem;
}

static void refresh_stats(rot_page *page) {
    uint64_t spilled = 0U;
    size_t mem = estimate_page_memory(page, &spilled);
    if (mem > page->stats.memory_bytes) {
        page->stats.memory_bytes = mem;
    }
    page->stats.spilled_bytes = spilled;
    page->stats.fixed_cells = page->fixed_count;
}

static void compute_budgets(rot_page *page, uint32_t width, uint32_t height) {
    const size_t mib = 1024U * 1024U;
    const size_t tile_bytes = (size_t)ROT_CANVAS_TILE * (size_t)ROT_CANVAS_TILE * 4U;
    size_t plane_sz = (size_t)width * (size_t)height;
    size_t cell_bytes = page->cell_count * (sizeof *page->cells + 2U);
    size_t motion_ceil = plane_sz <= (4U * mib) / 3U ? plane_sz * 3U : 4U * mib;
    size_t overhead = plane_sz * 5U + cell_bytes + motion_ceil;

    if (page->memory_limit > 0U) {
        size_t target = page->memory_limit;
        size_t avail = target > overhead ? target - overhead : 2U * mib;
        size_t idx = avail / 4U;
        if (idx > 6U * mib) {
            idx = 6U * mib;
        }
        if (idx < 256U * 1024U) {
            idx = 256U * 1024U;
        }
        if (idx > avail / 2U) {
            idx = avail / 2U;
        }
        size_t canvas_mem = avail > idx ? avail - idx : ROT_COLD_CANVAS_BYTES;
        if (canvas_mem < ROT_COLD_CANVAS_BYTES) {
            canvas_mem = ROT_COLD_CANVAS_BYTES;
        }
        page->index_budget = idx;
        page->canvas_budget = canvas_mem;
        return;
    }

    /* Hold an unaligned viewport plus one advancing tile row where the process may take about 100 MB. A view with much
     * fixed content can take it to 115 MB. */
    size_t tx = ((size_t)width + ROT_CANVAS_TILE - 1U) / ROT_CANVAS_TILE + 1U;
    size_t ty = ((size_t)height + ROT_CANVAS_TILE - 1U) / ROT_CANVAS_TILE + 2U;
    size_t view_tiles = tx <= SIZE_MAX / ty ? tx * ty : SIZE_MAX;
    size_t want_tiles = view_tiles <= SIZE_MAX - view_tiles / 8U ? view_tiles + (view_tiles + 7U) / 8U : SIZE_MAX;
    size_t want_canvas = want_tiles <= SIZE_MAX / tile_bytes ? want_tiles * tile_bytes : 24U * mib;
    if (want_canvas < 4U * mib) {
        want_canvas = 4U * mib;
    }
    if (want_canvas > 24U * mib) {
        want_canvas = 24U * mib;
    }

    size_t total_cap = 93U * mib;
    size_t fixed_total = overhead + plane_sz * 4U;
    size_t max_avail = total_cap > fixed_total ? total_cap - fixed_total : 4U * mib;
    size_t idx = plane_sz >= 2U * mib ? 6U * mib : 4U * mib;
    if (max_avail < 30U * mib && idx > 4U * mib) {
        idx = 4U * mib;
    }
    if (idx > max_avail / 3U) {
        idx = max_avail / 3U;
    }
    if (idx < 256U * 1024U) {
        idx = 256U * 1024U;
    }
    size_t canvas_cap = max_avail > idx ? max_avail - idx : ROT_COLD_CANVAS_BYTES;
    size_t canvas_mem = want_canvas < canvas_cap ? want_canvas : canvas_cap;
    if (canvas_mem < ROT_COLD_CANVAS_BYTES) {
        canvas_mem = ROT_COLD_CANVAS_BYTES;
    }
    page->index_budget = idx;
    page->canvas_budget = canvas_mem;
}

static_assert(SIZE_MAX / 4U >= UINT32_MAX, "size_t holds 4 * uint32_t");

static rot_status init_geometry(rot_page *page, uint32_t width, uint32_t height) {
    if (width > (uint32_t)ROT_COORD_LIMIT || height > (uint32_t)ROT_COORD_LIMIT) {
        return ROT_ERR_OVERFLOW;
    }
    if ((size_t)width > SIZE_MAX / (size_t)height) {
        return ROT_ERR_OVERFLOW;
    }
    size_t pixels = (size_t)width * (size_t)height;
    if (pixels > SIZE_MAX / 8U) {
        return ROT_ERR_OVERFLOW;
    }
    page->width = width;
    page->height = height;
    page->cells_w = (width + ROT_FIXED_CELL - 1U) / ROT_FIXED_CELL;
    page->cells_h = (height + ROT_FIXED_CELL - 1U) / ROT_FIXED_CELL;
    page->cell_count = (size_t)page->cells_w * (size_t)page->cells_h;
    if (page->cell_count > SIZE_MAX / (sizeof *page->cells + 2U)) {
        return ROT_ERR_OVERFLOW;
    }
    compute_budgets(page, width, height);
    if (pixels >= CREW_PIXELS) {
        page->crew = rot_crew_open();
    }

    rot_status st = rot_plane_alloc(width, height, &page->curr_plane);
    if (st == ROT_OK) {
        st = rot_plane_alloc(width, height, &page->prev_plane);
    }
    if (st == ROT_OK) {
        st = rot_plane_alloc(width, height, &page->ref_plane);
    }
    if (st != ROT_OK) {
        return st;
    }

    page->ref_qual = malloc(pixels);
    page->ref_mask = malloc(pixels);
    page->qual_row = malloc(height);
    page->qual_col = malloc(width);
    page->qual_two_row = malloc(height);
    page->qual_two_col = malloc(width);
    page->cells = calloc(page->cell_count, sizeof *page->cells);
    page->fixed_cells = calloc(page->cell_count, 1U);
    page->refresh_fixed = malloc(page->cell_count);
    if (page->ref_qual == NULL || page->ref_mask == NULL || page->qual_row == NULL || page->qual_col == NULL ||
        page->qual_two_row == NULL || page->qual_two_col == NULL || page->cells == NULL || page->fixed_cells == NULL ||
        page->refresh_fixed == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    rot_page_build_ramps(page);
    return rot_anchor_index_open(page->index_budget, &page->index);
}

static rot_status set_part_warm(rot_part_rec *part, size_t budget, bool warm) {
    if (part->warm == warm) {
        return ROT_OK;
    }
    rot_status st = rot_canvas_set_memory_budget(part->canvas, warm ? budget : 0U);
    if (st != ROT_OK) {
        return st;
    }
    part->warm = warm;
    return ROT_OK;
}

static rot_status warm_part(rot_page *page, uint32_t target_id) {
    for (size_t i = 0; i < page->part_count; ++i) {
        if (page->parts[i].alive && page->parts[i].warm && i != target_id) {
            rot_status st = set_part_warm(&page->parts[i], 0U, false);
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    if (target_id < page->part_count && page->parts[target_id].alive && !page->parts[target_id].warm) {
        return set_part_warm(&page->parts[target_id], page->canvas_budget, true);
    }
    return ROT_OK;
}

static rot_status append_part(rot_page *page, rot_canvas *canvas, uint32_t lost_before, uint32_t *out_id) {
    if (page->part_count == page->part_cap) {
        size_t next_cap = page->part_cap == 0U ? 4U : page->part_cap * 2U;
        if (next_cap > SIZE_MAX / sizeof *page->parts || next_cap > UINT32_MAX) {
            return ROT_ERR_OVERFLOW;
        }
        rot_part_rec *grown = realloc(page->parts, next_cap * sizeof *grown);
        if (grown == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        page->parts = grown;
        page->part_cap = next_cap;
    }
    uint32_t id = (uint32_t)page->part_count;
    page->parts[id] = (rot_part_rec){
        .id = id,
        .alive = true,
        .warm = true,
        .canvas = canvas,
        .lost_before = lost_before,
    };
    page->part_count++;
    *out_id = id;
    return ROT_OK;
}

static void update_part_motion(rot_part_rec *part, int32_t x, int32_t y, double fx, double fy, bool same_part,
                               bool exact, uint32_t w, uint32_t h) {
    if (same_part) {
        double dx = fx - part->last_fx;
        double dy = fy - part->last_fy;
        bool is_jump = fabs(dx) >= (double)w * 0.85 || fabs(dy) >= (double)h * 0.85;
        if (is_jump) {
            part->has_vel = false;
            part->vel_x = 0.0;
            part->vel_y = 0.0;
            part->jitter = 0.0;
            part->steady_moves = 0U;
        } else if (part->has_vel) {
            double dev = hypot(dx - part->vel_x, dy - part->vel_y);
            double prev_spd = hypot(part->vel_x, part->vel_y);
            if (dev > 24.0 + 0.5 * prev_spd) {
                part->has_vel = false;
                part->vel_x = 0.0;
                part->vel_y = 0.0;
                part->jitter = 0.0;
                part->steady_moves = 0U;
            } else {
                part->jitter = 0.5 * part->jitter + 0.5 * dev;
                part->vel_x = dx;
                part->vel_y = dy;
                part->steady_moves++;
            }
        } else {
            part->vel_x = dx;
            part->vel_y = dy;
            part->jitter = 0.0;
            part->steady_moves = 1U;
            part->has_vel = true;
        }
    } else {
        part->has_vel = false;
        part->vel_x = 0.0;
        part->vel_y = 0.0;
        part->jitter = 0.0;
        part->steady_moves = 0U;
    }

    part->last_x = x;
    part->last_y = y;
    part->last_fx = fx;
    part->last_fy = fy;
    if (x < part->min_x) {
        part->min_x = x;
    }
    if (x > part->max_x) {
        part->max_x = x;
    }
    if (y < part->min_y) {
        part->min_y = y;
    }
    if (y > part->max_y) {
        part->max_y = y;
    }
    if (!exact) {
        part->averaged = true;
        part->full_rect = false;
    } else if (part->full_rect) {
        int32_t x1 = x + (int32_t)w;
        int32_t y1 = y + (int32_t)h;
        if (x == part->cov.x0 && x1 == part->cov.x1 && y <= part->cov.y1 && y1 >= part->cov.y0) {
            if (y < part->cov.y0) {
                part->cov.y0 = y;
            }
            if (y1 > part->cov.y1) {
                part->cov.y1 = y1;
            }
        } else if (y == part->cov.y0 && y1 == part->cov.y1 && x <= part->cov.x1 && x1 >= part->cov.x0) {
            if (x < part->cov.x0) {
                part->cov.x0 = x;
            }
            if (x1 > part->cov.x1) {
                part->cov.x1 = x1;
            }
        } else {
            part->full_rect = false;
        }
    }
    rot_page_record_recent(part, x, y);
}

static void commit_prev_frame(rot_page *page, uint64_t ha, uint64_t hb, rot_page_step step, bool same_part) {
    uint8_t *swap = page->prev_plane.luma;
    page->prev_plane.luma = page->curr_plane.luma;
    page->curr_plane.luma = swap;
    page->prev_hash_a = ha;
    page->prev_hash_b = hb;
    page->last_step = step;
    page->prev_same_part = same_part;
}

static void free_capture_scratch(rot_page *page);

static rot_status handle_first_frame(rot_page *page, const rot_frame *frame, rot_page_step *out) {
    rot_status st = init_geometry(page, frame->width, frame->height);
    if (st != ROT_OK) {
        free_capture_scratch(page);
        page->width = 0U;
        page->height = 0U;
        return st;
    }
    uint64_t ha = 0U;
    uint64_t hb = 0U;
    st = rot_plane_from_frame_hashed(frame, &page->curr_plane, &ha, &hb);
    if (st != ROT_OK) {
        free_capture_scratch(page);
        page->width = 0U;
        page->height = 0U;
        return st;
    }

    rot_canvas_config ccfg = {
        .memory_bytes = page->canvas_budget,
        .spill_dir = page->spill_dir,
    };
    rot_canvas *canvas = NULL;
    st = rot_canvas_open(&ccfg, &canvas);
    if (st != ROT_OK) {
        free_capture_scratch(page);
        page->width = 0U;
        page->height = 0U;
        return st;
    }
    rot_view_quality q = rot_page_view_quality(page);
    st = rot_canvas_paint(canvas, frame, 0, 0, &q);
    if (st == ROT_OK) {
        uint32_t lmask = rot_anchor_index_level_mask(page->index);
        st = rot_anchors_find_level(&page->curr_plane, NULL, lmask, &page->curr_anchors);
        page->curr_anchors_level_mask = lmask;
    }
    if (st == ROT_OK) {
        st = rot_anchor_index_add(page->index, &page->curr_anchors, 0U, 0, 0);
    }
    uint32_t part_id = 0U;
    if (st == ROT_OK) {
        st = append_part(page, canvas, 0U, &part_id);
    }
    if (st != ROT_OK) {
        rot_canvas_close(canvas);
        free_capture_scratch(page);
        page->width = 0U;
        page->height = 0U;
        return st;
    }

    rot_part_rec *part = &page->parts[part_id];
    part->full_rect = true;
    part->cov = (rot_box){0, 0, (int32_t)page->width, (int32_t)page->height};
    part->min_x = 0;
    part->max_x = 0;
    part->min_y = 0;
    part->max_y = 0;
    rot_page_record_recent(part, 0, 0);

    rot_page_step step = {
        .event = ROT_PAGE_FOLLOWED,
        .part = part_id,
        .x = 0,
        .y = 0,
        .exact = true,
    };
    page->state = ROT_STATE_TRACKING;
    page->active_part = part_id;
    page->stats.frames = 1U;
    page->stats.exact = 1U;
    commit_prev_frame(page, ha, hb, step, true);
    refresh_stats(page);
    *out = step;
    return ROT_OK;
}

static void record_held_position(rot_page *page, int32_t x, int32_t y) {
    for (uint32_t i = 0U; i < page->held_pos_count; ++i) {
        if (page->held_positions[i].x == x && page->held_positions[i].y == y) {
            return;
        }
    }
    if (page->held_pos_count < ROT_RECENT_POS_MAX) {
        page->held_positions[page->held_pos_count++] = (rot_page_pos){.x = x, .y = y};
    }
}

static rot_status replace_held_frame(rot_page *page, const rot_frame *frame, const uint8_t *curr_mask) {
    rot_canvas_config ccfg = {
        .memory_bytes = ROT_COLD_CANVAS_BYTES,
        .spill_dir = page->spill_dir,
    };
    rot_canvas *hc = NULL;
    rot_anchor_index *hi = NULL;
    rot_status st = rot_canvas_open(&ccfg, &hc);
    if (st != ROT_OK) {
        return st;
    }
    st = rot_anchor_index_open(256U * 1024U, &hi);
    if (st == ROT_OK) {
        rot_view_quality q = rot_page_view_quality(page);
        st = rot_canvas_paint(hc, frame, 0, 0, &q);
    }
    if (st == ROT_OK && page->curr_anchors_level_mask != 0U) {
        st = rot_anchors_find_level(&page->curr_plane, curr_mask, 0U, &page->curr_anchors);
        if (st == ROT_OK) {
            page->curr_anchors_level_mask = 0U;
        }
    }
    if (st == ROT_OK) {
        st = rot_anchor_index_add(hi, &page->curr_anchors, 0U, 0, 0);
    }
    if (st != ROT_OK) {
        rot_canvas_close(hc);
        rot_anchor_index_close(hi);
        return st;
    }

    close_held(page);
    page->held_canvas = hc;
    page->held_index = hi;
    page->has_held = true;
    page->held_x = 0;
    page->held_y = 0;
    page->held_fx = 0.0;
    page->held_fy = 0.0;
    page->held_averaged = false;
    record_held_position(page, 0, 0);
    return ROT_OK;
}

static rot_status promote_held_to_part(rot_page *page, const rot_frame *frame, const rot_match_hit *hit, uint64_t ha,
                                       uint64_t hb, rot_page_step *out) {
    for (size_t i = 0; i < page->part_count; ++i) {
        if (page->parts[i].alive && page->parts[i].warm) {
            rot_status wst = set_part_warm(&page->parts[i], 0U, false);
            if (wst != ROT_OK) {
                return wst;
            }
        }
    }

    rot_canvas_config ccfg = {
        .memory_bytes = page->canvas_budget,
        .spill_dir = page->spill_dir,
    };
    rot_canvas *canvas = NULL;
    rot_status st = rot_canvas_open(&ccfg, &canvas);
    if (st != ROT_OK) {
        return st;
    }
    st = rot_canvas_merge(canvas, page->held_canvas, 0, 0);
    if (st == ROT_OK) {
        rot_view_quality q = rot_page_view_quality(page);
        st = hit->exact ? rot_canvas_paint(canvas, frame, hit->x, hit->y, &q)
                        : rot_canvas_blend(canvas, frame, hit->fx, hit->fy, &q);
    }
    uint32_t new_id = 0U;
    if (st == ROT_OK) {
        st = append_part(page, canvas, page->lost_streak, &new_id);
    }
    if (st != ROT_OK) {
        rot_canvas_close(canvas);
        return st;
    }

    if (hit->exact) {
        rot_anchor_list held_list = {0};
        for (uint32_t i = 0U; i < page->held_pos_count; ++i) {
            rot_page_pos hp = page->held_positions[i];
            if (hp.x == hit->x && hp.y == hit->y) {
                continue;
            }
            if (rot_page_find_ref_anchors(page, page->held_canvas, hp.x, hp.y, &held_list) == ROT_OK) {
                (void)rot_anchor_index_add(page->index, &held_list, new_id, hp.x, hp.y);
            }
        }
        rot_anchors_free(&held_list);
        (void)rot_anchor_index_add(page->index, &page->curr_anchors, new_id, hit->x, hit->y);
    }

    rot_part_rec *part = &page->parts[new_id];
    part->averaged = page->held_averaged || !hit->exact;
    part->full_rect = false;
    rot_box hbounds = {0};
    if (rot_canvas_bounds(page->held_canvas, &hbounds)) {
        part->min_x = hbounds.x0;
        part->max_x = hbounds.x1 - (int32_t)page->width;
        part->min_y = hbounds.y0;
        part->max_y = hbounds.y1 - (int32_t)page->height;
    }
    part->last_x = page->held_x;
    part->last_y = page->held_y;
    part->last_fx = page->held_fx;
    part->last_fy = page->held_fy;
    part->has_vel = page->held_has_vel;
    part->vel_x = page->held_vx;
    part->vel_y = page->held_vy;
    part->steady_moves = page->held_moves;
    for (uint32_t i = 0U; i < page->held_pos_count; ++i) {
        rot_page_record_recent(part, page->held_positions[i].x, page->held_positions[i].y);
    }
    if (page->held_pos_count == 0U) {
        rot_page_record_recent(part, 0, 0);
    }
    update_part_motion(part, hit->x, hit->y, hit->fx, hit->fy, true, hit->exact, page->width, page->height);

    close_held(page);
    page->lost_streak = 0U;
    page->state = ROT_STATE_TRACKING;
    page->active_part = new_id;
    page->stats.frames++;
    if (hit->exact) {
        page->stats.exact++;
    } else {
        page->stats.approximate++;
    }

    rot_page_step step = {
        .event = ROT_PAGE_BROKEN,
        .part = new_id,
        .x = hit->x,
        .y = hit->y,
        .exact = hit->exact,
    };
    commit_prev_frame(page, ha, hb, step, true);
    refresh_stats(page);
    *out = step;
    return ROT_OK;
}

static rot_status handle_lost_frame(rot_page *page, const rot_frame *frame, const uint8_t *curr_mask, bool ambiguous,
                                    uint64_t ha, uint64_t hb, rot_page_step *out) {
    bool blank = !ambiguous && rot_page_curr_is_blank(page, curr_mask);

    if (!blank && page->has_held) {
        rot_match_hit hit = {0};
        bool found = false;
        bool periodic = false;
        rot_status st = rot_page_match_held(page, curr_mask, &hit, &found, &periodic);
        if (st != ROT_OK) {
            return st;
        }
        if (found) {
            bool moved_enough = fabs(hit.fx) >= 4.0 || fabs(hit.fy) >= 4.0;
            bool can_promote = moved_enough && ((!ambiguous && !periodic) || page->held_moves >= 1U);
            if (can_promote) {
                return promote_held_to_part(page, frame, &hit, ha, hb, out);
            }
            rot_view_quality q = rot_page_view_quality(page);
            rot_page_invalidate_ref_cache(page);
            st = hit.exact ? rot_canvas_paint(page->held_canvas, frame, hit.x, hit.y, &q)
                           : rot_canvas_blend(page->held_canvas, frame, hit.fx, hit.fy, &q);
            if (st != ROT_OK) {
                return st;
            }
            if (hit.exact) {
                record_held_position(page, hit.x, hit.y);
                (void)rot_anchor_index_add(page->held_index, &page->curr_anchors, 0U, hit.x, hit.y);
            } else {
                page->held_averaged = true;
            }
            double hdx = hit.fx - page->held_fx;
            double hdy = hit.fy - page->held_fy;
            if (hypot(hdx, hdy) >= 4.0) {
                page->held_vx = hdx;
                page->held_vy = hdy;
                page->held_has_vel = true;
                page->held_moves++;
            }
            page->held_x = hit.x;
            page->held_y = hit.y;
            page->held_fx = hit.fx;
            page->held_fy = hit.fy;
            goto emit_lost;
        }
    }

    if (!blank) {
        rot_status st = replace_held_frame(page, frame, curr_mask);
        if (st != ROT_OK) {
            return st;
        }
    }

emit_lost:
    page->state = ROT_STATE_LOST;
    page->lost_streak++;
    page->stats.frames++;
    page->stats.lost++;
    rot_page_step step = {
        .event = ROT_PAGE_LOST,
        .part = page->active_part,
        .x = page->last_step.x,
        .y = page->last_step.y,
        .exact = false,
    };
    commit_prev_frame(page, ha, hb, step, false);
    refresh_stats(page);
    *out = step;
    return ROT_OK;
}

typedef struct pending_join {
    uint32_t drop_id;
    int32_t dx;
    int32_t dy;
} pending_join;

static bool join_shift_bounds_ok(const rot_part_rec *drop, int32_t dx, int32_t dy) {
    if (!coord_in_limit((int64_t)drop->min_x + dx) || !coord_in_limit((int64_t)drop->max_x + dx) ||
        !coord_in_limit((int64_t)drop->min_y + dy) || !coord_in_limit((int64_t)drop->max_y + dy)) {
        return false;
    }
    rot_box db = {0};
    if (rot_canvas_bounds(drop->canvas, &db)) {
        if (!coord_in_limit((int64_t)db.x0 + dx) || !coord_in_limit((int64_t)db.x1 + dx) ||
            !coord_in_limit((int64_t)db.y0 + dy) || !coord_in_limit((int64_t)db.y1 + dy)) {
            return false;
        }
    }
    return true;
}

static rot_status collect_pending_joins(rot_page *page, const rot_match_result *res, size_t keep_idx,
                                        pending_join *plan, size_t *out_count) {
    rot_match_hit keep_hit = res->hits[keep_idx];
    rot_part_rec *keep = &page->parts[keep_hit.part];
    size_t count = 0U;

    for (size_t i = 0U; i < res->hit_count; ++i) {
        if (i == keep_idx) {
            continue;
        }
        rot_match_hit dh = res->hits[i];
        rot_part_rec *drop = &page->parts[dh.part];
        int32_t dx = 0;
        int32_t dy = 0;
        if (!round_shift_in_limit(keep_hit.fx - dh.fx, &dx) || !round_shift_in_limit(keep_hit.fy - dh.fy, &dy) ||
            !join_shift_bounds_ok(drop, dx, dy)) {
            return ROT_ERR_OVERFLOW;
        }
        bool overlap_ok = true;
        rot_status st = rot_page_verify_join_overlap(page, keep, drop, dx, dy, &overlap_ok);
        if (st != ROT_OK) {
            return st;
        }
        if (overlap_ok) {
            plan[count++] = (pending_join){.drop_id = drop->id, .dx = dx, .dy = dy};
        }
    }
    *out_count = count;
    return ROT_OK;
}

/* Everything about the joined parts except their pixels, which are in keep by now. */
static void absorb_parts(rot_page *page, rot_part_rec *keep, const pending_join *joins, size_t count) {
    for (size_t i = 0U; i < count; ++i) {
        rot_part_rec *drop = &page->parts[joins[i].drop_id];
        int32_t dx = joins[i].dx;
        int32_t dy = joins[i].dy;
        rot_anchor_index_join(page->index, drop->id, keep->id, dx, dy);
        keep->averaged = keep->averaged || drop->averaged;
        keep->full_rect = false;
        if (drop->min_x + dx < keep->min_x) {
            keep->min_x = drop->min_x + dx;
        }
        if (drop->max_x + dx > keep->max_x) {
            keep->max_x = drop->max_x + dx;
        }
        if (drop->min_y + dy < keep->min_y) {
            keep->min_y = drop->min_y + dy;
        }
        if (drop->max_y + dy > keep->max_y) {
            keep->max_y = drop->max_y + dy;
        }
        rot_canvas_close(drop->canvas);
        drop->canvas = NULL;
        drop->alive = false;
        drop->warm = false;
    }
}

static void filter_anchors_by_fixed_cells(rot_page *page) {
    if (page->fixed_count == 0U || page->curr_anchors.count == 0U) {
        return;
    }
    size_t write_idx = 0U;
    for (size_t i = 0U; i < page->curr_anchors.count; ++i) {
        rot_anchor a = page->curr_anchors.items[i];
        uint32_t cx0 = a.x / ROT_FIXED_CELL;
        uint32_t cx1 = (a.x + ROT_ANCHOR_FOOTPRINT_W - 1U) / ROT_FIXED_CELL;
        uint32_t cy0 = a.y / ROT_FIXED_CELL;
        uint32_t cy1 = (a.y + ROT_ANCHOR_FOOTPRINT_H - 1U) / ROT_FIXED_CELL;
        if (cx1 >= page->cells_w) {
            cx1 = page->cells_w - 1U;
        }
        if (cy1 >= page->cells_h) {
            cy1 = page->cells_h - 1U;
        }
        bool masked = false;
        for (uint32_t cy = cy0; cy <= cy1 && !masked; ++cy) {
            const uint8_t *frow = page->fixed_cells + (size_t)cy * page->cells_w;
            for (uint32_t cx = cx0; cx <= cx1; ++cx) {
                if (frow[cx] != 0U) {
                    masked = true;
                    break;
                }
            }
        }
        if (!masked) {
            page->curr_anchors.items[write_idx++] = a;
        }
    }
    page->curr_anchors.count = write_idx;
}

static rot_status paint_hit(rot_canvas *canvas, const rot_frame *frame, const rot_match_hit *hit,
                            const rot_view_quality *q) {
    return hit->exact ? rot_canvas_paint(canvas, frame, hit->x, hit->y, q)
                      : rot_canvas_blend(canvas, frame, hit->fx, hit->fy, q);
}

/* The parts that this frame joins and the frame itself get into the canvas together, or none of them. */
static rot_status paint_joined(rot_page *page, rot_canvas *canvas, const pending_join *joins, size_t join_count,
                               const rot_frame *frame, const rot_match_hit *hit, const rot_view_quality *q) {
    rot_status st = rot_canvas_begin(canvas);
    if (st != ROT_OK) {
        return st;
    }
    for (size_t i = 0U; st == ROT_OK && i < join_count; ++i) {
        st = rot_canvas_merge(canvas, page->parts[joins[i].drop_id].canvas, joins[i].dx, joins[i].dy);
    }
    if (st == ROT_OK) {
        st = paint_hit(canvas, frame, hit, q);
    }
    rot_canvas_end(canvas, st == ROT_OK);
    return st;
}

static rot_status place_on_part(rot_page *page, const rot_frame *frame, const rot_match_hit *hit,
                                const pending_join *joins, size_t join_count, uint64_t ha, uint64_t hb,
                                rot_page_step *out) {
    bool joined = join_count > 0U;
    bool same_part =
        (page->state == ROT_STATE_TRACKING && page->prev_same_part && hit->part == page->active_part && !joined);
    rot_status st = warm_part(page, hit->part);
    if (st != ROT_OK) {
        return st;
    }
    rot_part_rec *part = &page->parts[hit->part];
    int32_t dx = same_part ? hit->x - part->last_x : 0;
    int32_t dy = same_part ? hit->y - part->last_y : 0;

    bool ref_valid = false;
    const uint8_t *paint_fixed = page->fixed_count > 0U ? page->fixed_cells : NULL;
    if (same_part) {
        st =
            rot_page_update_and_prepare_fixed(page, part, hit->x, hit->y, dx, dy, hit->exact, &ref_valid, &paint_fixed);
        if (st != ROT_OK) {
            return st;
        }
        if (hit->exact) {
            st = rot_page_distrust_frontier(page, part, hit->x, hit->y, dx, dy);
            if (st != ROT_OK) {
                return st;
            }
        }
    }

    rot_view_quality q = rot_page_view_quality(page);
    if (hit->exact) {
        q.fixed = paint_fixed;
    }
    if (hit->exact) {
        if (page->view_mask_dirty) {
            filter_anchors_by_fixed_cells(page);
        }
        st = rot_anchor_index_add(page->index, &page->curr_anchors, hit->part, hit->x, hit->y);
        if (st != ROT_OK) {
            return st;
        }
    }
    rot_page_invalidate_ref_cache(page);
    st = joined ? paint_joined(page, part->canvas, joins, join_count, frame, hit, &q)
                : paint_hit(part->canvas, frame, hit, &q);
    if (st != ROT_OK) {
        return st;
    }

    /* The frame is in the page from here on. If the latest header or footer does not follow it, the page says so. */
    absorb_parts(page, part, joins, join_count);
    if (same_part && hit->exact) {
        st = rot_page_refresh_frontier_fixed(page, part, frame, hit->x, hit->y, dx, dy, ref_valid);
    }

    page->active_part = hit->part;
    update_part_motion(part, hit->x, hit->y, hit->fx, hit->fy, same_part, hit->exact, page->width, page->height);
    close_held(page);
    page->lost_streak = 0U;
    page->state = ROT_STATE_TRACKING;
    page->stats.frames++;
    if (hit->exact) {
        page->stats.exact++;
    } else {
        page->stats.approximate++;
    }

    rot_page_step step = {
        .event = joined ? ROT_PAGE_JOINED : ROT_PAGE_FOLLOWED,
        .part = hit->part,
        .x = hit->x,
        .y = hit->y,
        .exact = hit->exact,
    };
    commit_prev_frame(page, ha, hb, step, true);
    refresh_stats(page);
    if (st == ROT_OK) {
        *out = step;
    }
    return st;
}

static rot_status join_and_place(rot_page *page, const rot_frame *frame, const rot_match_result *res, uint64_t ha,
                                 uint64_t hb, rot_page_step *out) {
    size_t keep_idx = 0U;
    for (size_t i = 1U; i < res->hit_count; ++i) {
        if (res->hits[i].part < res->hits[keep_idx].part) {
            keep_idx = i;
        }
    }
    pending_join inline_joins[ROT_MATCH_INLINE_HITS];
    pending_join *joins = inline_joins;
    if (res->hit_count > ROT_MATCH_INLINE_HITS) {
        joins = malloc(res->hit_count * sizeof *joins);
        if (joins == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
    }
    size_t count = 0U;
    rot_status st = collect_pending_joins(page, res, keep_idx, joins, &count);
    /* Parts that contradict each other leave the view where it was going, not on the part that is merely older. */
    for (size_t i = 0U; count == 0U && i < res->hit_count; ++i) {
        if (res->hits[i].part == page->active_part) {
            keep_idx = i;
        }
    }
    if (st == ROT_OK) {
        st = place_on_part(page, frame, &res->hits[keep_idx], joins, count, ha, hb, out);
    }
    if (joins != inline_joins) {
        free(joins);
    }
    return st;
}

/* A view that rests shows the page: what changed in place in the last frame is confirmed by seeing it again. */
static rot_status confirm_resting_view(rot_page *page, const rot_frame *frame) {
    if (!page->unconfirmed_change) {
        return ROT_OK;
    }
    rot_part_rec *part = &page->parts[page->last_step.part];
    int32_t x = page->last_step.x;
    int32_t y = page->last_step.y;
    rot_view_quality q = rot_page_view_quality(page);
    bool ref_valid = false;
    rot_status st = rot_page_update_and_prepare_fixed(page, part, x, y, 0, 0, true, &ref_valid, &q.fixed);
    if (st == ROT_OK) {
        rot_page_invalidate_ref_cache(page);
        st = rot_canvas_paint(part->canvas, frame, x, y, &q);
    }
    if (st == ROT_OK) {
        page->unconfirmed_change = false;
        refresh_stats(page);
    }
    return st;
}

static bool shows_last_view(const rot_page *page, uint64_t ha, uint64_t hb) {
    return ha == page->prev_hash_a && hb == page->prev_hash_b && rot_plane_equal(&page->curr_plane, &page->prev_plane);
}

rot_status rot_page_open_plain(const rot_page_config *cfg, rot_page **out) {
    if (out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_page *page = calloc(1, sizeof *page);
    if (page == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    if (cfg != NULL) {
        page->memory_limit = cfg->memory_bytes;
        if (cfg->spill_dir != NULL) {
            page->spill_dir = dup_cstr(cfg->spill_dir);
            if (page->spill_dir == NULL) {
                free(page);
                return ROT_ERR_NO_MEMORY;
            }
        }
    }
    *out = page;
    return ROT_OK;
}

/* Outputs that mirror each other show one view, not two. */
static size_t separate_outputs(const rot_page_config *cfg) {
    if (cfg == NULL || cfg->outputs == NULL || cfg->output_count < 2U || cfg->output_count > ROT_PANES_MAX) {
        return 0U;
    }
    for (size_t i = 0U; i < cfg->output_count; ++i) {
        rot_box a = cfg->outputs[i];
        for (size_t k = 0U; k < i; ++k) {
            rot_box b = cfg->outputs[k];
            if (a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1) {
                return 0U;
            }
        }
    }
    return cfg->output_count;
}

rot_status rot_page_open(const rot_page_config *cfg, rot_page **out) {
    rot_page *page = NULL;
    size_t outputs = separate_outputs(cfg);
    rot_status st = out == NULL ? ROT_ERR_INVALID_ARG : rot_page_open_plain(cfg, &page);
    if (st == ROT_OK) {
        page->has_outputs = outputs > 0U;
        st = rot_panes_open(page->spill_dir, page->memory_limit, outputs > 0U ? cfg->outputs : NULL, outputs,
                            &page->panes);
    }
    if (st != ROT_OK) {
        rot_page_close(page);
        return st;
    }
    *out = page;
    return ROT_OK;
}

static void free_capture_scratch(rot_page *page) {
    close_held(page);
    rot_page_invalidate_ref_cache(page);
    rot_plane_free(&page->curr_plane);
    rot_plane_free(&page->prev_plane);
    rot_plane_free(&page->ref_plane);
    free(page->ref_qual);
    page->ref_qual = NULL;
    free(page->ref_mask);
    page->ref_mask = NULL;
    free(page->view_mask);
    page->view_mask = NULL;
    free(page->period_scratch);
    page->period_scratch = NULL;
    free(page->foot_mask);
    page->foot_mask = NULL;
    free(page->qual_row);
    page->qual_row = NULL;
    free(page->qual_col);
    page->qual_col = NULL;
    free(page->qual_two_row);
    page->qual_two_row = NULL;
    free(page->qual_two_col);
    page->qual_two_col = NULL;
    free(page->cells);
    page->cells = NULL;
    free(page->fixed_cells);
    page->fixed_cells = NULL;
    free(page->refresh_fixed);
    page->refresh_fixed = NULL;
    free(page->cell_scan);
    page->cell_scan = NULL;
    free(page->cell_skipped);
    page->cell_skipped = NULL;
    free(page->cell_looks);
    page->cell_looks = NULL;
    rot_anchors_free(&page->curr_anchors);
    rot_anchor_index_close(page->index);
    page->index = NULL;
    rot_motion_close(page->motion);
    page->motion = NULL;
    page->motion_target_prepared = false;
    page->curr_periods_valid = false;
    page->curr_blank_valid = false;
    rot_crew_close(page->crew);
    page->crew = NULL;
}

static void close_page_parts(rot_page *page) {
    free_capture_scratch(page);
    for (size_t i = 0; i < page->part_count; ++i) {
        rot_canvas_close(page->parts[i].canvas);
    }
    free(page->parts);
    page->parts = NULL;
    page->part_count = 0U;
    page->part_cap = 0U;
}

void rot_page_close(rot_page *page) {
    if (page == NULL) {
        return;
    }
    close_page_parts(page);
    rot_panes_close(page->panes);
    free(page->final_parts);
    free(page->final_part_ids);
    free(page->final_marks);
    free(page->bar_cache);
    free(page->spill_dir);
    free(page);
}

static rot_status add_frame(rot_page *page, const rot_frame *frame, rot_page_step *out) {
    if (page->state == ROT_STATE_EMPTY) {
        return handle_first_frame(page, frame, out);
    }

    page->curr_periods_valid = false;
    page->curr_blank_valid = false;

    uint64_t ha = 0U;
    uint64_t hb = 0U;
    rot_status st = rot_plane_from_frame_hashed(frame, &page->curr_plane, &ha, &hb);
    if (st != ROT_OK) {
        return st;
    }
    if (shows_last_view(page, ha, hb)) {
        st = confirm_resting_view(page, frame);
        if (st != ROT_OK) {
            return st;
        }
        page->stats.frames++;
        if (page->state == ROT_STATE_LOST) {
            page->stats.lost++;
            page->lost_streak++;
            *out = page->last_step;
            return ROT_OK;
        }
        page->stats.same++;
        rot_page_step step = {
            .event = ROT_PAGE_SAME,
            .part = page->last_step.part,
            .x = page->last_step.x,
            .y = page->last_step.y,
            .exact = page->last_step.exact,
        };
        *out = step;
        return ROT_OK;
    }

    page->unconfirmed_change = false;
    const uint8_t *curr_mask = NULL;
    st = rot_page_ensure_view_mask(page, &curr_mask);
    if (st != ROT_OK) {
        return st;
    }

    rot_match_result res = {0};
    st = rot_page_match_parts(page, curr_mask, &res);
    if (st == ROT_OK) {
        if (res.kind == ROT_MATCH_NONE || res.kind == ROT_MATCH_AMBIGUOUS) {
            st = handle_lost_frame(page, frame, curr_mask, res.kind == ROT_MATCH_AMBIGUOUS, ha, hb, out);
        } else if (res.kind == ROT_MATCH_JOIN) {
            st = join_and_place(page, frame, &res, ha, hb, out);
        } else {
            st = place_on_part(page, frame, &res.hits[0], NULL, 0U, ha, hb, out);
        }
    }
    rot_page_match_result_free(&res);
    if (page->motion != NULL && page->motion_target_prepared) {
        rot_motion_clear_target(page->motion);
        page->motion_target_prepared = false;
    }
    return st;
}

/* Until it is known what scrolls, the whole view is followed and watched at the same time. */
static rot_status add_watched_frame(rot_page *page, const rot_frame *frame, rot_page_step *out) {
    rot_panes_state state = ROT_PANES_WATCHING;
    if (page->paned || (page->has_outputs && page->state == ROT_STATE_EMPTY)) {
        rot_status st = rot_panes_add(page->panes, frame, &state, out);
        if (st == ROT_OK && !page->paned) {
            page->paned = true;
            page->state = ROT_STATE_TRACKING;
            page->width = frame->width;
            page->height = frame->height;
        }
        return st;
    }
    rot_status st = add_frame(page, frame, out);
    if (st != ROT_OK || page->panes == NULL || out->event == ROT_PAGE_SAME) {
        return st;
    }
    st = rot_panes_add(page->panes, frame, &state, out);
    if (state == ROT_PANES_FOUND) {
        page->paned = true;
        rot_panes_count_frames(page->panes, page->stats.frames);
        close_page_parts(page);
    } else if (state == ROT_PANES_WHOLE) {
        rot_panes_close(page->panes);
        page->panes = NULL;
    }
    return st;
}

static bool frame_fits(const rot_page *page, const rot_frame *frame) {
    return page != NULL && !page->finished && frame != NULL && frame->pixels != NULL && frame->width > 0U &&
           frame->height > 0U && frame->stride >= (size_t)frame->width * 4U &&
           (page->state == ROT_STATE_EMPTY || (frame->width == page->width && frame->height == page->height));
}

rot_status rot_page_add(rot_page *page, const rot_frame *frame, rot_page_step *out) {
    if (out == NULL || !frame_fits(page, frame)) {
        return ROT_ERR_INVALID_ARG;
    }
    /* A failure can come between two changes that belong together, so the page ends with what it has. */
    if (page->failed == ROT_OK) {
        rot_crew *before = rot_crew_enter(page->crew);
        page->failed = add_watched_frame(page, frame, out);
        rot_crew_enter(before);
    }
    return page->failed;
}

rot_status rot_page_confirm(rot_page *page, const rot_frame *frame) {
    if (!frame_fits(page, frame)) {
        return ROT_ERR_INVALID_ARG;
    }
    if (page->failed == ROT_OK && page->paned) {
        page->failed = rot_panes_confirm(page->panes, frame);
        return page->failed;
    }
    if (page->failed != ROT_OK || !page->unconfirmed_change) {
        return page->failed;
    }
    rot_crew *before = rot_crew_enter(page->crew);
    page->curr_periods_valid = false;
    page->curr_blank_valid = false;
    uint64_t ha = 0U;
    uint64_t hb = 0U;
    page->failed = rot_plane_from_frame_hashed(frame, &page->curr_plane, &ha, &hb);
    if (page->failed == ROT_OK && shows_last_view(page, ha, hb)) {
        page->failed = confirm_resting_view(page, frame);
    }
    rot_crew_enter(before);
    return page->failed;
}

rot_page_stats rot_page_statistics(const rot_page *page) {
    if (page == NULL) {
        return (rot_page_stats){0};
    }
    return page->paned ? rot_panes_statistics(page->panes) : page->stats;
}

void rot_page_live_info(const rot_page *page, rot_page_live *out) {
    if (out == NULL) {
        return;
    }
    *out = (rot_page_live){0};
    if (page == NULL) {
        return;
    }
    if (page->paned) {
        rot_panes_live_info(page->panes, out);
        return;
    }
    uint32_t alive = 0U;
    for (size_t i = 0U; i < page->part_count; ++i) {
        if (page->parts[i].alive) {
            alive++;
        }
    }
    out->parts = alive;
    out->state = page->state;
    out->unconfirmed = page->unconfirmed_change;
    if (page->active_part < page->part_count && page->parts[page->active_part].alive &&
        page->parts[page->active_part].canvas != NULL) {
        rot_box b = {0};
        if (rot_canvas_bounds(page->parts[page->active_part].canvas, &b)) {
            int64_t pw = (int64_t)b.x1 - (int64_t)b.x0;
            int64_t ph = (int64_t)b.y1 - (int64_t)b.y0;
            if (pw > 0 && pw <= UINT32_MAX) {
                out->active_width = (uint32_t)pw;
            }
            if (ph > 0 && ph <= UINT32_MAX) {
                out->active_height = (uint32_t)ph;
            }
        }
    }
}

static rot_status part_has_unseen(rot_page *page, const rot_part_rec *part, rot_box bounds, bool *out_unseen) {
    if (part->full_rect && !part->averaged && part->cov.x0 == bounds.x0 && part->cov.y0 == bounds.y0 &&
        part->cov.x1 == bounds.x1 && part->cov.y1 == bounds.y1) {
        *out_unseen = false;
        return ROT_OK;
    }

    rot_page_invalidate_ref_cache(page);
    for (int64_t y = bounds.y0; y < bounds.y1; y += page->height) {
        int32_t bh = (int32_t)(bounds.y1 - y < page->height ? bounds.y1 - y : page->height);
        for (int64_t x = bounds.x0; x < bounds.x1; x += page->width) {
            int32_t bw = (int32_t)(bounds.x1 - x < page->width ? bounds.x1 - x : page->width);
            rot_box tile = {(int32_t)x, (int32_t)y, (int32_t)x + bw, (int32_t)y + bh};
            rot_status st = rot_canvas_read_luma(part->canvas, tile, page->ref_plane.luma, page->ref_qual, (size_t)bw);
            if (st != ROT_OK) {
                return st;
            }
            size_t n = (size_t)bw * (size_t)bh;
            if (memchr(page->ref_qual, 0, n) != NULL) {
                *out_unseen = true;
                return ROT_OK;
            }
        }
    }
    *out_unseen = false;
    return ROT_OK;
}

static rot_status ensure_bar_cache(rot_page *page, uint32_t part_idx) {
    if (page->bar_cache != NULL && page->bar_cache_break == part_idx) {
        return ROT_OK;
    }
    uint32_t bar_h = page->final_parts[part_idx].mark_height;
    size_t row_bytes = (size_t)page->final_width * 4U;
    if ((size_t)bar_h > SIZE_MAX / row_bytes) {
        return ROT_ERR_OVERFLOW;
    }
    size_t need = (size_t)bar_h * row_bytes;
    if (need > page->bar_cache_bytes) {
        uint8_t *buf = malloc(need);
        if (buf == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        free(page->bar_cache);
        page->bar_cache = buf;
        page->bar_cache_bytes = need;
    }
    rot_status st =
        rot_mark_draw(&page->final_marks[part_idx], page->final_width, page->final_scale, page->bar_cache, row_bytes);
    if (st != ROT_OK) {
        page->bar_cache_break = 0U;
        return st;
    }
    page->bar_cache_break = part_idx;
    return ROT_OK;
}

static rot_status read_bar_rows(rot_page *page, uint32_t part_idx, uint32_t seg_y0, uint32_t seg_rows, uint8_t *dst,
                                size_t stride) {
    const rot_page_part *fp = &page->final_parts[part_idx];
    if (seg_y0 == fp->mark_y && seg_rows == fp->mark_height) {
        return rot_mark_draw(&page->final_marks[part_idx], page->final_width, page->final_scale, dst, stride);
    }
    rot_status st = ensure_bar_cache(page, part_idx);
    if (st != ROT_OK) {
        return st;
    }
    size_t row_bytes = (size_t)page->final_width * 4U;
    uint32_t off = seg_y0 - fp->mark_y;
    for (uint32_t r = 0U; r < seg_rows; ++r) {
        memcpy(dst + (size_t)r * stride, page->bar_cache + (size_t)(off + r) * row_bytes, row_bytes);
    }
    return ROT_OK;
}

static rot_status read_part_rows(rot_page *page, uint32_t part_idx, uint32_t seg_y0, uint32_t seg_rows, uint8_t *dst,
                                 size_t stride) {
    const rot_page_part *fp = &page->final_parts[part_idx];
    rot_part_rec *rec = &page->parts[page->final_part_ids[part_idx]];
    uint32_t pw = (uint32_t)((int64_t)fp->bounds.x1 - (int64_t)fp->bounds.x0);
    int64_t ly0_64 = (int64_t)fp->bounds.y0 + (int64_t)(seg_y0 - fp->y_start);
    int64_t ly1_64 = ly0_64 + (int64_t)seg_rows;
    if (ly0_64 < INT32_MIN || ly1_64 > INT32_MAX || ly0_64 > ly1_64) {
        return ROT_ERR_OVERFLOW;
    }
    rot_box box = {
        .x0 = fp->bounds.x0,
        .y0 = (int32_t)ly0_64,
        .x1 = fp->bounds.x1,
        .y1 = (int32_t)ly1_64,
    };
    rot_status st = rot_canvas_read(rec->canvas, box, dst, stride);
    if (st != ROT_OK) {
        return st;
    }
    if (pw < page->final_width) {
        size_t pad_off = (size_t)pw * 4U;
        size_t pad_bytes = (size_t)(page->final_width - pw) * 4U;
        for (uint32_t r = 0U; r < seg_rows; ++r) {
            memset(dst + (size_t)r * stride + pad_off, 0, pad_bytes);
        }
    }
    return ROT_OK;
}

static rot_status page_row_read(void *context, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    rot_page *page = context;
    if (page == NULL || !page->finished) {
        return ROT_ERR_INVALID_ARG;
    }
    if (y > page->final_height || rows > page->final_height - y) {
        return ROT_ERR_INVALID_ARG;
    }
    if (rows == 0U) {
        return ROT_OK;
    }
    if (rgba == NULL || stride < (size_t)page->final_width * 4U) {
        return ROT_ERR_INVALID_ARG;
    }

    uint32_t cur = y;
    uint32_t end = y + rows;
    for (size_t i = 0U; i < page->final_count && cur < end; ++i) {
        const rot_page_part *fp = &page->final_parts[i];
        if (fp->mark_height > 0U && cur < fp->mark_y + fp->mark_height) {
            uint32_t m_end = fp->mark_y + fp->mark_height;
            if (cur >= fp->mark_y) {
                uint32_t seg_end = end < m_end ? end : m_end;
                uint32_t seg_rows = seg_end - cur;
                uint8_t *dst = rgba + (size_t)(cur - y) * stride;
                rot_status st = read_bar_rows(page, (uint32_t)i, cur, seg_rows, dst, stride);
                if (st != ROT_OK) {
                    return st;
                }
                cur = seg_end;
                if (cur >= end) {
                    break;
                }
            }
        }
        uint32_t ph = (uint32_t)((int64_t)fp->bounds.y1 - (int64_t)fp->bounds.y0);
        uint32_t p_end = fp->y_start + ph;
        if (cur >= fp->y_start && cur < p_end) {
            uint32_t seg_end = end < p_end ? end : p_end;
            uint32_t seg_rows = seg_end - cur;
            uint8_t *dst = rgba + (size_t)(cur - y) * stride;
            rot_status st = read_part_rows(page, (uint32_t)i, cur, seg_rows, dst, stride);
            if (st != ROT_OK) {
                return st;
            }
            cur = seg_end;
        }
    }
    return ROT_OK;
}

static rot_status collect_final_parts(const rot_page *page, rot_page_part *fparts, uint32_t *fids,
                                      uint32_t *out_width) {
    uint32_t total_w = 0U;
    size_t idx = 0U;
    for (size_t i = 0U; i < page->part_count; ++i) {
        if (!page->parts[i].alive) {
            continue;
        }
        rot_box b = {0};
        if (!rot_canvas_bounds(page->parts[i].canvas, &b)) {
            return ROT_ERR_EMPTY;
        }
        int64_t pw64 = (int64_t)b.x1 - (int64_t)b.x0;
        int64_t ph64 = (int64_t)b.y1 - (int64_t)b.y0;
        if (pw64 <= 0 || ph64 <= 0 || pw64 > UINT32_MAX || ph64 > UINT32_MAX) {
            return ROT_ERR_OVERFLOW;
        }
        uint32_t pw = (uint32_t)pw64;
        if (pw > total_w) {
            total_w = pw;
        }
        fparts[idx] = (rot_page_part){
            .bounds = b,
            .averaged = page->parts[i].averaged,
            .lost_before = page->parts[i].lost_before,
        };
        fids[idx] = (uint32_t)i;
        idx++;
    }
    *out_width = total_w;
    return ROT_OK;
}

static rot_status layout_final_parts(rot_page *page, rot_page_part *fparts, const uint32_t *fids, rot_mark *fmarks,
                                     size_t alive, uint32_t total_w, bool marks, double scale, uint32_t *out_height,
                                     bool *out_has_unseen) {
    uint32_t break_count = alive > 1U ? (uint32_t)(alive - 1U) : 0U;
    uint32_t bar_h = (marks && break_count > 0U) ? rot_mark_height(total_w, scale) : 0U;
    uint64_t cur_y = 0U;
    uint64_t rows_above = 0U;
    bool has_unseen = false;

    for (size_t i = 0U; i < alive; ++i) {
        if (i > 0U && marks && bar_h > 0U) {
            if (cur_y > UINT32_MAX - bar_h) {
                return ROT_ERR_OVERFLOW;
            }
            fparts[i].mark_y = (uint32_t)cur_y;
            fparts[i].mark_height = bar_h;
            fmarks[i] = (rot_mark){
                .break_number = (uint32_t)i,
                .break_count = break_count,
                .lost_frames = fparts[i].lost_before,
                .rows_above = (uint32_t)rows_above,
            };
            cur_y += bar_h;
        }
        uint32_t pw = (uint32_t)((int64_t)fparts[i].bounds.x1 - (int64_t)fparts[i].bounds.x0);
        uint32_t ph = (uint32_t)((int64_t)fparts[i].bounds.y1 - (int64_t)fparts[i].bounds.y0);
        if (cur_y > UINT32_MAX - ph || rows_above > UINT32_MAX - ph) {
            return ROT_ERR_OVERFLOW;
        }
        fparts[i].y_start = (uint32_t)cur_y;
        cur_y += ph;
        rows_above += ph;
        if (pw < total_w) {
            has_unseen = true;
        }
        if (!has_unseen) {
            rot_status st = part_has_unseen(page, &page->parts[fids[i]], fparts[i].bounds, &has_unseen);
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    *out_height = (uint32_t)cur_y;
    *out_has_unseen = has_unseen;
    return ROT_OK;
}

rot_status rot_page_finish(rot_page *page, bool marks, double scale, rot_row_source *out_source) {
    if (page == NULL || out_source == NULL || page->finished) {
        return ROT_ERR_INVALID_ARG;
    }
    if (marks && (!(scale > 0.0) || !isfinite(scale))) {
        return ROT_ERR_INVALID_ARG;
    }
    if (page->panes != NULL) {
        rot_panes_state state = ROT_PANES_WATCHING;
        rot_status st = rot_panes_settle(page->panes, &state);
        if (st != ROT_OK) {
            return st;
        }
        if (state == ROT_PANES_FOUND) {
            if (!page->paned) {
                rot_panes_count_frames(page->panes, page->stats.frames);
            }
            page->paned = true;
            close_page_parts(page);
            page->finished = true;
            return rot_panes_finish(page->panes, marks, scale, out_source);
        }
        rot_panes_close(page->panes);
        page->panes = NULL;
    }

    size_t alive = 0U;
    for (size_t i = 0U; i < page->part_count; ++i) {
        if (page->parts[i].alive) {
            alive++;
        }
    }
    if (alive == 0U) {
        return ROT_ERR_EMPTY;
    }

    rot_page_part *fparts = calloc(alive, sizeof *fparts);
    uint32_t *fids = calloc(alive, sizeof *fids);
    rot_mark *fmarks = calloc(alive, sizeof *fmarks);
    if (fparts == NULL || fids == NULL || fmarks == NULL) {
        free(fparts);
        free(fids);
        free(fmarks);
        return ROT_ERR_NO_MEMORY;
    }

    uint32_t total_w = 0U;
    uint32_t total_h = 0U;
    bool has_unseen = false;
    rot_status st = collect_final_parts(page, fparts, fids, &total_w);
    if (st == ROT_OK) {
        st = layout_final_parts(page, fparts, fids, fmarks, alive, total_w, marks, scale, &total_h, &has_unseen);
    }
    if (st != ROT_OK) {
        free(fparts);
        free(fids);
        free(fmarks);
        return st;
    }

    refresh_stats(page);
    free_capture_scratch(page);

    /* Shrink resident tiles to one row per alive part for export headroom; ignore spill errors on ENOSPC. */
    const size_t tile_bytes = (size_t)ROT_CANVAS_TILE * (size_t)ROT_CANVAS_TILE * 4U;
    for (size_t i = 0U; i < alive; ++i) {
        rot_part_rec *rec = &page->parts[fids[i]];
        uint32_t pw = (uint32_t)((int64_t)fparts[i].bounds.x1 - (int64_t)fparts[i].bounds.x0);
        size_t row_tiles = ((size_t)pw + ROT_CANVAS_TILE - 1U) / ROT_CANVAS_TILE + 1U;
        size_t row_budget = row_tiles <= SIZE_MAX / tile_bytes ? row_tiles * tile_bytes : SIZE_MAX;
        if (rot_canvas_set_memory_budget(rec->canvas, row_budget) == ROT_OK) {
            (void)rot_canvas_write_resident(rec->canvas);
        }
    }
    refresh_stats(page);

    page->final_parts = fparts;
    page->final_part_ids = fids;
    page->final_marks = fmarks;
    page->final_count = alive;
    page->final_width = total_w;
    page->final_height = total_h;
    page->final_has_unseen = has_unseen;
    page->final_use_marks = marks;
    page->final_scale = scale;
    page->finished = true;

    *out_source = (rot_row_source){
        .width = page->final_width,
        .height = page->final_height,
        .has_unseen = page->final_has_unseen,
        .context = page,
        .read = page_row_read,
    };
    return ROT_OK;
}

const rot_page_part *rot_page_parts(const rot_page *page, size_t *out_count) {
    if (out_count == NULL) {
        return NULL;
    }
    if (page == NULL || !page->finished) {
        *out_count = 0U;
        return NULL;
    }
    if (page->paned) {
        return rot_panes_parts(page->panes, out_count);
    }
    *out_count = page->final_count;
    return page->final_parts;
}
