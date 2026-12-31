#ifndef ROT_ENGINE_PANES_H
#define ROT_ENGINE_PANES_H

#include "engine/motion.h"
#include "engine/page.h"

/*
 * Views of which only a part scrolls: a column beside a sidebar, a box inside a window, one of two monitors. Each such
 * pane is a page of its own. The finished picture is the first view with every pane at its full length in it.
 */

enum { ROT_PANES_MAX = 8 };

typedef enum rot_panes_state {
    ROT_PANES_WATCHING = 0,
    ROT_PANES_WHOLE, /* the whole view scrolls */
    ROT_PANES_FOUND,
} rot_panes_state;

/* What movements have shown about each 8 by 8 cell of a view. */
typedef struct rot_pane_votes {
    uint32_t cells_w;
    uint32_t cells_h;
    uint8_t *moved; /* it went along at least once */
    uint8_t *stood; /* it stood where something else should have come */
    uint8_t *other; /* it changed in some other way */
    uint32_t movements;
    int32_t dx; /* pixel (x, y) of the last view was at (x + dx, y + dy) in the one before */
    int32_t dy;
} rot_pane_votes;

/* Where curr shows a part of prev that has moved, adds that to votes and returns true. Cells with a nonzero byte in
 * taken are left out. mask is scratch, one byte a pixel. */
bool rot_pane_look(rot_motion_work *work, const rot_plane *prev, const rot_plane *curr, const uint8_t *taken,
                   uint8_t *mask, rot_pane_votes *votes);
/* The box that moved, in pixels, once there were that many movements. ROT_PANES_WHOLE stands also for a view that has no more than a header or a footer
 * standing still, which a page follows by itself. Beside other panes there is no such view. */
rot_panes_state rot_pane_box(const rot_pane_votes *votes, const uint8_t *taken, uint32_t movements, bool beside_others,
                             rot_box *out);
/* Moves the edges of a box of cells to the pixels where the last movement ends. */
void rot_pane_trim(const rot_plane *prev, const rot_plane *curr, const rot_pane_votes *votes, rot_box *box);

typedef struct rot_panes rot_panes;

/* Several outputs are panes from the start. Otherwise a pane is what turns out to scroll. */
rot_status rot_panes_open(const char *spill_dir, size_t memory_limit, const rot_box *outputs, size_t output_count,
                          rot_panes **out);
void rot_panes_close(rot_panes *panes);
/* Looks at a frame. With ROT_PANES_FOUND out says where it went, and only the panes take frames from then on. */
rot_status rot_panes_add(rot_panes *panes, const rot_frame *frame, rot_panes_state *out_state, rot_page_step *out);
/* How many frames there were until the panes were found. */
void rot_panes_count_frames(rot_panes *panes, uint32_t frames);
/* Decides on what there is so far, when no more frames come. */
rot_status rot_panes_settle(rot_panes *panes, rot_panes_state *out_state);
rot_status rot_panes_confirm(rot_panes *panes, const rot_frame *frame);
rot_page_stats rot_panes_statistics(const rot_panes *panes);
void rot_panes_live_info(const rot_panes *panes, rot_page_live *out);
rot_status rot_panes_finish(rot_panes *panes, bool marks, double scale, rot_row_source *out_source);
const rot_page_part *rot_panes_parts(const rot_panes *panes, size_t *out_count);

/* A page that takes its whole view for one (page.c). */
rot_status rot_page_open_plain(const rot_page_config *cfg, rot_page **out);

#endif
