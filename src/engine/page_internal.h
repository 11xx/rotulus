#ifndef ROT_ENGINE_PAGE_INTERNAL_H
#define ROT_ENGINE_PAGE_INTERNAL_H

#include "engine/anchors.h"
#include "engine/crew.h"
#include "engine/motion.h"
#include "engine/page.h"
#include "engine/panes.h"

#ifndef ROT_HAVE_X86_AVX2
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define ROT_HAVE_X86_AVX2 1
#else
#define ROT_HAVE_X86_AVX2 0
#endif
#endif

#if defined(__has_attribute)
#define ROT_PAGE_HAS_TARGET_CLONES __has_attribute(target_clones)
#else
#define ROT_PAGE_HAS_TARGET_CLONES 0
#endif

#if ROT_HAVE_X86_AVX2 && defined(__x86_64__) && defined(__GLIBC__) && !defined(__EMSCRIPTEN__) &&                      \
    (ROT_PAGE_HAS_TARGET_CLONES || (defined(__GNUC__) && !defined(__clang__)))
#define ROT_AVX2_CLONES __attribute__((target_clones("avx2", "default")))
#else
#define ROT_AVX2_CLONES
#endif

enum {
    ROT_RECENT_POS_MAX = 32,
    ROT_COLD_CANVAS_BYTES = 4 * 256 * 1024,
    ROT_COORD_LIMIT = 1 << 29,
    ROT_CELL_FLAG_FIXED = 1,
    ROT_CELL_FLAG_PREV_FIXED = 2,
    ROT_MATCH_INLINE_HITS = 16,
    ROT_ANCHOR_FOOTPRINT_W = 24,
    ROT_ANCHOR_FOOTPRINT_H = 17,
};

typedef struct rot_page_pos {
    int32_t x;
    int32_t y;
} rot_page_pos;

typedef struct rot_cell_state {
    uint8_t same_streak;
    uint8_t contra_count;
    uint8_t diff_streak;
    uint8_t flags;
} rot_cell_state;

typedef struct rot_part_rec {
    uint32_t id;
    bool alive;
    bool warm;
    bool averaged;
    bool full_rect;
    rot_box cov;
    rot_canvas *canvas;
    uint32_t lost_before;
    int32_t last_x;
    int32_t last_y;
    double last_fx;
    double last_fy;
    bool has_vel;
    double vel_x;
    double vel_y;
    double jitter;
    uint32_t steady_moves;
    int32_t min_x;
    int32_t max_x;
    int32_t min_y;
    int32_t max_y;
    rot_page_pos recent[ROT_RECENT_POS_MAX];
    uint32_t recent_head;
    uint32_t recent_count;
} rot_part_rec;

/* How far apart the cells of repeating content lie, both 0 where it does not repeat both ways. */
typedef struct rot_grid {
    uint32_t x;
    uint32_t y;
} rot_grid;

typedef struct rot_match_hit {
    uint32_t part;
    int32_t x;
    int32_t y;
    double fx;
    double fy;
    bool exact;
    double score;
    uint32_t equal; /* blocks and pixels behind an exact match */
    uint64_t overlap;
} rot_match_hit;

typedef enum rot_match_kind {
    ROT_MATCH_NONE = 0,
    ROT_MATCH_AMBIGUOUS,
    ROT_MATCH_ONE,
    ROT_MATCH_JOIN,
} rot_match_kind;

typedef struct rot_match_result {
    rot_match_kind kind;
    rot_match_hit inline_hits[ROT_MATCH_INLINE_HITS];
    rot_match_hit *hits;
    size_t hit_count;
    size_t hit_cap;
} rot_match_result;

enum {
    ROT_CELL_SCAN_WORDS = 4, /* of cell_scan, for each cell of a row */
    ROT_CELL_ROWS = 32, /* of cells that are looked at together */
    ROT_CELL_PARTS = 16, /* in which they are shared out */
};

struct rot_page {
    rot_panes *panes; /* NULL once the whole view is known to be the page */
    bool paned; /* the panes hold everything */
    bool has_outputs; /* they do from the first view on */
    size_t memory_limit;
    char *spill_dir;
    size_t canvas_budget;
    size_t index_budget;
    uint32_t width;
    uint32_t height;
    uint32_t cells_w;
    uint32_t cells_h;
    size_t cell_count;
    rot_crew *crew; /* NULL for a view too small to share */
    rot_page_state state;
    bool finished;
    uint32_t active_part;
    bool prev_same_part;
    uint64_t prev_hash_a;
    uint64_t prev_hash_b;
    rot_page_step last_step;
    rot_status failed; /* why the page takes no more frames */
    bool unconfirmed_change; /* the last frame, at rest, differs from the page */

    bool has_held;
    rot_canvas *held_canvas;
    rot_anchor_index *held_index;
    int32_t held_x;
    int32_t held_y;
    double held_fx;
    double held_fy;
    bool held_has_vel;
    double held_vx;
    double held_vy;
    uint32_t held_moves;
    bool held_averaged;
    rot_page_pos held_positions[ROT_RECENT_POS_MAX];
    uint32_t held_pos_count;
    uint32_t lost_streak;

    rot_plane curr_plane;
    rot_plane prev_plane;
    rot_plane ref_plane;
    uint8_t *ref_qual;
    uint8_t *ref_mask;
    const rot_canvas *ref_cache_canvas;
    int32_t ref_cache_x;
    int32_t ref_cache_y;
    bool ref_cache_valid;
    bool ref_mask_valid;
    bool ref_any_masked;
    uint8_t *view_mask;
    bool view_mask_dirty;
    uint8_t *qual_row;
    uint8_t *qual_col;
    uint8_t *qual_two_row;
    uint8_t *qual_two_col;
    rot_cell_state *cells;
    uint8_t *fixed_cells;
    uint8_t *refresh_fixed;
    uint64_t *cell_scan; /* scratch for one row of cells in each part */
    uint8_t *cell_skipped; /* scratch for every row that is looked at, as the next one */
    struct cell_look *cell_looks;
    uint32_t fixed_count;
    rot_anchor_list curr_anchors;
    uint32_t curr_anchors_level_mask;

    bool curr_periods_valid;
    uint32_t curr_xlags[4];
    size_t curr_xn;
    uint32_t curr_ylags[4];
    size_t curr_yn;
    bool curr_grid_known;
    rot_grid curr_grid;
    double *period_scratch;
    uint8_t *foot_mask;
    bool curr_blank_valid;
    bool curr_is_blank;

    rot_anchor_index *index;
    rot_motion_work *motion;
    bool motion_target_prepared;

    rot_part_rec *parts;
    size_t part_count;
    size_t part_cap;

    rot_page_part *final_parts;
    uint32_t *final_part_ids;
    rot_mark *final_marks;
    size_t final_count;
    uint32_t final_width;
    uint32_t final_height;
    bool final_has_unseen;
    bool final_use_marks;
    double final_scale;
    uint8_t *bar_cache;
    size_t bar_cache_bytes;
    uint32_t bar_cache_break;

    rot_page_stats stats;
};

static inline void rot_page_invalidate_ref_cache(rot_page *page) {
    page->ref_cache_valid = false;
    page->ref_mask_valid = false;
}

/* Quality ramps, fixed-cell detection, mask building, and distrust helpers (page_fixed.c). */
void rot_page_build_ramps(rot_page *page);
uint8_t rot_page_estimate_bg(const rot_page *page);
size_t rot_page_cell_scratch_bytes(const rot_page *page);
rot_view_quality rot_page_view_quality(const rot_page *page);
rot_status rot_page_ensure_view_mask(rot_page *page, const uint8_t **out_mask);
void rot_page_record_recent(rot_part_rec *part, int32_t x, int32_t y);
rot_status rot_page_update_and_prepare_fixed(rot_page *page, rot_part_rec *part, int32_t x, int32_t y, int32_t dx,
                                             int32_t dy, bool exact, bool *out_ref_valid,
                                             const uint8_t **out_paint_fixed);
rot_status rot_page_distrust_frontier(rot_page *page, const rot_part_rec *part, int32_t x, int32_t y, int32_t dx,
                                      int32_t dy);
rot_status rot_page_refresh_frontier_fixed(rot_page *page, rot_part_rec *part, const rot_frame *frame, int32_t x,
                                           int32_t y, int32_t dx, int32_t dy, bool ref_valid);

/* Whole-page exact and approximate matching (page_match.c). */
void rot_page_match_result_free(rot_match_result *res);
size_t rot_page_period_scratch_bytes(const rot_page *page);
bool rot_page_curr_is_blank(rot_page *page, const uint8_t *curr_mask);
rot_status rot_page_read_ref(rot_page *page, rot_canvas *canvas, int32_t x, int32_t y);
rot_status rot_page_find_ref_anchors(rot_page *page, rot_canvas *canvas, int32_t x, int32_t y, rot_anchor_list *out);
rot_status rot_page_match_parts(rot_page *page, const uint8_t *curr_mask, rot_match_result *out);
rot_status rot_page_match_held(rot_page *page, const uint8_t *curr_mask, rot_match_hit *out_hit, bool *out_found,
                               bool *out_periodic);
rot_status rot_page_verify_join_overlap(rot_page *page, rot_part_rec *keep, rot_part_rec *drop, int32_t dx, int32_t dy,
                                        bool *out_ok);

#endif
