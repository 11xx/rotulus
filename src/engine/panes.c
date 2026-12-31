#include "engine/panes.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
    CELL = ROT_FIXED_CELL,
    PANES_MAX = ROT_PANES_MAX,
    KEPT_MAX = 6, /* views that a new pane starts with */
    CUTS_MAX = 2 * PANES_MAX + 2,
    MIN_VIEW = 96, /* pixels, below which a view is taken whole */
    BAND = 64, /* rows that are read at a time */
    KEPT_BYTES = 1024 * 1024, /* of each view kept */
};

typedef struct pane {
    rot_box box; /* in the view */
    rot_page *page;
    rot_page_step last;
    rot_row_source source;
    uint32_t out_x; /* in the finished picture, without break bars */
    uint32_t out_y;
} pane;

/* Columns of the view that no edge of a pane divides. */
typedef struct span {
    int32_t x0;
    int32_t x1;
    uint32_t out_x;
    uint32_t out_end; /* where the next one begins */
} span;

struct rot_panes {
    char *spill_dir;
    size_t memory_limit;
    uint32_t width;
    uint32_t height;
    rot_plane prev;
    rot_plane curr;
    uint8_t *mask;
    uint8_t *taken; /* cells that belong to a pane */
    rot_motion_work *motion;
    rot_pane_votes votes;
    rot_canvas *kept[KEPT_MAX]; /* the first and the latest views, while a decision is open */
    uint32_t kept_count;
    rot_canvas *base; /* the view around the panes */
    uint8_t *quality; /* the best there is, for a whole view */
    pane list[PANES_MAX];
    uint32_t count;
    uint32_t active;
    uint32_t misses;
    uint32_t sleep; /* frames until the surroundings are looked at again */
    uint32_t frames;
    size_t own_bytes;
    rot_box outputs[PANES_MAX]; /* parts of the view that change at different times, or none */
    uint32_t output_count;
    const pane *lead; /* the only one that went anywhere, or NULL */

    bool finished;
    uint32_t out_width;
    uint32_t rows; /* of the finished picture without break bars */
    span spans[CUTS_MAX];
    uint32_t span_count;
    uint32_t tail; /* the row of the view from which it is the bottom of the finished picture */
    uint32_t *fill; /* one row of what lies beneath the surroundings */
    rot_page_part *parts;
    rot_mark *marks;
    size_t part_count;
    double scale;
};

static bool overlaps(rot_box a, rot_box b) {
    return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
}

rot_status rot_panes_open(const char *spill_dir, size_t memory_limit, const rot_box *outputs, size_t output_count,
                          rot_panes **out) {
    rot_panes *p = calloc(1, sizeof *p);
    if (p == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    p->memory_limit = memory_limit;
    if (output_count > 0U) {
        memcpy(p->outputs, outputs, output_count * sizeof *outputs);
        p->output_count = (uint32_t)output_count;
    }
    if (spill_dir != NULL) {
        size_t n = strlen(spill_dir) + 1U;
        p->spill_dir = malloc(n);
        if (p->spill_dir == NULL) {
            free(p);
            return ROT_ERR_NO_MEMORY;
        }
        memcpy(p->spill_dir, spill_dir, n);
    }
    *out = p;
    return ROT_OK;
}

static void forget_kept(rot_panes *p, uint32_t from, uint32_t to) {
    for (uint32_t i = from; i < to; ++i) {
        rot_canvas_close(p->kept[i]);
    }
    memmove(p->kept + from, p->kept + to, (p->kept_count - to) * sizeof(p->kept[0]));
    p->kept_count -= to - from;
}

static void close_watch(rot_panes *p) {
    forget_kept(p, 0U, p->kept_count);
    rot_plane_free(&p->prev);
    rot_plane_free(&p->curr);
    rot_motion_close(p->motion);
    free(p->mask);
    free(p->votes.moved);
    free(p->votes.stood);
    free(p->votes.other);
    p->motion = NULL;
    p->mask = NULL;
    p->votes = (rot_pane_votes){0};
}

void rot_panes_close(rot_panes *p) {
    if (p == NULL) {
        return;
    }
    close_watch(p);
    for (uint32_t i = 0U; i < p->count; ++i) {
        rot_page_close(p->list[i].page);
    }
    rot_canvas_close(p->base);
    free(p->taken);
    free(p->quality);
    free(p->fill);
    free(p->parts);
    free(p->marks);
    free(p->spill_dir);
    free(p);
}

static rot_status open_watch(rot_panes *p, const rot_frame *frame) {
    const uint32_t w = frame->width;
    const uint32_t h = frame->height;
    p->width = w;
    p->height = h;
    p->votes.cells_w = w / CELL;
    p->votes.cells_h = h / CELL;
    const size_t cells = (size_t)p->votes.cells_w * p->votes.cells_h;
    const size_t pixels = (size_t)w * h;
    rot_status st = rot_plane_alloc(w, h, &p->prev);
    if (st == ROT_OK) {
        st = rot_plane_alloc(w, h, &p->curr);
    }
    if (st == ROT_OK) {
        st = rot_motion_open(w, h, &p->motion);
    }
    if (st != ROT_OK) {
        return st;
    }
    p->mask = malloc(pixels);
    p->taken = calloc(cells, 1U);
    p->votes.moved = calloc(cells, 1U);
    p->votes.stood = calloc(cells, 1U);
    p->votes.other = calloc(cells, 1U);
    p->quality = malloc(w > h ? w : h);
    p->own_bytes = pixels * 3U + cells * 4U;
    if (p->mask == NULL || p->taken == NULL || p->votes.moved == NULL || p->votes.stood == NULL ||
        p->votes.other == NULL || p->quality == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    memset(p->quality, UINT8_MAX, w > h ? w : h);
    return ROT_OK;
}

static rot_status keep_view(rot_panes *p, const rot_frame *frame) {
    if (p->kept_count == KEPT_MAX) {
        forget_kept(p, 1U, 2U);
    }
    rot_canvas_config cfg = {.memory_bytes = KEPT_BYTES, .spill_dir = p->spill_dir};
    rot_canvas *canvas = NULL;
    rot_status st = rot_canvas_open(&cfg, &canvas);
    if (st != ROT_OK) {
        return st;
    }
    rot_view_quality q = {.row = p->quality, .column = p->quality};
    st = rot_canvas_paint(canvas, frame, 0, 0, &q);
    if (st != ROT_OK) {
        rot_canvas_close(canvas);
        return st;
    }
    p->kept[p->kept_count++] = canvas;
    return ROT_OK;
}

static rot_frame part_of(const rot_frame *frame, rot_box box) {
    rot_frame part = *frame;
    part.width = (uint32_t)(box.x1 - box.x0);
    part.height = (uint32_t)(box.y1 - box.y0);
    part.pixels += (size_t)box.y0 * frame->stride + (size_t)box.x0 * 4U;
    return part;
}

static rot_status open_pane(rot_panes *p, rot_box box, rot_page_step *out) {
    const rot_page_config cfg = {.memory_bytes = p->memory_limit, .spill_dir = p->spill_dir};
    pane *n = &p->list[p->count];
    *n = (pane){.box = box};
    /* What an output shows can itself have a part that scrolls. */
    rot_status st = p->output_count > 0U ? rot_page_open(&cfg, &n->page) : rot_page_open_plain(&cfg, &n->page);
    if (st != ROT_OK) {
        return st;
    }
    p->count++;
    rot_frame frame = {.width = (uint32_t)(box.x1 - box.x0), .height = (uint32_t)(box.y1 - box.y0)};
    frame.stride = (size_t)frame.width * 4U;
    uint8_t *pixels = malloc(frame.stride * frame.height);
    if (pixels == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    frame.pixels = pixels;
    for (uint32_t i = 0U; st == ROT_OK && i < p->kept_count; ++i) {
        st = rot_canvas_read(p->kept[i], box, pixels, frame.stride);
        if (st == ROT_OK) {
            st = rot_page_add(n->page, &frame, out);
        }
    }
    free(pixels);
    for (int32_t y = box.y0 / CELL; y < (int32_t)p->votes.cells_h && y * CELL < box.y1; ++y) {
        for (int32_t x = box.x0 / CELL; x < (int32_t)p->votes.cells_w && x * CELL < box.x1; ++x) {
            p->taken[(size_t)y * p->votes.cells_w + (size_t)x] = 1U;
        }
    }
    return st;
}

static void forget_votes(rot_panes *p) {
    const size_t cells = (size_t)p->votes.cells_w * p->votes.cells_h;
    memset(p->votes.moved, 0, cells);
    memset(p->votes.stood, 0, cells);
    memset(p->votes.other, 0, cells);
    p->votes.movements = 0U;
}

/* A box of cells begins at the first cell that no other pane touches. Its exact edges end where the other pane does. */
static void leave_out(rot_box *box, rot_box rough, rot_box other) {
    if (!overlaps(*box, other)) {
        return;
    }
    if (rough.x0 >= other.x1) {
        box->x0 = other.x1;
    } else if (rough.x1 <= other.x0) {
        box->x1 = other.x0;
    } else if (rough.y0 >= other.y1) {
        box->y0 = other.y1;
    } else if (rough.y1 <= other.y0) {
        box->y1 = other.y0;
    } else {
        *box = rough;
    }
}

/* The planes hold the views of the last movement. */
static rot_status add_pane(rot_panes *p, rot_box box, rot_page_step *out) {
    rot_box rough = box;
    rot_pane_trim(&p->prev, &p->curr, &p->votes, &box);
    for (uint32_t i = 0U; i < p->count; ++i) {
        leave_out(&box, rough, p->list[i].box);
    }
    rot_status st = open_pane(p, box, out);
    if (st != ROT_OK) {
        return st;
    }
    p->active = p->count - 1U;
    p->list[p->active].last = *out;
    if (p->base == NULL) {
        p->base = p->kept[0];
        p->kept[0] = NULL;
        (void)rot_canvas_set_memory_budget(p->base, 0U);
    }
    forget_kept(p, 0U, p->kept_count - 1U);
    forget_votes(p);
    p->misses = 0U;
    return ROT_OK;
}

/* Looks for a movement outside the panes there are. */
static rot_status watch(rot_panes *p, const rot_frame *frame, rot_panes_state *out_state, rot_page_step *out) {
    *out_state = ROT_PANES_WATCHING;
    rot_plane_from_frame(frame, &p->curr);
    if (p->kept_count > 0U && rot_plane_equal(&p->prev, &p->curr)) {
        return ROT_OK;
    }
    /* The view is kept only once it may be needed, because most often the whole of it scrolls. */
    bool first = p->kept_count == 0U;
    bool moved = !first && rot_pane_look(p->motion, &p->prev, &p->curr, p->taken, p->mask, &p->votes);
    rot_box box = {0};
    if (moved) {
        p->misses = 0U;
        *out_state = rot_pane_box(&p->votes, p->taken, 2U, p->count > 0U, &box);
    } else if (!first) {
        p->misses++;
    }
    if (*out_state == ROT_PANES_WHOLE) {
        return ROT_OK;
    }
    rot_status st = keep_view(p, frame);
    if (st == ROT_OK && *out_state == ROT_PANES_FOUND) {
        st = add_pane(p, box, out);
    }
    if (st != ROT_OK) {
        return st;
    }
    if (p->count > 0U && p->votes.movements == 0U && p->kept_count > 1U) {
        forget_kept(p, 0U, p->kept_count - 1U);
    }
    rot_plane swap = p->prev;
    p->prev = p->curr;
    p->curr = swap;
    return ROT_OK;
}

/* Every output has a pane of its own from the first view on. */
static rot_status open_outputs(rot_panes *p, const rot_frame *frame, rot_page_step *out) {
    for (uint32_t i = 0U; i < p->output_count; ++i) {
        rot_box b = p->outputs[i];
        if (b.x0 < 0 || b.y0 < 0 || b.x0 >= b.x1 || b.y0 >= b.y1 || b.x1 > (int32_t)frame->width ||
            b.y1 > (int32_t)frame->height) {
            return ROT_ERR_INVALID_ARG;
        }
    }
    rot_status st = open_watch(p, frame);
    if (st == ROT_OK) {
        st = keep_view(p, frame);
    }
    for (uint32_t i = 0U; st == ROT_OK && i < p->output_count; ++i) {
        st = open_pane(p, p->outputs[i], &p->list[i].last);
    }
    if (st == ROT_OK) {
        p->base = p->kept[0];
        p->kept[0] = NULL;
        (void)rot_canvas_set_memory_budget(p->base, 0U);
        *out = p->list[0].last;
        close_watch(p);
    }
    return st;
}

static uint32_t rank(rot_page_event event) {
    static const uint32_t ranks[] = {
        [ROT_PAGE_SAME] = 0U,   [ROT_PAGE_LOST] = 1U,   [ROT_PAGE_FOLLOWED] = 2U,
        [ROT_PAGE_JOINED] = 3U, [ROT_PAGE_BROKEN] = 4U,
    };
    return ranks[event];
}

/* moved says whether a pane went anywhere, which something that changes in its place does not. */
static rot_status feed_panes(rot_panes *p, const rot_frame *frame, rot_page_step *out, bool *moved) {
    rot_page_step best = {0};
    *moved = false;
    for (uint32_t i = 0U; i < p->count; ++i) {
        rot_frame part = part_of(frame, p->list[i].box);
        rot_page_step step = {0};
        rot_status st = rot_page_add(p->list[i].page, &part, &step);
        if (st != ROT_OK) {
            return st;
        }
        const rot_page_step *last = &p->list[i].last;
        *moved |= step.event != ROT_PAGE_SAME && (step.event != ROT_PAGE_FOLLOWED || step.part != last->part ||
                                                  step.x != last->x || step.y != last->y);
        p->list[i].last = step;
        if (i == 0U || rank(step.event) > rank(best.event)) {
            best = step;
            p->active = step.event != ROT_PAGE_SAME ? i : p->active;
        }
    }
    *out = best;
    return ROT_OK;
}

rot_status rot_panes_add(rot_panes *p, const rot_frame *frame, rot_panes_state *out_state, rot_page_step *out) {
    p->frames++;
    if (p->count == 0U && p->output_count > 0U) {
        *out_state = ROT_PANES_FOUND;
        return open_outputs(p, frame, out);
    }
    if (p->count == 0U) {
        if (p->width == 0U) {
            if (frame->width < MIN_VIEW || frame->height < MIN_VIEW) {
                *out_state = ROT_PANES_WHOLE;
                return ROT_OK;
            }
            rot_status st = open_watch(p, frame);
            if (st != ROT_OK) {
                return st;
            }
        }
        return watch(p, frame, out_state, out);
    }
    *out_state = ROT_PANES_FOUND;
    bool moved = false;
    rot_status st = feed_panes(p, frame, out, &moved);
    if (st != ROT_OK || moved || p->count == PANES_MAX || p->output_count > 0U) {
        return st;
    }
    if (p->sleep > 0U) {
        p->sleep--;
        return ROT_OK;
    }
    rot_panes_state found = ROT_PANES_WATCHING;
    st = watch(p, frame, &found, out);
    /* What keeps changing without going anywhere, as a film does, is looked at less and less often. */
    if (p->misses >= 2U) {
        p->sleep = 1U << (p->misses < 6U ? p->misses : 6U);
    }
    return st;
}

void rot_panes_count_frames(rot_panes *p, uint32_t frames) {
    p->frames = frames;
}

rot_status rot_panes_settle(rot_panes *p, rot_panes_state *out_state) {
    rot_page_step step = {0};
    *out_state = p->count > 0U ? ROT_PANES_FOUND : ROT_PANES_WATCHING;
    if (p->votes.movements == 0U || p->count == PANES_MAX) {
        return ROT_OK;
    }
    /* The views of the last movement are in prev and in the views kept, and its edges only matter to a few pixels. */
    rot_box box = {0};
    if (rot_pane_box(&p->votes, p->taken, 1U, p->count > 0U, &box) != ROT_PANES_FOUND) {
        return ROT_OK;
    }
    *out_state = ROT_PANES_FOUND;
    rot_status st = open_pane(p, box, &step);
    if (st == ROT_OK && p->base == NULL) {
        p->base = p->kept[0];
        p->kept[0] = NULL;
    }
    return st;
}

rot_status rot_panes_confirm(rot_panes *p, const rot_frame *frame) {
    for (uint32_t i = 0U; i < p->count; ++i) {
        rot_frame part = part_of(frame, p->list[i].box);
        rot_status st = rot_page_confirm(p->list[i].page, &part);
        if (st != ROT_OK) {
            return st;
        }
    }
    return ROT_OK;
}

rot_page_stats rot_panes_statistics(const rot_panes *p) {
    rot_page_stats sum = {.frames = p->frames, .memory_bytes = p->own_bytes};
    for (uint32_t i = 0U; i < p->count; ++i) {
        rot_page_stats s = rot_page_statistics(p->list[i].page);
        sum.exact += s.exact;
        sum.approximate += s.approximate;
        sum.lost += s.lost;
        sum.fixed_cells += s.fixed_cells;
        sum.memory_bytes += s.memory_bytes;
        sum.spilled_bytes += s.spilled_bytes;
    }
    uint32_t moved = sum.exact + sum.approximate + sum.lost;
    sum.same = sum.frames > moved ? sum.frames - moved : 0U;
    return sum;
}

void rot_panes_live_info(const rot_panes *p, rot_page_live *out) {
    *out = (rot_page_live){0};
    for (uint32_t i = 0U; i < p->count; ++i) {
        const pane *n = &p->list[i];
        rot_page_live live = {0};
        rot_page_live_info(n->page, &live);
        uint32_t w = p->width + live.active_width - (uint32_t)(n->box.x1 - n->box.x0);
        uint32_t h = p->height + live.active_height - (uint32_t)(n->box.y1 - n->box.y0);
        out->parts = live.parts > out->parts ? live.parts : out->parts;
        out->active_width = w > out->active_width ? w : out->active_width;
        out->active_height = h > out->active_height ? h : out->active_height;
        out->unconfirmed |= live.unconfirmed;
        if (i == p->active) {
            out->state = live.state;
        }
    }
}

/* Where the panes go: each below those above it, and beside those at its left. */
static rot_status place_panes(rot_panes *p) {
    uint32_t order[PANES_MAX];
    for (uint32_t i = 0U; i < p->count; ++i) {
        uint32_t at = i;
        while (at > 0U && p->list[order[at - 1U]].box.y0 > p->list[i].box.y0) {
            order[at] = order[at - 1U];
            at--;
        }
        order[at] = i;
    }
    for (uint32_t i = 0U; i < p->count; ++i) {
        pane *n = &p->list[order[i]];
        uint64_t y = (uint64_t)n->box.y0;
        for (uint32_t k = 0U; k < i; ++k) {
            const pane *above = &p->list[order[k]];
            if (above->box.x0 < n->box.x1 && n->box.x0 < above->box.x1) {
                uint64_t below = (uint64_t)above->out_y + above->source.height + (uint64_t)(n->box.y0 - above->box.y1);
                y = below > y ? below : y;
            }
        }
        if (y > UINT32_MAX / 2U) {
            return ROT_ERR_OVERFLOW;
        }
        n->out_y = (uint32_t)y;
    }
    return ROT_OK;
}

static uint32_t map_x(const rot_panes *p, int32_t x) {
    uint32_t to = (uint32_t)x;
    for (uint32_t i = 0U; i < p->count; ++i) {
        const pane *n = &p->list[i];
        if (n->box.x1 <= x) {
            to += n->source.width - (uint32_t)(n->box.x1 - n->box.x0);
        }
    }
    return to;
}

static void cut_spans(rot_panes *p) {
    int32_t cuts[CUTS_MAX] = {0, (int32_t)p->width};
    uint32_t n = 2U;
    for (uint32_t i = 0U; i < p->count; ++i) {
        int32_t edges[2] = {p->list[i].box.x0, p->list[i].box.x1};
        for (uint32_t k = 0U; k < 2U; ++k) {
            uint32_t at = 0U;
            while (cuts[at] < edges[k]) {
                at++;
            }
            if (cuts[at] != edges[k]) {
                memmove(cuts + at + 1U, cuts + at, (n - at) * sizeof *cuts);
                cuts[at] = edges[k];
                n++;
            }
        }
    }
    p->span_count = n - 1U;
    for (uint32_t i = 0U; i + 1U < n; ++i) {
        p->spans[i] = (span){cuts[i], cuts[i + 1U], map_x(p, cuts[i]), map_x(p, cuts[i + 1U])};
    }
    p->out_width = map_x(p, (int32_t)p->width);
}

static bool span_has(const span *s, const pane *n) {
    return n->box.x0 <= s->x0 && s->x1 <= n->box.x1;
}

/* The next pane of a span that begins at row y of the view or below it. */
static const pane *next_pane(const rot_panes *p, const span *s, int32_t y) {
    const pane *best = NULL;
    for (uint32_t i = 0U; i < p->count; ++i) {
        const pane *n = &p->list[i];
        if (span_has(s, n) && n->box.y0 >= y && (best == NULL || n->box.y0 < best->box.y0)) {
            best = n;
        }
    }
    return best;
}

/* Rows of the view in one span, and where they go. */
typedef struct piece {
    uint32_t from;
    uint32_t rows;
    uint32_t to;
} piece;

/* The rows of the view above, between and below the panes of a span, except for the tail. Returns their number. */
static uint32_t span_pieces(const rot_panes *p, const span *s, piece *out) {
    uint32_t n = 0U;
    uint32_t y = 0U;
    uint32_t to = 0U;
    for (const pane *next = next_pane(p, s, 0); next != NULL; next = next_pane(p, s, (int32_t)y)) {
        out[n++] = (piece){y, (uint32_t)next->box.y0 - y, to};
        y = (uint32_t)next->box.y1;
        to = next->out_y + next->source.height;
    }
    out[n++] = (piece){y, p->tail - y, to};
    return n;
}

static rot_status read_base(rot_panes *p, int32_t x0, int32_t x1, uint32_t y, uint32_t rows, uint8_t *to,
                            size_t stride) {
    return rot_canvas_read(p->base, (rot_box){x0, (int32_t)y, x1, (int32_t)(y + rows)}, to, stride);
}

/* A bar across the bottom of the whole view, such as a status bar, stays at the bottom of the picture. What stands
 * beside a pane alone, such as a sidebar, stays whole at the top. */
static rot_status find_tail(rot_panes *p, bool broken) {
    enum { REACH = 8 };
    uint32_t below = 0U;
    for (uint32_t i = 0U; i < p->count; ++i) {
        below = (uint32_t)p->list[i].box.y1 > below ? (uint32_t)p->list[i].box.y1 : below;
    }
    p->tail = below;
    /* Break bars go across the picture, so nothing may lie beside them. */
    if (broken || below == p->height) {
        return ROT_OK;
    }
    p->tail = p->height;
    uint32_t rows = p->height - below < REACH ? p->height - below : REACH;
    uint32_t *pixels = malloc((size_t)p->width * (rows + 1U) * sizeof *pixels);
    if (pixels == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    rot_status st =
        read_base(p, 0, (int32_t)p->width, below - 1U, rows + 1U, (uint8_t *)pixels, (size_t)p->width * sizeof *pixels);
    for (uint32_t r = 0U; st == ROT_OK && r < rows && p->tail == p->height; ++r) {
        uint32_t beside = 0U;
        uint32_t differ = 0U;
        for (uint32_t i = 0U; i < p->span_count; ++i) {
            const span *s = &p->spans[i];
            for (int32_t x = s->x0; next_pane(p, s, 0) == NULL && x < s->x1; ++x) {
                size_t at = (size_t)r * p->width + (size_t)x;
                beside++;
                differ += pixels[at] != pixels[at + p->width] ? 1U : 0U;
            }
        }
        if (differ * 5U > beside * 3U) {
            p->tail = below + r;
        }
    }
    free(pixels);
    return st;
}

/* The colour that at least half of each column of the view has. Columns without one get that of a neighbour. */
static rot_status find_fill(rot_panes *p) {
    const uint32_t w = p->width;
    p->fill = calloc(p->out_width, sizeof *p->fill);
    uint32_t *colour = calloc(w, sizeof *colour);
    uint32_t *lead = calloc(w, sizeof *lead);
    uint32_t *seen = calloc(w, sizeof *seen);
    uint32_t *rows = malloc((size_t)w * BAND * sizeof *rows);
    rot_status st =
        p->fill != NULL && colour != NULL && lead != NULL && seen != NULL && rows != NULL ? ROT_OK : ROT_ERR_NO_MEMORY;
    /* First the only colour that can have half of a column, then whether it does. */
    for (uint32_t pass = 0U; pass < 2U; ++pass) {
        for (uint32_t y = 0U; st == ROT_OK && y < p->height; y += BAND) {
            uint32_t n = p->height - y < BAND ? p->height - y : BAND;
            st = read_base(p, 0, (int32_t)w, y, n, (uint8_t *)rows, (size_t)w * sizeof *rows);
            for (uint32_t r = 0U; st == ROT_OK && r < n; ++r) {
                const uint32_t *row = rows + (size_t)r * w;
                for (uint32_t x = 0U; x < w; ++x) {
                    if (pass == 1U) {
                        seen[x] += row[x] == colour[x] ? 1U : 0U;
                    } else if (lead[x] == 0U || row[x] == colour[x]) {
                        colour[x] = row[x];
                        lead[x]++;
                    } else {
                        lead[x]--;
                    }
                }
            }
        }
    }
    for (uint32_t i = 0U; st == ROT_OK && i < p->span_count; ++i) {
        const span *s = &p->spans[i];
        uint32_t last = 0U;
        for (int32_t x = s->x0; x < s->x1; ++x) {
            last = seen[x] * 2U >= p->height ? colour[x] : last;
            p->fill[s->out_x + (uint32_t)(x - s->x0)] = last;
        }
        for (int32_t x = s->x1 - 1; x >= s->x0; --x) {
            uint32_t *at = &p->fill[s->out_x + (uint32_t)(x - s->x0)];
            last = *at != 0U ? *at : last;
            *at = last;
        }
    }
    free(colour);
    free(lead);
    free(seen);
    free(rows);
    return st;
}

static bool has_unseen(const rot_panes *p) {
    for (uint32_t i = 0U; i < p->count; ++i) {
        if (p->list[i].source.has_unseen) {
            return true;
        }
    }
    for (uint32_t i = 0U; i < p->span_count; ++i) {
        const span *s = &p->spans[i];
        if (memchr(p->fill + s->out_x, 0, (size_t)(s->out_end - s->out_x) * sizeof *p->fill) == NULL) {
            continue;
        }
        piece pieces[PANES_MAX + 1];
        uint32_t n = span_pieces(p, s, pieces);
        uint64_t covered = p->height - p->tail;
        for (uint32_t k = 0U; k < n; ++k) {
            covered += pieces[k].rows;
        }
        for (uint32_t k = 0U; k < p->count; ++k) {
            covered += span_has(s, &p->list[k]) ? p->list[k].source.height : 0U;
        }
        if (covered < p->rows || s->out_end - s->out_x > (uint32_t)(s->x1 - s->x0)) {
            return true;
        }
    }
    return false;
}

/* Copies the rows of the view that lie in the wanted ones. */
static rot_status read_piece(rot_panes *p, const span *s, piece from, uint32_t y, uint32_t rows, uint8_t *rgba,
                             size_t stride) {
    uint32_t top = from.to > y ? from.to : y;
    uint32_t end = from.to + from.rows < y + rows ? from.to + from.rows : y + rows;
    if (top >= end) {
        return ROT_OK;
    }
    return read_base(p, s->x0, s->x1, from.from + (top - from.to), end - top,
                     rgba + (size_t)(top - y) * stride + (size_t)s->out_x * 4U, stride);
}

/* Rows of the finished picture without its break bars. */
static rot_status read_rows(rot_panes *p, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    for (uint32_t r = 0U; r < rows; ++r) {
        memcpy(rgba + (size_t)r * stride, p->fill, (size_t)p->out_width * sizeof *p->fill);
    }
    for (uint32_t i = 0U; i < p->span_count; ++i) {
        const span *s = &p->spans[i];
        piece pieces[PANES_MAX + 2];
        uint32_t n = span_pieces(p, s, pieces);
        pieces[n++] = (piece){p->tail, p->height - p->tail, p->rows - (p->height - p->tail)};
        for (uint32_t k = 0U; k < n; ++k) {
            rot_status st = read_piece(p, s, pieces[k], y, rows, rgba, stride);
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    for (uint32_t i = 0U; i < p->count; ++i) {
        const pane *n = &p->list[i];
        uint32_t top = n->out_y > y ? n->out_y : y;
        uint32_t end = n->out_y + n->source.height < y + rows ? n->out_y + n->source.height : y + rows;
        if (top >= end) {
            continue;
        }
        rot_status st = n->source.read(n->source.context, top - n->out_y, end - top,
                                       rgba + (size_t)(top - y) * stride + (size_t)n->out_x * 4U, stride);
        if (st != ROT_OK) {
            return st;
        }
    }
    return ROT_OK;
}

static rot_status read_bar(const rot_panes *p, size_t part, uint32_t from, uint32_t rows, uint8_t *rgba,
                           size_t stride) {
    size_t row = (size_t)p->out_width * 4U;
    uint8_t *bar = malloc(row * p->parts[part].mark_height);
    if (bar == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    rot_status st = rot_mark_draw(&p->marks[part], p->out_width, p->scale, bar, row);
    for (uint32_t r = 0U; st == ROT_OK && r < rows; ++r) {
        memcpy(rgba + (size_t)r * stride, bar + (size_t)(from + r) * row, row);
    }
    free(bar);
    return st;
}

static rot_status panes_read(void *context, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    rot_panes *p = context;
    uint64_t height = p->rows;
    for (size_t i = 0U; i < p->part_count; ++i) {
        height += p->parts[i].mark_height;
    }
    if (rgba == NULL || stride < (size_t)p->out_width * 4U || (uint64_t)y + rows > height) {
        return ROT_ERR_INVALID_ARG;
    }
    uint32_t end = y + rows;
    uint32_t bars = 0U; /* rows of all bars up to this part */
    for (size_t i = 0U; i < p->part_count; ++i) {
        const rot_page_part *part = &p->parts[i];
        const uint32_t edges[3] = {part->y_start - part->mark_height, part->y_start,
                                   part->y_start + (uint32_t)(part->bounds.y1 - part->bounds.y0)};
        bars += part->mark_height;
        for (uint32_t k = 0U; k < 2U; ++k) {
            uint32_t from = edges[k] > y ? edges[k] : y;
            uint32_t to = edges[k + 1U] < end ? edges[k + 1U] : end;
            if (from >= to) {
                continue;
            }
            uint8_t *at = rgba + (size_t)(from - y) * stride;
            rot_status st = k == 0U ? read_bar(p, i, from - edges[0], to - from, at, stride)
                                    : read_rows(p, from - bars, to - from, at, stride);
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    return ROT_OK;
}

/* The pane that has breaks, if nothing beside it went anywhere. */
static const pane *find_lead(const rot_panes *p) {
    const pane *lead = NULL;
    for (uint32_t i = 0U; i < p->count; ++i) {
        const pane *n = &p->list[i];
        rot_page_live live = {0};
        rot_page_live_info(n->page, &live);
        bool went = live.parts > 1U || live.active_width != (uint32_t)(n->box.x1 - n->box.x0) ||
                    live.active_height != (uint32_t)(n->box.y1 - n->box.y0);
        if (went && lead != NULL) {
            return NULL;
        }
        lead = went ? n : lead;
    }
    /* Break bars go across the picture, so no other pane may reach further down than its first part does. */
    for (uint32_t i = 0U; lead != NULL && i < p->count; ++i) {
        lead = p->list[i].box.y1 > lead->box.y1 && p->list[i].box.y0 < lead->box.y1 ? NULL : lead;
    }
    return lead;
}

/* The parts of the only pane that went anywhere, each as wide as the picture and with what is above and below the pane in the outer ones.
 * The breaks of several panes lie at different heights, so then the panes hold the bars and the picture is one part. */
static rot_status lay_out_parts(rot_panes *p, bool marks) {
    size_t n = 1U;
    const rot_page_part *own = NULL;
    if (p->lead != NULL) {
        own = rot_page_parts(p->lead->page, &n);
    }
    p->parts = calloc(n, sizeof *p->parts);
    p->marks = calloc(n, sizeof *p->marks);
    if (p->parts == NULL || p->marks == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    p->part_count = n;
    uint32_t bar = marks && n > 1U ? rot_mark_height(p->out_width, p->scale) : 0U;
    uint64_t bars = 0U;
    for (size_t i = 0U; i < n; ++i) {
        uint32_t from = i == 0U ? 0U : p->lead->out_y + own[i].y_start;
        uint32_t to = i + 1U < n ? p->lead->out_y + own[i + 1U].y_start : p->rows;
        rot_page_part *part = &p->parts[i];
        part->bounds = (rot_box){0, 0, (int32_t)p->out_width, (int32_t)(to - from)};
        part->averaged = own != NULL && own[i].averaged;
        part->lost_before = own != NULL ? own[i].lost_before : 0U;
        if (i > 0U && bar > 0U) {
            part->mark_y = (uint32_t)(from + bars);
            part->mark_height = bar;
            p->marks[i] = (rot_mark){.break_number = (uint32_t)i,
                                     .break_count = (uint32_t)(n - 1U),
                                     .lost_frames = part->lost_before,
                                     .rows_above = from};
            bars += bar;
        }
        if (from + bars > UINT32_MAX - p->rows) {
            return ROT_ERR_OVERFLOW;
        }
        part->y_start = (uint32_t)(from + bars);
    }
    for (uint32_t i = 0U; own == NULL && i < p->count; ++i) {
        size_t count = 0U;
        const rot_page_part *inner = rot_page_parts(p->list[i].page, &count);
        for (size_t k = 0U; k < count; ++k) {
            p->parts[0].averaged |= inner[k].averaged;
        }
    }
    return ROT_OK;
}

rot_status rot_panes_finish(rot_panes *p, bool marks, double scale, rot_row_source *out_source) {
    close_watch(p);
    p->scale = scale;
    p->lead = find_lead(p);
    bool broken = false;
    for (uint32_t i = 0U; i < p->count; ++i) {
        pane *n = &p->list[i];
        rot_status st = rot_page_finish(n->page, marks && p->lead == NULL, scale, &n->source);
        if (st != ROT_OK) {
            return st;
        }
        size_t parts = 0U;
        (void)rot_page_parts(n->page, &parts);
        broken |= n == p->lead && parts > 1U;
    }
    size_t tiles = (size_t)p->width / ROT_CANVAS_TILE + 2U;
    (void)rot_canvas_set_memory_budget(p->base, tiles * ROT_CANVAS_TILE * ROT_CANVAS_TILE * 4U);

    rot_status st = place_panes(p);
    if (st != ROT_OK) {
        return st;
    }
    cut_spans(p);
    for (uint32_t i = 0U; i < p->count; ++i) {
        p->list[i].out_x = map_x(p, p->list[i].box.x0);
    }
    st = find_tail(p, broken);
    if (st == ROT_OK) {
        st = find_fill(p);
    }
    if (st != ROT_OK) {
        return st;
    }
    p->rows = 0U;
    for (uint32_t i = 0U; i < p->span_count; ++i) {
        piece pieces[PANES_MAX + 1];
        uint32_t n = span_pieces(p, &p->spans[i], pieces);
        uint32_t end = pieces[n - 1U].to + pieces[n - 1U].rows + (p->height - p->tail);
        p->rows = end > p->rows ? end : p->rows;
    }
    st = lay_out_parts(p, marks);
    if (st != ROT_OK) {
        return st;
    }
    p->finished = true;
    const rot_page_part *last = &p->parts[p->part_count - 1U];
    *out_source = (rot_row_source){
        .width = p->out_width,
        .height = last->y_start + (uint32_t)(last->bounds.y1 - last->bounds.y0),
        .has_unseen = has_unseen(p),
        .context = p,
        .read = panes_read,
    };
    return ROT_OK;
}

const rot_page_part *rot_panes_parts(const rot_panes *p, size_t *out_count) {
    *out_count = p->finished ? p->part_count : 0U;
    return p->finished ? p->parts : NULL;
}
