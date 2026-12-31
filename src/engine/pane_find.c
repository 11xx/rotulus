#include "engine/panes.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
    CELL = ROT_FIXED_CELL,
    CELL_PIXELS = CELL * CELL,
    CELL_SAME = 2 * CELL_PIXELS, /* the largest difference of two cells that look alike */
    CELL_BAD = 6 * CELL_PIXELS, /* the smallest one that contradicts a movement */
    CELL_BAD_PEAK = 40, /* the same for one pixel, as a thin line has it */
    MIN_MOVED = 24, /* cells, before a movement counts */
    MIN_STOOD = 8, /* cells beside a pane */
    MIN_BESIDE = 5, /* cells across, more than a scrollbar has */
};

typedef struct cell_diff {
    uint32_t sum;
    uint32_t peak;
} cell_diff;

static cell_diff diff_cells(const uint8_t *restrict a, const uint8_t *restrict b, size_t stride) {
    uint32_t sum = 0U;
    uint8_t peak = 0U;
    for (uint32_t y = 0U; y < CELL; ++y) {
        for (uint32_t x = 0U; x < CELL; ++x) {
            uint8_t d = a[x] > b[x] ? (uint8_t)(a[x] - b[x]) : (uint8_t)(b[x] - a[x]);
            sum += d;
            peak = d > peak ? d : peak;
        }
        a += stride;
        b += stride;
    }
    return (cell_diff){sum, peak};
}

static bool looks_same(cell_diff d) {
    return d.sum <= CELL_SAME && d.peak < CELL_BAD_PEAK / 2;
}

static bool contradicts(cell_diff d) {
    return d.sum >= CELL_BAD || d.peak >= CELL_BAD_PEAK;
}

/* Uses only what changed, and a little around it, for the search. Returns how many cells changed. */
static uint32_t mask_unchanged(const rot_plane *prev, const rot_plane *curr, const uint8_t *taken, uint8_t *mask,
                               const rot_pane_votes *votes) {
    enum { REACH = 2 * CELL };
    const uint32_t w = curr->width;
    memset(mask, 1, (size_t)w * curr->height);
    uint32_t changed = 0U;
    for (uint32_t cy = 0U; cy < votes->cells_h; ++cy) {
        const size_t line = (size_t)cy * CELL * w;
        uint32_t before = changed;
        for (uint32_t cx = 0U; cx < votes->cells_w; ++cx) {
            const uint32_t x = cx * CELL;
            if (taken[(size_t)cy * votes->cells_w + cx] == 0U &&
                !looks_same(diff_cells(prev->luma + line + x, curr->luma + line + x, w))) {
                changed++;
                uint32_t from = x > REACH ? x - REACH : 0U;
                uint32_t to = x + CELL + REACH < w ? x + CELL + REACH : w;
                memset(mask + line + from, 0, to - from);
            }
        }
        for (uint32_t r = 1U; changed != before && r < CELL; ++r) {
            memcpy(mask + line + (size_t)r * w, mask + line, w);
        }
    }
    return changed;
}

static bool cell_inside(const rot_plane *p, int64_t x, int64_t y) {
    return x >= 0 && y >= 0 && x + CELL <= (int64_t)p->width && y + CELL <= (int64_t)p->height;
}

/* What a movement says about a cell: that the last view has it where the movement puts it, and that this view shows
 * where it went. */
typedef struct cell_fit {
    cell_diff rest;
    cell_diff from;
    cell_diff to;
    bool has_from;
    bool has_to;
} cell_fit;

static cell_diff rest_at(const rot_plane *prev, const rot_plane *curr, int32_t x, int32_t y) {
    const size_t at = (size_t)y * curr->width + (size_t)x;
    return diff_cells(prev->luma + at, curr->luma + at, curr->width);
}

static cell_fit look_at(const rot_plane *prev, const rot_plane *curr, int32_t x, int32_t y, int32_t dx, int32_t dy) {
    const size_t w = curr->width;
    const size_t at = (size_t)y * w + (size_t)x;
    cell_fit look = {
        .rest = diff_cells(prev->luma + at, curr->luma + at, w),
        .has_from = cell_inside(prev, (int64_t)x + dx, (int64_t)y + dy),
        .has_to = cell_inside(curr, (int64_t)x - dx, (int64_t)y - dy),
    };
    if (look.has_from) {
        look.from = diff_cells(curr->luma + at, prev->luma + (size_t)(y + dy) * w + (size_t)(x + dx), w);
    }
    if (look.has_to) {
        look.to = diff_cells(prev->luma + at, curr->luma + (size_t)(y - dy) * w + (size_t)(x - dx), w);
    }
    return look;
}

/* Marks the cells that went along and returns how many there are. */
static uint32_t find_moved(const rot_plane *prev, const rot_plane *curr, const uint8_t *taken, int32_t dx, int32_t dy,
                           const rot_pane_votes *votes, uint8_t *cells) {
    memset(cells, 0, (size_t)votes->cells_w * votes->cells_h);
    uint32_t moved = 0U;
    for (uint32_t cy = 0U; cy < votes->cells_h; ++cy) {
        for (uint32_t cx = 0U; cx < votes->cells_w; ++cx) {
            size_t idx = (size_t)cy * votes->cells_w + cx;
            int32_t x = (int32_t)cx * CELL;
            int32_t y = (int32_t)cy * CELL;
            if (taken[idx] != 0U || looks_same(rest_at(prev, curr, x, y))) {
                continue;
            }
            cell_fit l = look_at(prev, curr, x, y, dx, dy);
            if (!looks_same(l.rest) &&
                ((l.has_from && l.from.sum * 2U < l.rest.sum) || (l.has_to && l.to.sum * 2U < l.rest.sum))) {
                moved++;
                cells[idx] = 1U;
            }
        }
    }
    return moved;
}

static bool touches_moved(const rot_pane_votes *votes, int32_t x, int32_t y) {
    for (int32_t cy = y / CELL; cy <= (y + CELL - 1) / CELL && cy < (int32_t)votes->cells_h; ++cy) {
        for (int32_t cx = x / CELL; cx <= (x + CELL - 1) / CELL && cx < (int32_t)votes->cells_w; ++cx) {
            if (votes->moved[(size_t)cy * votes->cells_w + (size_t)cx] != 0U) {
                return true;
            }
        }
    }
    return false;
}

/* A cell stood if nothing agrees that it went along, or if something that did move should have come here or gone away
 * from here. */
static void mark_stood(const rot_plane *prev, const rot_plane *curr, const uint8_t *taken, int32_t dx, int32_t dy,
                       rot_pane_votes *votes) {
    for (uint32_t cy = 0U; cy < votes->cells_h; ++cy) {
        for (uint32_t cx = 0U; cx < votes->cells_w; ++cx) {
            size_t idx = (size_t)cy * votes->cells_w + cx;
            if (taken[idx] != 0U || votes->moved[idx] != 0U) {
                continue;
            }
            int32_t x = (int32_t)cx * CELL;
            int32_t y = (int32_t)cy * CELL;
            cell_fit l = look_at(prev, curr, x, y, dx, dy);
            if (!looks_same(l.rest)) {
                votes->other[idx] = 1U;
                continue;
            }
            bool from = l.has_from && contradicts(l.from);
            bool to = l.has_to && contradicts(l.to);
            bool alone = (l.has_from || l.has_to) && from == l.has_from && to == l.has_to;
            if (alone || (from && touches_moved(votes, x + dx, y + dy)) ||
                (to && touches_moved(votes, x - dx, y - dy))) {
                votes->stood[idx] = 1U;
            }
        }
    }
}

bool rot_pane_look(rot_motion_work *work, const rot_plane *prev, const rot_plane *curr, const uint8_t *taken,
                   uint8_t *mask, rot_pane_votes *votes) {
    uint32_t changed = mask_unchanged(prev, curr, taken, mask, votes);
    rot_motion est = {0};
    if (changed < MIN_MOVED || rot_motion_estimate(work, prev, mask, curr, mask, NULL, &est) != ROT_OK ||
        !isfinite(est.x) || !isfinite(est.y) || fabs(est.x) >= curr->width || fabs(est.y) >= curr->height) {
        return false;
    }
    int32_t dx = (int32_t)lround(est.x);
    int32_t dy = (int32_t)lround(est.y);
    if (abs(dx) < 2 && abs(dy) < 2) {
        return false;
    }
    /* At least a third of what changed must have changed by moving. */
    uint8_t *cells = mask;
    uint32_t moved = find_moved(prev, curr, taken, dx, dy, votes, cells);
    if (moved < MIN_MOVED || moved * 3U < changed) {
        return false;
    }
    for (size_t i = 0U; i < (size_t)votes->cells_w * votes->cells_h; ++i) {
        votes->moved[i] |= cells[i];
    }
    mark_stood(prev, curr, taken, dx, dy, votes);
    votes->movements++;
    votes->dx = dx;
    votes->dy = dy;
    return true;
}

static int32_t cell_weight(const rot_pane_votes *votes, const uint8_t *taken, size_t idx) {
    if (taken[idx] != 0U) {
        return -10000;
    }
    if (votes->moved[idx] != 0U) {
        return 100;
    }
    if (votes->stood[idx] != 0U) {
        return -100;
    }
    /* Empty cells say nothing, so a box takes them in as far as nothing speaks against it. */
    return votes->other[idx] != 0U ? -3 : 1;
}

static int64_t weigh(const rot_pane_votes *votes, const uint8_t *taken, rot_box b) {
    int64_t sum = 0;
    for (int32_t y = b.y0; y < b.y1; ++y) {
        for (int32_t x = b.x0; x < b.x1; ++x) {
            sum += cell_weight(votes, taken, (size_t)y * votes->cells_w + (size_t)x);
        }
    }
    return sum;
}

/* The box of blocks with the largest sum. */
static rot_box heaviest_blocks(const int32_t *blocks, int32_t w, int32_t h, int64_t *sums) {
    rot_box best = {0};
    int64_t most = 0;
    for (int32_t top = 0; top < h; ++top) {
        memset(sums, 0, (size_t)w * sizeof *sums);
        for (int32_t bottom = top; bottom < h; ++bottom) {
            int64_t run = 0;
            int32_t start = 0;
            for (int32_t x = 0; x < w; ++x) {
                sums[x] += blocks[(size_t)bottom * (size_t)w + (size_t)x];
                if (run <= 0) {
                    run = 0;
                    start = x;
                }
                run += sums[x];
                if (run > most) {
                    most = run;
                    best = (rot_box){start, top, x + 1, bottom + 1};
                }
            }
        }
    }
    return best;
}

/* The box of cells with the largest sum of weights: first in blocks of cells, then each edge to the cell. */
static bool heaviest_box(const rot_pane_votes *votes, const uint8_t *taken, rot_box *out) {
    enum { BLOCK = 2 };
    const int32_t w = (int32_t)votes->cells_w;
    const int32_t h = (int32_t)votes->cells_h;
    const int32_t bw = (w + BLOCK - 1) / BLOCK;
    const int32_t bh = (h + BLOCK - 1) / BLOCK;
    int32_t *blocks = calloc((size_t)bw * (size_t)bh, sizeof *blocks);
    int64_t *sums = malloc((size_t)bw * sizeof *sums);
    if (blocks == NULL || sums == NULL) {
        free(blocks);
        free(sums);
        return false;
    }
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            blocks[(size_t)(y / BLOCK) * (size_t)bw + (size_t)(x / BLOCK)] +=
                cell_weight(votes, taken, (size_t)y * votes->cells_w + (size_t)x);
        }
    }
    rot_box b = heaviest_blocks(blocks, bw, bh, sums);
    free(blocks);
    free(sums);
    b = (rot_box){b.x0 * BLOCK, b.y0 * BLOCK, b.x1 * BLOCK < w ? b.x1 * BLOCK : w, b.y1 * BLOCK < h ? b.y1 * BLOCK : h};
    /* Every edge goes outwards while that adds, and inwards while what it leaves behind weighs against the box. */
    for (int32_t i = 0; i < BLOCK && b.x1 - b.x0 > BLOCK && b.y1 - b.y0 > BLOCK; ++i) {
        const rot_box outer[4] = {{b.x0, b.y0 - 1, b.x1, b.y0},
                                  {b.x0, b.y1, b.x1, b.y1 + 1},
                                  {b.x0 - 1, b.y0, b.x0, b.y1},
                                  {b.x1, b.y0, b.x1 + 1, b.y1}};
        const rot_box inner[4] = {{b.x0, b.y0, b.x1, b.y0 + 1},
                                  {b.x0, b.y1 - 1, b.x1, b.y1},
                                  {b.x0, b.y0, b.x0 + 1, b.y1},
                                  {b.x1 - 1, b.y0, b.x1, b.y1}};
        int32_t go[4];
        for (int32_t k = 0; k < 4; ++k) {
            bool room = outer[k].x0 >= 0 && outer[k].y0 >= 0 && outer[k].x1 <= w && outer[k].y1 <= h;
            go[k] = weigh(votes, taken, inner[k]) < 0 ? -1 : room && weigh(votes, taken, outer[k]) > 0 ? 1 : 0;
        }
        b = (rot_box){b.x0 - go[2], b.y0 - go[0], b.x1 + go[3], b.y1 + go[1]};
    }
    *out = b;
    return true;
}

static uint32_t count_in(const uint8_t *cells, const rot_pane_votes *votes, rot_box box) {
    uint32_t n = 0U;
    for (int32_t y = box.y0; y < box.y1; ++y) {
        for (int32_t x = box.x0; x < box.x1; ++x) {
            n += cells[(size_t)y * votes->cells_w + (size_t)x];
        }
    }
    return n;
}

rot_panes_state rot_pane_box(const rot_pane_votes *votes, const uint8_t *taken, uint32_t movements, bool beside_others,
                             rot_box *out) {
    rot_box b = {0};
    if (votes->movements == 0U || !heaviest_box(votes, taken, &b) || count_in(votes->moved, votes, b) < MIN_MOVED) {
        return ROT_PANES_WATCHING;
    }
    int32_t w = (int32_t)votes->cells_w;
    int32_t h = (int32_t)votes->cells_h;
    uint32_t beside = 0U;
    if (b.x0 >= MIN_BESIDE) {
        beside += count_in(votes->stood, votes, (rot_box){0, b.y0, b.x0, b.y1});
    }
    if (w - b.x1 >= MIN_BESIDE) {
        beside += count_in(votes->stood, votes, (rot_box){b.x1, b.y0, w, b.y1});
    }
    uint32_t above = count_in(votes->stood, votes, (rot_box){b.x0, 0, b.x1, b.y0}) +
                     count_in(votes->stood, votes, (rot_box){b.x0, b.y1, b.x1, h});
    bool box = beside >= MIN_STOOD || (above >= MIN_STOOD && (h - (b.y1 - b.y0)) * 4 > h);
    if (!box && !beside_others) {
        return ROT_PANES_WHOLE;
    }
    /* The pixels beyond the last whole cell belong to the cells beside them. */
    if (votes->movements < movements) {
        return ROT_PANES_WATCHING;
    }
    *out = (rot_box){b.x0 * CELL, b.y0 * CELL, b.x1 * CELL, b.y1 * CELL};
    return ROT_PANES_FOUND;
}

typedef struct edge_view {
    const rot_plane *prev;
    const rot_plane *curr;
    int32_t dx;
    int32_t dy;
    rot_box from; /* where what a line shows can come from or go to */
} edge_view;

static uint32_t pixel_diff(const rot_plane *a, int32_t ax, int32_t ay, const rot_plane *b, int32_t bx, int32_t by) {
    int d = (int)a->luma[(size_t)ay * a->width + (size_t)ax] - (int)b->luma[(size_t)by * b->width + (size_t)bx];
    return (uint32_t)(d < 0 ? -d : d);
}

static bool inside(rot_box b, int32_t x, int32_t y) {
    return x >= b.x0 && x < b.x1 && y >= b.y0 && y < b.y1;
}

/* A line stands still if more of its pixels stood, although the box has something else for them, than went along. */
static bool line_stands(const edge_view *v, bool column, int32_t at, int32_t start, int32_t end) {
    uint32_t stood = 0U;
    uint32_t moved = 0U;
    for (int32_t i = start; i < end; ++i) {
        int32_t x = column ? at : i;
        int32_t y = column ? i : at;
        bool has_from = inside(v->from, x + v->dx, y + v->dy);
        bool has_to = inside(v->from, x - v->dx, y - v->dy);
        uint32_t from = has_from ? pixel_diff(v->curr, x, y, v->prev, x + v->dx, y + v->dy) : 0U;
        uint32_t to = has_to ? pixel_diff(v->prev, x, y, v->curr, x - v->dx, y - v->dy) : 0U;
        if (pixel_diff(v->curr, x, y, v->prev, x, y) <= 4U) {
            stood += from >= 16U || to >= 16U ? 1U : 0U;
        } else {
            moved += (has_from && from <= 4U) || (has_to && to <= 4U) ? 1U : 0U;
        }
    }
    return stood >= 2U && stood > moved;
}

/* From a little inside the box outwards, up to the first line that stands still. */
static int32_t trim_edge(const edge_view *v, bool column, int32_t edge, int32_t out, int32_t limit, int32_t start,
                         int32_t end) {
    int32_t at = edge - out * CELL;
    for (int32_t i = 0; i < 2 * CELL && at != limit; ++i) {
        if (line_stands(v, column, out < 0 ? at - 1 : at, start, end)) {
            break;
        }
        at += out;
    }
    return at;
}

void rot_pane_trim(const rot_plane *prev, const rot_plane *curr, const rot_pane_votes *votes, rot_box *box) {
    const int32_t w = (int32_t)curr->width;
    const int32_t h = (int32_t)curr->height;
    const rot_box in = *box;
    rot_box b = in;
    /* What lies beside the box is compared with what is above and below it there, as long as nothing goes sideways. */
    edge_view v = {prev, curr, votes->dx, votes->dy, in};
    b.y0 = trim_edge(&v, false, in.y0, -1, 0, in.x0, in.x1);
    b.y1 = trim_edge(&v, false, in.y1, 1, h, in.x0, in.x1);
    if (v.dx == 0) {
        v.from.x0 = 0;
        v.from.x1 = w;
    }
    b.x0 = trim_edge(&v, true, in.x0, -1, 0, b.y0, b.y1);
    b.x1 = trim_edge(&v, true, in.x1, 1, w, b.y0, b.y1);
    *box = b;
}
