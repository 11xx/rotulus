#ifndef ROTULUS_PAGE_H
#define ROTULUS_PAGE_H

#include <rotulus/mark.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * A capture as it grows. Each frame is placed by exact matching when it can be proven, by approximate
 * matching when it cannot, and never by a guess: a view that fits nowhere starts a new part once capture
 * clearly went on there. A part that later meets an earlier one is joined to it.
 * Where only an area of the view scrolls, that area is followed by itself. The finished picture has it at full length
 * in the first view.
 */
typedef struct rot_page rot_page;

typedef struct rot_page_config {
    size_t memory_bytes; /* for the page and its index together; 0 selects a default for the view size */
    const char *spill_dir; /* NULL selects $XDG_CACHE_HOME/rotulus, then ~/.cache/rotulus */
    /* Where a view that spans several outputs shows each of them, since they are not redrawn at the same time. Each is
     * followed by itself. NULL or a single box for a view that changes as one. Copied. */
    const rot_box *outputs;
    size_t output_count;
} rot_page_config;

typedef enum rot_page_event {
    ROT_PAGE_SAME = 0, /* nothing moved and nothing changed */
    ROT_PAGE_FOLLOWED,
    ROT_PAGE_LOST, /* the frame is held; scrolling back recovers it */
    ROT_PAGE_BROKEN, /* capture went on in a new part */
    ROT_PAGE_JOINED, /* two parts turned out to be one */
} rot_page_event;

typedef struct rot_page_step {
    rot_page_event event;
    uint32_t part;
    int32_t x; /* where the view lies in that part */
    int32_t y;
    bool exact;
} rot_page_step;

/* One continuous piece of the capture, in the order of first sighting. */
typedef struct rot_page_part {
    rot_box bounds;
    bool averaged; /* some of it came from approximate matching, so its pixels are averages */
    uint32_t lost_before; /* frames that could not be placed before this part began */
    uint32_t y_start; /* first row in the finished picture */
    uint32_t mark_y;
    uint32_t mark_height; /* the bar above it in the finished picture; height 0 for none */
} rot_page_part;

typedef enum rot_page_state {
    ROT_STATE_EMPTY = 0,
    ROT_STATE_TRACKING,
    ROT_STATE_LOST,
} rot_page_state;

typedef struct rot_page_live {
    uint32_t parts;
    uint32_t active_width;
    uint32_t active_height;
    rot_page_state state;
    bool unconfirmed; /* the last view shows something new that nothing has confirmed: see rot_page_confirm */
} rot_page_live;

typedef struct rot_page_stats {
    uint32_t frames;
    uint32_t same;
    uint32_t exact;
    uint32_t approximate;
    uint32_t lost;
    uint32_t fixed_cells; /* 8 by 8 view cells recognised as not moving with the page */
    size_t memory_bytes; /* peak of everything the page holds */
    uint64_t spilled_bytes;
} rot_page_stats;

rot_status rot_page_open(const rot_page_config *cfg, rot_page **out);
void rot_page_close(rot_page *page);
/* All frames of a page have the same size. After any other failure than ROT_ERR_INVALID_ARG the page takes no more
 * frames and returns the same failure again. It can still be finished with what it has. */
rot_status rot_page_add(rot_page *page, const rot_frame *frame, rot_page_step *out);
/* Seeing the last view once more proves that something new in it, such as an image that has just loaded, is there to
 * stay. A frame that shows anything else is ignored. */
rot_status rot_page_confirm(rot_page *page, const rot_frame *frame);
rot_page_stats rot_page_statistics(const rot_page *page);
void rot_page_live_info(const rot_page *page, rot_page_live *out);

/* Lays the parts out one below the other, with a bar between them when marks is set. No frame may be added after. */
rot_status rot_page_finish(rot_page *page, bool marks, double scale, rot_row_source *out_source);
/* Valid after finish and until close. */
const rot_page_part *rot_page_parts(const rot_page *page, size_t *out_count);

#ifdef __cplusplus
}
#endif

#endif
