#ifndef SCENES_SCORE_H
#define SCENES_SCORE_H

#include "engine/page.h"
#include "scenes.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/*
 * Scene runner and judge. Feeds frames from a scene into a rot_page engine,
 * verifies every metric against the scene's requirement table, and writes
 * truth/result/diff PNGs for failing scenes when requested.
 */

typedef struct sc_page_ops {
    rot_status (*open)(void *ctx, const rot_page_config *cfg, rot_page **out);
    void (*close)(rot_page *page);
    rot_status (*add)(rot_page *page, const rot_frame *frame, rot_page_step *out);
    rot_status (*finish)(rot_page *page, bool marks, double scale, rot_row_source *out_source);
    const rot_page_part *(*parts)(const rot_page *page, size_t *out_count);
} sc_page_ops;

typedef struct sc_run_opts {
    const char *spill_dir;
    const char *pictures_dir;
    const sc_page_ops *ops; /* NULL uses linked rot_page_* functions */
    void *ops_ctx;
    bool ignore_rss_limit; /* for sanitizer runs whose own shadow/quarantine exceeds 100 MB */
} sc_run_opts;

typedef struct sc_first_wrong {
    bool valid;
    uint32_t frame;
    double expected_x;
    double expected_y;
    int32_t reported_x;
    int32_t reported_y;
    uint32_t reported_part;
    rot_page_event event;
    double overlap_prev_pct;
    const char *why;
} sc_first_wrong;

typedef struct sc_result {
    const sc_spec *spec;
    bool passed;
    bool skipped;
    uint32_t frames;
    uint32_t parts;
    uint32_t breaks;
    double max_place_err_px;
    uint64_t diff_rows;
    uint64_t total_rows;
    uint64_t diff_pixels;
    uint64_t total_pixels;
    uint64_t seen_pixels;
    uint64_t shown_pixels;
    uint32_t false_joins;
    uint32_t good_joins;
    uint32_t lost_frames;
    uint32_t clipped_frames; /* placed on a part whose bounds leave some of the frame out */
    double avg_ms;
    double worst_ms;
    double peak_rss_mb;
    sc_first_wrong first_wrong;
    char reason[160];
} sc_result;

typedef struct sc_part_align {
    uint32_t part_id;
    uint32_t doc_index;
    int32_t origin_x;
    int32_t origin_y;
} sc_part_align;

/* Runs and scores one scene spec or an already-opened scene against opts->ops (or linked rot_page_*). */
sc_result sc_run_scene(const sc_spec *spec, const sc_run_opts *opts);
sc_result sc_run_scene_open(sc_scene *sc, const sc_run_opts *opts);

/* Benchmarks generator cost for one scene without running the page engine. */
bool sc_bench_generator(const sc_spec *spec, size_t *out_frames, double *out_gen_ms, bool *out_skipped);

/* Formats a single readable status line for stdout. */
void sc_format_result_line(const sc_result *res, char *buf, size_t cap);

/* Waits for a child and returns its exit status, or -1 when it did not exit or its status cannot be had. */
int sc_wait_child(pid_t pid);

/* Reads current process peak RSS in MiB (VmHWM, fallback ru_maxrss). */
double sc_peak_rss_mb(void);

/* Writes truth, result, and diff PNGs for a failing scene into dir. */
bool sc_write_diff_pngs(const char *dir, const sc_scene *sc, const rot_row_source *src, const rot_page_part *parts,
                        size_t part_count, const sc_part_align *aligns, uint8_t tol);

#endif
