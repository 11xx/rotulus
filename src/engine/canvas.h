#ifndef ROT_ENGINE_CANVAS_H
#define ROT_ENGINE_CANVAS_H

#include "rotulus/rotulus.h"

/*
 * A picture that grows in every direction, held as 256 by 256 tiles of R, G, B and quality.
 * Quality 0 means never seen, 1 is a last resort, 255 the best sighting of that pixel.
 * Tiles past the memory budget are compressed (LZ4) into an unlinked file in the spill directory.
 * Coordinates are signed and may be negative; the caller keeps them within +-2^30.
 */

enum {
    ROT_CANVAS_TILE = 256,
    ROT_FIXED_CELL = 8,
};

typedef struct rot_canvas rot_canvas;

typedef struct rot_canvas_config {
    size_t memory_bytes; /* uncompressed tiles kept in memory; 0 selects 24 MiB */
    const char *spill_dir; /* NULL selects $XDG_CACHE_HOME/rotulus, then ~/.cache/rotulus */
} rot_canvas_config;

/* How good each part of a view is as a source. A pixel's quality is min(row[y], column[x]). */
typedef struct rot_view_quality {
    const uint8_t *row; /* view height entries, 0 skips, 1 fixed, 2..255 clean sighting */
    const uint8_t *column; /* view width entries, 0 skips, 1 fixed, 2..255 clean sighting */
    const uint8_t *fixed; /* NULL, or one byte per 8 by 8 cell, row by row; nonzero cells count as quality 1 */
} rot_view_quality;

typedef struct rot_canvas_stats {
    size_t tiles;
    size_t memory_bytes;
    uint64_t spilled_bytes;
} rot_canvas_stats;

rot_status rot_canvas_open(const rot_canvas_config *cfg, rot_canvas **out);
void rot_canvas_close(rot_canvas *canvas);
/* Adjusts the resident tile budget in place; 0 spills and frees all resident tiles. */
rot_status rot_canvas_set_memory_budget(rot_canvas *canvas, size_t memory_bytes);
/* Reading never writes, so it can replace only resident tiles that the spill file holds too. This writes the others,
 * unless every tile is resident. After a failure reads still work, through one scratch tile. */
rot_status rot_canvas_write_resident(rot_canvas *canvas);

/* The smallest box holding every seen pixel; false while nothing was painted. */
bool rot_canvas_bounds(const rot_canvas *canvas, rot_box *out);
rot_canvas_stats rot_canvas_statistics(const rot_canvas *canvas);

/* Paint, blend and merge change everything they cover or, when they fail, nothing. Between begin and end several of them
 * are one change, which end keeps or takes back. begin writes the resident tiles that only memory holds. */
rot_status rot_canvas_begin(rot_canvas *canvas);
void rot_canvas_end(rot_canvas *canvas, bool keep);

/* Writes the view's top left pixel at x, y. A pixel is replaced only by a strictly better sighting. */
rot_status rot_canvas_paint(rot_canvas *canvas, const rot_frame *view, int32_t x, int32_t y,
                            const rot_view_quality *quality);
/* Averages a view placed between pixels (Catmull-Rom) with channel-3 sentinels 0/1/2..255. */
rot_status rot_canvas_blend(rot_canvas *canvas, const rot_frame *view, double x, double y,
                            const rot_view_quality *quality);
/* Lowers every seen pixel in the box to quality 1, so any later sighting replaces it. A failure can leave a part of the
 * box lowered. Not between begin and end. */
rot_status rot_canvas_distrust(rot_canvas *canvas, rot_box box);
/* Paints all of src into dst, moved by dx, dy; the better sighting wins. src is unchanged. */
rot_status rot_canvas_merge(rot_canvas *dst, rot_canvas *src, int32_t dx, int32_t dy);

/* RGBA rows of the box; unseen pixels are four zero bytes, seen ones have alpha 255. */
rot_status rot_canvas_read(rot_canvas *canvas, rot_box box, uint8_t *rgba, size_t stride);
/* Luma of the box as rot_plane_from_frame computes it, and quality (0 where unseen). */
rot_status rot_canvas_read_luma(rot_canvas *canvas, rot_box box, uint8_t *luma, uint8_t *quality, size_t stride);

#endif
