#include "engine/page_internal.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static char *dup_cstr(const char *s) {
    size_t len = strlen(s) + 1U;
    char *copy = malloc(len);
    if (copy != NULL) {
        memcpy(copy, s, len);
    }
    return copy;
}

ROT_PAGE_AVX2
static void hash_frame_rgb(const rot_frame *frame, uint64_t *out_a, uint64_t *out_b) {
    uint64_t ha = UINT64_C(0xcbf29ce484222325);
    uint64_t hb = UINT64_C(0x9e3779b97f4a7c15);
    for (uint32_t y = 0; y < frame->height; ++y) {
        const uint8_t *row = frame->pixels + (size_t)y * frame->stride;
        uint64_t rsum = 0U;
        uint64_t rxor = 0U;
        for (uint32_t x = 0; x < frame->width; ++x) {
            const uint8_t *p = row + (size_t)x * 4U;
            uint32_t r = frame->bgr ? p[2] : p[0];
            uint32_t g = p[1];
            uint32_t b = frame->bgr ? p[0] : p[2];
            uint32_t rgb = r | (g << 8) | (b << 16);
            rsum += (uint64_t)rgb * ((uint64_t)(x & 255U) + 1U);
            rxor ^= (uint64_t)rgb << ((x & 7U) * 5U);
        }
        ha = (ha ^ rsum) * UINT64_C(0x100000001b3);
        hb = (hb ^ rxor ^ ((uint64_t)y << 32)) * UINT64_C(0xbf58476d1ce4e5b9);
    }
    *out_a = ha;
    *out_b = hb;
}

static void close_held(rot_page *page) {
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
    if (page->ref_mask != NULL) {
        mem += plane_sz;
    }
    if (page->view_mask != NULL) {
        mem += plane_sz;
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
        mem += 3U * plane_sz;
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
    size_t plane_sz = (size_t)width * (size_t)height;
    size_t target = page->memory_limit;
    if (target == 0U) {
        size_t scaled = plane_sz * 14U;
        size_t floor_mem = 12U * 1024U * 1024U;
        size_t cap_mem = 52U * 1024U * 1024U;
        target = scaled < floor_mem ? floor_mem : (scaled > cap_mem ? cap_mem : scaled);
    }
    size_t overhead = plane_sz * 8U;
    size_t avail = target > overhead ? target - overhead : 2U * 1024U * 1024U;
    size_t idx = avail / 4U;
    if (idx > 6U * 1024U * 1024U) {
        idx = 6U * 1024U * 1024U;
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
}

static_assert(SIZE_MAX / 4U >= UINT32_MAX, "size_t holds 4 * uint32_t");

static rot_status init_geometry(rot_page *page, uint32_t width, uint32_t height) {
    if ((size_t)width > SIZE_MAX / (size_t)height) {
        return ROT_ERR_OVERFLOW;
    }
    size_t pixels = (size_t)width * (size_t)height;
    page->width = width;
    page->height = height;
    page->cells_w = (width + ROT_FIXED_CELL - 1U) / ROT_FIXED_CELL;
    page->cells_h = (height + ROT_FIXED_CELL - 1U) / ROT_FIXED_CELL;
    page->cell_count = (size_t)page->cells_w * (size_t)page->cells_h;
    compute_budgets(page, width, height);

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

    page->ref_mask = malloc(pixels);
    page->qual_row = malloc(height);
    page->qual_col = malloc(width);
    page->qual_two_row = malloc(height);
    page->qual_two_col = malloc(width);
    page->cells = calloc(page->cell_count, sizeof *page->cells);
    page->fixed_cells = calloc(page->cell_count, 1U);
    page->refresh_fixed = malloc(page->cell_count);
    if (page->ref_mask == NULL || page->qual_row == NULL || page->qual_col == NULL || page->qual_two_row == NULL ||
        page->qual_two_col == NULL || page->cells == NULL || page->fixed_cells == NULL || page->refresh_fixed == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    rot_page_build_ramps(page);
    return rot_anchor_index_open(page->index_budget, &page->index);
}

static size_t warm_budget_for_active(const rot_page *page) {
    size_t cold_count = 0U;
    for (size_t i = 0; i < page->part_count; ++i) {
        if (page->parts[i].alive && !page->parts[i].warm) {
            cold_count++;
        }
    }
    size_t reserved = cold_count * ROT_COLD_CANVAS_BYTES;
    if (page->canvas_budget > reserved + 2U * ROT_COLD_CANVAS_BYTES) {
        return page->canvas_budget - reserved;
    }
    return ROT_COLD_CANVAS_BYTES;
}

static rot_status recache_part_canvas(rot_page *page, rot_part_rec *part, size_t budget, bool warm) {
    if (part->warm == warm) {
        return ROT_OK;
    }
    rot_canvas_config ccfg = {
        .memory_bytes = budget,
        .spill_dir = page->spill_dir,
    };
    rot_canvas *replacement = NULL;
    rot_status st = rot_canvas_open(&ccfg, &replacement);
    if (st != ROT_OK) {
        return st;
    }
    st = rot_canvas_merge(replacement, part->canvas, 0, 0);
    if (st != ROT_OK) {
        rot_canvas_close(replacement);
        return st;
    }
    rot_canvas_close(part->canvas);
    part->canvas = replacement;
    part->warm = warm;
    return ROT_OK;
}

static rot_status activate_part(rot_page *page, uint32_t target_id) {
    for (size_t i = 0; i < page->part_count; ++i) {
        if (page->parts[i].alive && page->parts[i].warm && i != target_id) {
            (void)recache_part_canvas(page, &page->parts[i], ROT_COLD_CANVAS_BYTES, false);
        }
    }
    if (target_id < page->part_count && page->parts[target_id].alive && !page->parts[target_id].warm) {
        (void)recache_part_canvas(page, &page->parts[target_id], warm_budget_for_active(page), true);
    }
    page->active_part = target_id;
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
        bool is_jump = fabs(dx) >= (double)w * 0.65 || fabs(dy) >= (double)h * 0.65;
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
    rot_plane_from_frame(frame, &page->curr_plane);
    uint64_t ha = 0U;
    uint64_t hb = 0U;
    hash_frame_rgb(frame, &ha, &hb);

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
        st = rot_anchors_find(&page->curr_plane, NULL, &page->curr_anchors);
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
    if (st == ROT_OK) {
        st = rot_anchors_find(&page->curr_plane, curr_mask, &page->curr_anchors);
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
    return ROT_OK;
}

static rot_status promote_held_to_part(rot_page *page, const rot_frame *frame, const rot_match_hit *hit,
                                       const uint8_t *curr_mask, uint64_t ha, uint64_t hb, rot_page_step *out) {
    for (size_t i = 0; i < page->part_count; ++i) {
        if (page->parts[i].alive && page->parts[i].warm) {
            (void)recache_part_canvas(page, &page->parts[i], ROT_COLD_CANVAS_BYTES, false);
        }
    }

    rot_canvas_config ccfg = {
        .memory_bytes = warm_budget_for_active(page),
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
        if (rot_page_read_ref(page, page->held_canvas, 0, 0) == ROT_OK) {
            rot_anchor_list held_list = {0};
            if (rot_anchors_find(&page->ref_plane, curr_mask, &held_list) == ROT_OK) {
                (void)rot_anchor_index_add(page->index, &held_list, new_id, 0, 0);
            }
            rot_anchors_free(&held_list);
        }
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
    rot_page_record_recent(part, 0, 0);
    if (page->held_x != 0 || page->held_y != 0) {
        rot_page_record_recent(part, page->held_x, page->held_y);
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
    bool blank = !ambiguous && rot_page_plane_is_blank(&page->curr_plane, curr_mask);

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
                return promote_held_to_part(page, frame, &hit, curr_mask, ha, hb, out);
            }
            rot_view_quality q = rot_page_view_quality(page);
            st = hit.exact ? rot_canvas_paint(page->held_canvas, frame, hit.x, hit.y, &q)
                           : rot_canvas_blend(page->held_canvas, frame, hit.fx, hit.fy, &q);
            if (st != ROT_OK) {
                return st;
            }
            if (hit.exact) {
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

static rot_status apply_joins(rot_page *page, const rot_match_result *res, rot_match_hit *out_keep, bool *out_joined) {
    size_t keep_idx = 0U;
    for (size_t i = 1U; i < res->hit_count; ++i) {
        if (res->hits[i].part < res->hits[keep_idx].part) {
            keep_idx = i;
        }
    }
    rot_match_hit keep_hit = res->hits[keep_idx];
    rot_part_rec *keep = &page->parts[keep_hit.part];
    bool joined_any = false;

    for (size_t i = 0U; i < res->hit_count; ++i) {
        if (i == keep_idx) {
            continue;
        }
        rot_match_hit dh = res->hits[i];
        rot_part_rec *drop = &page->parts[dh.part];
        int32_t dx = (int32_t)llround(keep_hit.fx - dh.fx);
        int32_t dy = (int32_t)llround(keep_hit.fy - dh.fy);
        bool overlap_ok = true;
        rot_status st = rot_page_verify_join_overlap(page, keep, drop, dx, dy, &overlap_ok);
        if (st != ROT_OK) {
            return st;
        }
        if (!overlap_ok) {
            continue;
        }
        st = activate_part(page, keep->id);
        if (st != ROT_OK) {
            return st;
        }
        st = rot_canvas_merge(keep->canvas, drop->canvas, dx, dy);
        if (st != ROT_OK) {
            return st;
        }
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
        joined_any = true;
    }

    *out_keep = keep_hit;
    *out_joined = joined_any;
    return ROT_OK;
}

static rot_status place_on_part(rot_page *page, const rot_frame *frame, const rot_match_hit *hit, bool joined,
                                uint64_t ha, uint64_t hb, rot_page_step *out) {
    bool same_part =
        (page->state == ROT_STATE_TRACKING && page->prev_same_part && hit->part == page->active_part && !joined);
    rot_status st = activate_part(page, hit->part);
    if (st != ROT_OK) {
        return st;
    }
    rot_part_rec *part = &page->parts[hit->part];
    int32_t dx = same_part ? hit->x - part->last_x : 0;
    int32_t dy = same_part ? hit->y - part->last_y : 0;

    bool ref_valid = false;
    const uint8_t *paint_fixed = page->fixed_count > 0U ? page->fixed_cells : NULL;
    if (same_part) {
        st = rot_page_update_fixed(page, part, hit->x, hit->y, hit->exact, &ref_valid);
        if (st != ROT_OK) {
            return st;
        }
        if (hit->exact) {
            st = rot_page_prepare_exact_paint(page, part, hit->x, hit->y, dx, dy, &ref_valid, &paint_fixed);
            if (st != ROT_OK) {
                return st;
            }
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
    st = hit->exact ? rot_canvas_paint(part->canvas, frame, hit->x, hit->y, &q)
                    : rot_canvas_blend(part->canvas, frame, hit->fx, hit->fy, &q);
    if (st != ROT_OK) {
        return st;
    }

    if (same_part && hit->exact) {
        st = rot_page_refresh_frontier_fixed(page, part, frame, hit->x, hit->y, dx, dy, ref_valid);
        if (st != ROT_OK) {
            return st;
        }
    }

    if (hit->exact) {
        const uint8_t *mask = NULL;
        if (page->view_mask_dirty) {
            st = rot_page_ensure_view_mask(page, &mask);
            if (st == ROT_OK) {
                st = rot_anchors_find(&page->curr_plane, mask, &page->curr_anchors);
            }
            if (st != ROT_OK) {
                return st;
            }
        }
        st = rot_anchor_index_add(page->index, &page->curr_anchors, hit->part, hit->x, hit->y);
        if (st != ROT_OK) {
            return st;
        }
    }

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
    *out = step;
    return ROT_OK;
}

rot_status rot_page_open(const rot_page_config *cfg, rot_page **out) {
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

static void free_capture_scratch(rot_page *page) {
    close_held(page);
    rot_plane_free(&page->curr_plane);
    rot_plane_free(&page->prev_plane);
    rot_plane_free(&page->ref_plane);
    free(page->ref_mask);
    page->ref_mask = NULL;
    free(page->view_mask);
    page->view_mask = NULL;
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
    rot_anchors_free(&page->curr_anchors);
    rot_anchor_index_close(page->index);
    page->index = NULL;
    rot_motion_close(page->motion);
    page->motion = NULL;
}

void rot_page_close(rot_page *page) {
    if (page == NULL) {
        return;
    }
    free_capture_scratch(page);
    for (size_t i = 0; i < page->part_count; ++i) {
        rot_canvas_close(page->parts[i].canvas);
    }
    free(page->parts);
    free(page->final_parts);
    free(page->final_part_ids);
    free(page->final_marks);
    free(page->bar_cache);
    free(page->spill_dir);
    free(page);
}

rot_status rot_page_add(rot_page *page, const rot_frame *frame, rot_page_step *out) {
    if (page == NULL || frame == NULL || out == NULL || page->finished) {
        return ROT_ERR_INVALID_ARG;
    }
    if (frame->pixels == NULL || frame->width == 0U || frame->height == 0U) {
        return ROT_ERR_INVALID_ARG;
    }
    if (frame->stride < (size_t)frame->width * 4U) {
        return ROT_ERR_INVALID_ARG;
    }
    if (page->state == ROT_STATE_EMPTY) {
        return handle_first_frame(page, frame, out);
    }
    if (frame->width != page->width || frame->height != page->height) {
        return ROT_ERR_INVALID_ARG;
    }

    rot_plane_from_frame(frame, &page->curr_plane);
    uint64_t ha = 0U;
    uint64_t hb = 0U;
    if (rot_plane_equal(&page->curr_plane, &page->prev_plane)) {
        hash_frame_rgb(frame, &ha, &hb);
        if (ha == page->prev_hash_a && hb == page->prev_hash_b) {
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
    } else {
        hash_frame_rgb(frame, &ha, &hb);
    }

    const uint8_t *curr_mask = NULL;
    rot_status st = rot_page_ensure_view_mask(page, &curr_mask);
    if (st != ROT_OK) {
        return st;
    }

    rot_match_result res = {0};
    st = rot_page_match_parts(page, curr_mask, &res);
    if (st != ROT_OK) {
        return st;
    }

    if (res.kind == ROT_MATCH_NONE || res.kind == ROT_MATCH_AMBIGUOUS) {
        return handle_lost_frame(page, frame, curr_mask, res.kind == ROT_MATCH_AMBIGUOUS, ha, hb, out);
    }
    if (res.kind == ROT_MATCH_JOIN) {
        rot_match_hit keep_hit = {0};
        bool joined = false;
        st = apply_joins(page, &res, &keep_hit, &joined);
        if (st != ROT_OK) {
            return st;
        }
        return place_on_part(page, frame, &keep_hit, joined, ha, hb, out);
    }
    return place_on_part(page, frame, &res.hits[0], false, ha, hb, out);
}

rot_page_stats rot_page_statistics(const rot_page *page) {
    if (page == NULL) {
        return (rot_page_stats){0};
    }
    return page->stats;
}

static rot_status part_has_unseen(rot_page *page, const rot_part_rec *part, rot_box bounds, bool *out_unseen) {
    if (part->full_rect && !part->averaged && part->cov.x0 == bounds.x0 && part->cov.y0 == bounds.y0 &&
        part->cov.x1 == bounds.x1 && part->cov.y1 == bounds.y1) {
        *out_unseen = false;
        return ROT_OK;
    }

    for (int64_t y = bounds.y0; y < bounds.y1; y += page->height) {
        int32_t bh = (int32_t)(bounds.y1 - y < page->height ? bounds.y1 - y : page->height);
        for (int64_t x = bounds.x0; x < bounds.x1; x += page->width) {
            int32_t bw = (int32_t)(bounds.x1 - x < page->width ? bounds.x1 - x : page->width);
            rot_box tile = {(int32_t)x, (int32_t)y, (int32_t)x + bw, (int32_t)y + bh};
            rot_status st = rot_canvas_read_luma(part->canvas, tile, page->ref_plane.luma, page->ref_mask, (size_t)bw);
            if (st != ROT_OK) {
                return st;
            }
            size_t n = (size_t)bw * (size_t)bh;
            if (memchr(page->ref_mask, 0, n) != NULL) {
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
    int32_t ly0 = (int32_t)((int64_t)fp->bounds.y0 + (int64_t)(seg_y0 - fp->y_start));
    rot_box box = {
        .x0 = fp->bounds.x0,
        .y0 = ly0,
        .x1 = fp->bounds.x1,
        .y1 = ly0 + (int32_t)seg_rows,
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
    *out_count = page->final_count;
    return page->final_parts;
}
