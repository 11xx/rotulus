#define _DEFAULT_SOURCE

#include "engine/writer.h"
#include "engine/writer_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    STRIP_MIN_HEIGHT = 64,
    STRIP_SEARCH_WINDOW = 280,
    STRIP_FALLBACK_OVERLAP = 64,
    STRIP_VAR_WINDOW_MAX = 2400,
    STRIP_BAND_TARGET_BYTES = 1024 * 1024,
};

typedef struct strip_scratch {
    uint32_t x0;
    uint32_t inner_w;
    uint32_t band_rows;
    uint8_t *rgba_band;
    double *col_sum;
    double *col_sum_sq;
    bool *dyn_edge;
    bool *quiet_rows;
} strip_scratch;

static uint32_t pixel_luma_white_x256(const uint8_t *rgba, bool has_unseen) {
    uint32_t r = rgba[0];
    uint32_t g = rgba[1];
    uint32_t b = rgba[2];
    if (has_unseen) {
        uint32_t a = rgba[3];
        if (a == 0U) {
            return 255U * 256U;
        }
        if (a < 255U) {
            uint32_t inv = 255U - a;
            r = (r * a + 255U * inv + 127U) / 255U;
            g = (g * a + 255U * inv + 127U) / 255U;
            b = (b * a + 255U * inv + 127U) / 255U;
        }
    }
    return r * 77U + g * 150U + b * 29U;
}

static rot_status ensure_directory(const char *path) {
    struct stat sb;
    if (stat(path, &sb) == 0) {
        return S_ISDIR(sb.st_mode) ? ROT_OK : ROT_ERR_IO;
    }
    size_t len = strlen(path);
    char *buf = malloc(len + 1U);
    if (buf == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    memcpy(buf, path, len + 1U);
    for (size_t i = 1U; i < len; ++i) {
        if (buf[i] == '/') {
            buf[i] = '\0';
            if (mkdir(buf, 0755) != 0 && errno != EEXIST) {
                int err = errno;
                free(buf);
                return (err == ENOSPC || err == EDQUOT) ? ROT_ERR_NO_SPACE : ROT_ERR_IO;
            }
            buf[i] = '/';
        }
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST) {
        int err = errno;
        free(buf);
        return (err == ENOSPC || err == EDQUOT) ? ROT_ERR_NO_SPACE : ROT_ERR_IO;
    }
    free(buf);
    if (stat(path, &sb) != 0 || !S_ISDIR(sb.st_mode)) {
        return ROT_ERR_IO;
    }
    return ROT_OK;
}

static rot_status scratch_alloc(uint32_t width, uint32_t window, strip_scratch *out) {
    uint32_t margin = (width >= 40U) ? ((width / 20U < 4U) ? width / 20U : 4U) : 0U;
    uint32_t x0 = margin;
    uint32_t inner_w = width - 2U * margin;
    if (inner_w <= 1U) {
        x0 = 0U;
        inner_w = width;
    }
    size_t row_bytes = (size_t)width * 4U;
    uint32_t band_rows = (row_bytes >= STRIP_BAND_TARGET_BYTES) ? 1U : (uint32_t)(STRIP_BAND_TARGET_BYTES / row_bytes);
    if (band_rows > 64U) {
        band_rows = 64U;
    }

    strip_scratch s = {
        .x0 = x0,
        .inner_w = inner_w,
        .band_rows = band_rows,
        .rgba_band = malloc((size_t)band_rows * row_bytes),
        .col_sum = (inner_w > 1U) ? calloc(inner_w, sizeof *s.col_sum) : NULL,
        .col_sum_sq = (inner_w > 1U) ? calloc(inner_w, sizeof *s.col_sum_sq) : NULL,
        .dyn_edge = (inner_w > 1U) ? calloc(inner_w - 1U, sizeof *s.dyn_edge) : NULL,
        .quiet_rows = (window > 0U) ? calloc(window, sizeof *s.quiet_rows) : NULL,
    };
    if (s.rgba_band == NULL || (inner_w > 1U && (s.col_sum == NULL || s.col_sum_sq == NULL || s.dyn_edge == NULL)) ||
        (window > 0U && s.quiet_rows == NULL)) {
        free(s.rgba_band);
        free(s.col_sum);
        free(s.col_sum_sq);
        free(s.dyn_edge);
        free(s.quiet_rows);
        return ROT_ERR_NO_MEMORY;
    }
    *out = s;
    return ROT_OK;
}

static void scratch_free(strip_scratch *s) {
    free(s->rgba_band);
    free(s->col_sum);
    free(s->col_sum_sq);
    free(s->dyn_edge);
    free(s->quiet_rows);
    *s = (strip_scratch){0};
}

static rot_status compute_dynamic_edges(const rot_row_source *source, strip_scratch *s, uint32_t y0, uint32_t y1,
                                        uint32_t *out_active) {
    memset(s->col_sum, 0, (size_t)s->inner_w * sizeof *s->col_sum);
    memset(s->col_sum_sq, 0, (size_t)s->inner_w * sizeof *s->col_sum_sq);

    size_t stride = (size_t)source->width * 4U;
    uint32_t y = y0;
    while (y < y1) {
        uint32_t n = (y1 - y < s->band_rows) ? (y1 - y) : s->band_rows;
        rot_status st = source->read(source->context, y, n, s->rgba_band, stride);
        if (st != ROT_OK) {
            return st;
        }
        for (uint32_t r = 0; r < n; ++r) {
            const uint8_t *row = s->rgba_band + (size_t)r * stride;
            for (uint32_t i = 0; i < s->inner_w; ++i) {
                double v = (double)pixel_luma_white_x256(row + (size_t)(s->x0 + i) * 4U, source->has_unseen) / 256.0;
                s->col_sum[i] += v;
                s->col_sum_sq[i] += v * v;
            }
        }
        y += n;
    }

    uint32_t active = 0;
    double inv_h = 1.0 / (double)(y1 - y0);
    for (uint32_t i = 0; i + 1U < s->inner_w; ++i) {
        double mean_a = s->col_sum[i] * inv_h;
        double var_a = s->col_sum_sq[i] * inv_h - mean_a * mean_a;
        double mean_b = s->col_sum[i + 1U] * inv_h;
        double var_b = s->col_sum_sq[i + 1U] * inv_h - mean_b * mean_b;
        bool dyn = (var_a >= 1.0 && var_b >= 1.0);
        s->dyn_edge[i] = dyn;
        if (dyn) {
            active += 1U;
        }
    }
    *out_active = active;
    return ROT_OK;
}

static rot_status mark_quiet_window(const rot_row_source *source, strip_scratch *s, uint32_t var_y0, uint32_t lo,
                                    uint32_t hi) {
    uint32_t len = hi - lo;
    if (s->inner_w <= 1U) {
        for (uint32_t i = 0; i < len; ++i) {
            s->quiet_rows[i] = true;
        }
        return ROT_OK;
    }

    uint32_t active = 0;
    rot_status st = compute_dynamic_edges(source, s, var_y0, hi, &active);
    if (st != ROT_OK) {
        return st;
    }
    bool use_mask = active > 0U;
    uint32_t denom = use_mask ? active : (s->inner_w - 1U);
    size_t stride = (size_t)source->width * 4U;

    uint32_t y = lo;
    while (y < hi) {
        uint32_t n = (hi - y < s->band_rows) ? (hi - y) : s->band_rows;
        st = source->read(source->context, y, n, s->rgba_band, stride);
        if (st != ROT_OK) {
            return st;
        }
        for (uint32_t r = 0; r < n; ++r) {
            const uint8_t *row = s->rgba_band + (size_t)r * stride;
            double grad_sum = 0.0;
            uint32_t high_edges = 0;
            uint32_t prev_l = pixel_luma_white_x256(row + (size_t)s->x0 * 4U, source->has_unseen);
            for (uint32_t i = 0; i + 1U < s->inner_w; ++i) {
                uint32_t curr_l = pixel_luma_white_x256(row + (size_t)(s->x0 + i + 1U) * 4U, source->has_unseen);
                if (!use_mask || s->dyn_edge[i]) {
                    uint32_t diff = (curr_l >= prev_l) ? (curr_l - prev_l) : (prev_l - curr_l);
                    double g = (double)diff / 256.0;
                    grad_sum += g;
                    if (g > 12.0) {
                        high_edges += 1U;
                    }
                }
                prev_l = curr_l;
            }
            double mean_grad = grad_sum / (double)denom;
            double high_frac = (double)high_edges / (double)denom;
            s->quiet_rows[(y - lo) + r] = (mean_grad <= 1.5) && (high_frac <= 0.004);
        }
        y += n;
    }
    return ROT_OK;
}

static bool pick_quiet_cut(const bool *quiet_rows, uint32_t len, uint32_t *out_rel) {
    uint32_t best_len = 0;
    uint32_t best_end = 0;
    uint32_t run_start = 0;
    bool in_run = false;

    for (uint32_t i = 0; i < len; ++i) {
        if (quiet_rows[i]) {
            if (!in_run) {
                run_start = i;
                in_run = true;
            }
            uint32_t run_len = i - run_start + 1U;
            if (run_len > best_len || (run_len == best_len && i > best_end)) {
                best_len = run_len;
                best_end = i;
            }
        } else {
            in_run = false;
        }
    }
    if (best_len == 0U) {
        return false;
    }
    *out_rel = best_end - (best_len - 1U) / 2U;
    return true;
}

static const size_t SET_RECORD = SIZE_MAX;

/* A set grows in a hidden folder inside its directory, with one folder for the new files and one for the earlier ones.
 * The strips are numbered from 0. */
typedef struct strip_set {
    const char *directory;
    const char *record;
    char *staging;
    char *fresh;
    char *earlier;
    char *from;
    char *to;
    size_t path_cap;
    size_t count;
} strip_set;

static bool set_path(const strip_set *set, char *out, const char *folder, size_t i) {
    int n = i == SET_RECORD ? snprintf(out, set->path_cap, "%s/%s", folder, set->record)
                            : snprintf(out, set->path_cap, "%s/strip-%04zu.png", folder, i + 1U);
    return n > 0 && (size_t)n < set->path_cap;
}

static void set_free(strip_set *set) {
    free(set->staging);
    free(set->fresh);
    free(set->earlier);
    free(set->from);
    free(set->to);
}

static void set_rmdirs(const strip_set *set) {
    (void)rmdir(set->fresh);
    (void)rmdir(set->earlier);
    (void)rmdir(set->staging);
}

static rot_status set_open(const char *directory, const char *record, strip_set *out) {
    size_t record_len = record != NULL ? strlen(record) : 0U;
    strip_set set = {.directory = directory, .record = record, .path_cap = strlen(directory) + record_len + 64U};
    set.staging = malloc(set.path_cap);
    set.fresh = malloc(set.path_cap);
    set.earlier = malloc(set.path_cap);
    set.from = malloc(set.path_cap);
    set.to = malloc(set.path_cap);
    if (set.staging == NULL || set.fresh == NULL || set.earlier == NULL || set.from == NULL || set.to == NULL) {
        set_free(&set);
        return ROT_ERR_NO_MEMORY;
    }
    snprintf(set.staging, set.path_cap, "%s/.strips-XXXXXX", directory);
    if (mkdtemp(set.staging) == NULL) {
        rot_status st = rot_writer_status_from_errno(errno);
        set_free(&set);
        return st;
    }
    snprintf(set.fresh, set.path_cap, "%s/new", set.staging);
    snprintf(set.earlier, set.path_cap, "%s/old", set.staging);
    if (mkdir(set.fresh, 0700) != 0 || mkdir(set.earlier, 0700) != 0) {
        rot_status st = rot_writer_status_from_errno(errno);
        set_rmdirs(&set);
        set_free(&set);
        return st;
    }
    *out = set;
    return ROT_OK;
}

static rot_status set_move(strip_set *set, const char *from, const char *to, size_t i) {
    if (!set_path(set, set->from, from, i) || !set_path(set, set->to, to, i)) {
        return ROT_ERR_IO;
    }
    return rename(set->from, set->to) == 0 ? ROT_OK : rot_writer_status_from_errno(errno);
}

static void set_unlink(strip_set *set, const char *folder, size_t strips) {
    for (size_t i = 0; i < strips; ++i) {
        if (set_path(set, set->from, folder, i)) {
            (void)unlink(set->from);
        }
    }
    if (set->record != NULL && set_path(set, set->from, folder, SET_RECORD)) {
        (void)unlink(set->from);
    }
}

/* Leaves the path of the file in TO. A folder in its place is an error, and so is a look that fails. */
static rot_status set_look(strip_set *set, size_t i, bool *found) {
    struct stat sb;
    if (!set_path(set, set->to, set->directory, i)) {
        return ROT_ERR_IO;
    }
    *found = lstat(set->to, &sb) == 0;
    if (*found) {
        return S_ISDIR(sb.st_mode) ? ROT_ERR_IO : ROT_OK;
    }
    return errno == ENOENT ? ROT_OK : rot_writer_status_from_errno(errno);
}

/* Strips of the earlier set, which are numbered without a hole. */
static rot_status set_earlier(strip_set *set, size_t *out) {
    bool found = false;
    rot_status st = set->record != NULL ? set_look(set, SET_RECORD, &found) : ROT_OK;
    size_t n = 0;
    for (found = true; st == ROT_OK && (found || n < set->count); ++n) {
        st = set_look(set, n, &found);
    }
    *out = n;
    return st;
}

/* Moves the earlier set aside, its record first, and the new one in, its record last. */
static rot_status set_swap(strip_set *set) {
    size_t earlier = 0;
    rot_status st = set_earlier(set, &earlier);
    if (st != ROT_OK) {
        return st;
    }
    const size_t first = set->record != NULL ? 0U : 1U;
    for (size_t i = first; st == ROT_OK && i <= earlier; ++i) {
        size_t file = i == 0U ? SET_RECORD : earlier - i;
        bool found = false;
        st = set_look(set, file, &found);
        if (st == ROT_OK && found) {
            st = set_move(set, set->directory, set->earlier, file);
        }
    }
    size_t placed = 0;
    while (st == ROT_OK && placed < set->count) {
        st = set_move(set, set->fresh, set->directory, placed);
        placed += st == ROT_OK ? 1U : 0U;
    }
    if (st == ROT_OK && set->record != NULL) {
        st = set_move(set, set->fresh, set->directory, SET_RECORD);
    }
    if (st == ROT_OK) {
        set_unlink(set, set->earlier, earlier);
        return ROT_OK;
    }
    for (size_t i = 0; i < placed; ++i) {
        if (set_path(set, set->from, set->directory, i)) {
            (void)unlink(set->from);
        }
    }
    for (size_t i = 0; i < earlier; ++i) {
        (void)set_move(set, set->earlier, set->directory, i);
    }
    if (set->record != NULL) {
        (void)set_move(set, set->earlier, set->directory, SET_RECORD);
    }
    return st;
}

/* Two writers of one directory take turns, so that a record always describes the strips beside it. Where the file system
 * knows no locks they do not, as one writer at a time is still served. */
static rot_status set_replace(strip_set *set, bool (*cancelled)(void)) {
    int fd = open(set->directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        return rot_writer_status_from_errno(errno);
    }
    rot_status st = ROT_OK;
    while (st == ROT_OK && flock(fd, LOCK_EX) != 0 && errno == EINTR) {
        st = cancelled != NULL && cancelled() ? ROT_ERR_CANCELLED : ROT_OK;
    }
    if (st == ROT_OK) {
        st = set_swap(set);
    }
    close(fd);
    return st;
}

/* The folder stays when it still holds a file of an earlier set that could not be put back. */
static void set_close(strip_set *set) {
    set_unlink(set, set->fresh, set->count);
    set_rmdirs(set);
    set_free(set);
}

static rot_status validate_strip_args(const rot_row_source *source, const rot_strip_config *cfg, rot_strip **out_strips,
                                      size_t *out_count) {
    if (source == NULL || source->read == NULL || source->width == 0U || source->height == 0U || cfg == NULL ||
        cfg->directory == NULL || cfg->directory[0] == '\0' || cfg->max_height < STRIP_MIN_HEIGHT ||
        out_strips == NULL || out_count == NULL ||
        (cfg->record != NULL && (cfg->record[0] == '\0' || cfg->write_record == NULL))) {
        return ROT_ERR_INVALID_ARG;
    }
    if (source->width > UINT32_MAX / 4U) {
        return ROT_ERR_OVERFLOW;
    }
    if (cfg->keep_count > 0U && cfg->keep == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < cfg->keep_count; ++i) {
        if (cfg->keep[i].y0 > cfg->keep[i].y1 || cfg->keep[i].y1 > source->height) {
            return ROT_ERR_INVALID_ARG;
        }
        if (i > 0U && cfg->keep[i].y0 < cfg->keep[i - 1U].y1) {
            return ROT_ERR_INVALID_ARG;
        }
    }
    return ROT_OK;
}

static rot_status append_strip(rot_strip **items, size_t *count, size_t *cap, rot_strip entry) {
    if (*count >= *cap) {
        size_t next_cap = (*cap == 0U) ? 8U : (*cap * 2U);
        if (next_cap > SIZE_MAX / sizeof **items) {
            return ROT_ERR_OVERFLOW;
        }
        rot_strip *grown = realloc(*items, next_cap * sizeof **items);
        if (grown == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        *items = grown;
        *cap = next_cap;
    }
    (*items)[*count] = entry;
    *count += 1U;
    return ROT_OK;
}

typedef struct strip_plan_params {
    uint32_t max_height;
    uint32_t window;
    uint32_t overlap;
    uint32_t min_step;
} strip_plan_params;

static rot_status decide_strip_cut(const rot_row_source *source, strip_scratch *scratch, strip_plan_params p,
                                   rot_row_range range, bool is_last_range, uint32_t y, uint32_t *out_end,
                                   uint32_t *out_next, rot_cut_kind *out_kind) {
    if (range.y1 - y <= p.max_height) {
        *out_end = range.y1;
        *out_next = range.y1;
        *out_kind = is_last_range ? ROT_CUT_END : ROT_CUT_BLANK_ROW;
        return ROT_OK;
    }
    uint32_t target = y + p.max_height;
    uint32_t lo = (target > p.window && target - p.window > y + p.min_step) ? (target - p.window) : (y + p.min_step);
    uint32_t var_y0 = (target - y > STRIP_VAR_WINDOW_MAX) ? (target - STRIP_VAR_WINDOW_MAX) : y;
    rot_status st = mark_quiet_window(source, scratch, var_y0, lo, target);
    if (st != ROT_OK) {
        return st;
    }
    uint32_t rel_cut = 0;
    if (pick_quiet_cut(scratch->quiet_rows, target - lo, &rel_cut)) {
        *out_end = lo + rel_cut;
        *out_next = *out_end;
        *out_kind = ROT_CUT_BLANK_ROW;
    } else {
        *out_end = target;
        *out_next = (target > p.overlap && target - p.overlap > y) ? (target - p.overlap) : (y + 1U);
        *out_kind = ROT_CUT_OVERLAP;
    }
    return ROT_OK;
}

typedef struct strip_writer_state {
    const rot_row_source *source;
    const rot_strip_config *cfg;
    strip_plan_params params;
    strip_scratch *scratch;
    strip_set *set;
    rot_strip *items;
    size_t count;
    size_t cap;
} strip_writer_state;

static rot_status write_strip_range(strip_writer_state *w, rot_row_range range, bool is_last_range) {
    uint32_t y = range.y0;
    while (y < range.y1) {
        if (w->cfg->cancelled != NULL && w->cfg->cancelled()) {
            return ROT_ERR_CANCELLED;
        }
        uint32_t strip_end = 0;
        uint32_t next_y = 0;
        rot_cut_kind kind = ROT_CUT_END;
        rot_status st =
            decide_strip_cut(w->source, w->scratch, w->params, range, is_last_range, y, &strip_end, &next_y, &kind);
        if (st != ROT_OK) {
            return st;
        }
        uint32_t idx = (uint32_t)w->count + 1U;
        w->set->count = idx;
        if (!set_path(w->set, w->set->to, w->set->fresh, idx - 1U)) {
            return ROT_ERR_IO;
        }
        st = rot_writer_png_band(w->set->to, w->source, y, strip_end - y, true);
        if (st != ROT_OK) {
            return st;
        }
        rot_strip entry = {.index = idx, .y_start = y, .y_end = strip_end, .cut_kind = kind};
        st = append_strip(&w->items, &w->count, &w->cap, entry);
        if (st != ROT_OK) {
            return st;
        }
        y = next_y;
    }
    return ROT_OK;
}

rot_status rot_strips_write(const rot_row_source *source, const rot_strip_config *cfg, rot_strip **out_strips,
                            size_t *out_count) {
    rot_status st = validate_strip_args(source, cfg, out_strips, out_count);
    if (st != ROT_OK) {
        return st;
    }

    rot_row_range full_range = {.y0 = 0U, .y1 = source->height};
    const rot_row_range *ranges = (cfg->keep == NULL && cfg->keep_count == 0U) ? &full_range : cfg->keep;
    size_t range_count = (cfg->keep == NULL && cfg->keep_count == 0U) ? 1U : cfg->keep_count;

    size_t last_nonempty = SIZE_MAX;
    for (size_t i = 0; i < range_count; ++i) {
        if (ranges[i].y0 < ranges[i].y1) {
            last_nonempty = i;
        }
    }
    if (last_nonempty == SIZE_MAX && cfg->record == NULL) {
        *out_strips = NULL;
        *out_count = 0U;
        return ROT_OK;
    }

    st = ensure_directory(cfg->directory);
    if (st != ROT_OK) {
        return st;
    }

    strip_plan_params params = {
        .max_height = cfg->max_height,
        .window = (STRIP_SEARCH_WINDOW < cfg->max_height / 2U) ? STRIP_SEARCH_WINDOW : cfg->max_height / 2U,
        .overlap = (STRIP_FALLBACK_OVERLAP < cfg->max_height / 4U) ? STRIP_FALLBACK_OVERLAP : cfg->max_height / 4U,
        .min_step = (cfg->max_height / 4U > 16U) ? cfg->max_height / 4U : 16U,
    };

    strip_scratch scratch = {0};
    st = scratch_alloc(source->width, params.window, &scratch);
    if (st != ROT_OK) {
        return st;
    }

    strip_set set = {0};
    st = set_open(cfg->directory, cfg->record, &set);
    if (st != ROT_OK) {
        scratch_free(&scratch);
        return st;
    }

    strip_writer_state ws = {
        .source = source,
        .cfg = cfg,
        .params = params,
        .scratch = &scratch,
        .set = &set,
    };
    for (size_t ri = 0; st == ROT_OK && ri < range_count; ++ri) {
        st = write_strip_range(&ws, ranges[ri], ri == last_nonempty);
    }
    if (st == ROT_OK && cfg->record != NULL) {
        st = set_path(&set, set.to, set.fresh, SET_RECORD)
                 ? cfg->write_record(cfg->record_context, set.to, ws.items, ws.count)
                 : ROT_ERR_IO;
    }
    if (st == ROT_OK) {
        st = set_replace(&set, cfg->cancelled);
    }
    set_close(&set);
    scratch_free(&scratch);
    if (st != ROT_OK) {
        free(ws.items);
        return st;
    }
    *out_strips = ws.items;
    *out_count = ws.count;
    return ROT_OK;
}

void rot_strips_free(rot_strip *strips) {
    free(strips);
}
