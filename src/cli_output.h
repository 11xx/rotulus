#ifndef ROTULUS_CLI_OUTPUT_H
#define ROTULUS_CLI_OUTPUT_H

#include "cli_opts.h"
#include "config.h"
#include "engine/writer.h"
#include "store.h"

#include <stdio.h>

typedef struct rot_cli_part {
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    bool averaged;
} rot_cli_part;

typedef struct rot_cli_gap {
    uint32_t after_y;
    uint32_t rejected_frames;
    uint32_t mark_y;
    uint32_t mark_height;
    char reason[32];
} rot_cli_gap;

typedef struct rot_cli_capture_stats {
    uint32_t attempted_frames;
    uint32_t accepted_frames;
    uint32_t duplicate_frames;
    uint32_t rejected_frames;
    uint32_t document_height;
    uint32_t document_travel;
    uint32_t frames;
    uint32_t same;
    uint32_t exact;
    uint32_t approximate;
    uint32_t lost;
    uint32_t fixed_cells;
    size_t memory_bytes;
    uint64_t spilled_bytes;
} rot_cli_capture_stats;

typedef struct rot_cli_result {
    const char *path;
    const char *format_name;
    const char *geometry;
    const rot_origin *origin;
    bool layers_excluded;
    uint32_t width;
    uint32_t height;
    bool unseen;
    const rot_cli_part *parts;
    size_t part_count;
    const rot_cli_gap *gaps;
    size_t gap_count;
    const rot_strip *strips;
    const char *strips_dir;
    size_t strip_count;
    const rot_cli_capture_stats *capture;
    rot_status error_status;
    const char *error_message;
    char recent_id[ROT_ID_LEN + 1]; /* set by the commit when the picture joined the recent ones */
} rot_cli_result;

/* Resolves the concrete output format via rot_picture_format, rejecting JXL on stdout. */
rot_status rot_cli_choose_format(rot_image_format requested, const char *out_path, const rot_row_source *source,
                                 rot_image_format *out);

/* Refuses outputs of which one would replace another or stand where its folder has to be. */
bool rot_cli_destinations_apart(const rot_cli_opts *opts);

/* Exclusively claims a unique timestamped filename under dir (or default Screenshots dir). */
rot_status rot_cli_reserve_output_path(const char *dir, const char *kind, const char *ext, char *out_path,
                                       size_t out_cap);

void rot_cli_emit_json(FILE *fp, const rot_cli_result *res);
void rot_cli_emit_strips_json(FILE *fp, const rot_cli_result *res);

/* Adapts a borrowed rot_frame into a streaming RGBA rot_row_source. */
rot_row_source rot_cli_frame_row_source(const rot_frame *frame);

/* Writes strips (and strips.json) first, then the picture, then --result-json atomically. */
int rot_cli_commit_capture(const rot_cli_opts *opts, const rot_config *cfg, const rot_row_source *source,
                           rot_cli_result *res, rot_image_format requested_fmt, const char *default_kind);

#endif
