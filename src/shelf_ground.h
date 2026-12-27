#ifndef ROT_SHELF_GROUND_H
#define ROT_SHELF_GROUND_H

#include <umber-shell/layer.h>

#include "shelf_layout.h"

enum { ROT_GROUND_CELL = 8, ROT_GROUND_COLUMNS = 115, ROT_GROUND_ROWS = 250, ROT_GROUND_CELLS = 115 * 250 };

typedef enum rot_ground_tone {
    ROT_GROUND_MIXED, /* unknown, or light and dark together */
    ROT_GROUND_LIGHT,
    ROT_GROUND_DARK,
} rot_ground_tone;

/* How bright the screen is beneath the controls, read in single samples and kept in memory only.
 * A cell holds the last reading of the bare screen. Cells are in surface units and count from the corner the pile
 * hangs in, so they keep their place at every size of the pile. */
typedef struct rot_shelf_ground {
    ush_layer_capture *capture;
    rot_shelf_box area;
    rot_shelf_layout sampled;
    rot_shelf_layout drawn; /* the frame on screen, whose pixels must not count */
    size_t first, count;
    float size;
    bool opened;
    bool answered; /* the first sample of this opening has ended or could not start */
    uint8_t cells[ROT_GROUND_CELLS]; /* 1 to 127, 0 unknown, high bit: covered by the pile */
} rot_shelf_ground;

void rot_ground_reset(rot_shelf_ground *ground);
/* Reads AREA, in surface units, of a surface laid out as LAYOUT, which lies at SCREEN on the output. */
void rot_ground_sample(rot_shelf_ground *ground, ush_layer *host, const char *output, ush_layer_rect screen,
                       rot_shelf_box area, const rot_shelf_layout *layout);
/* Samples once for an opened pile and once more whenever its rows have moved or a settings card has closed. */
void rot_ground_follow(rot_shelf_ground *ground, ush_layer *host, const char *output, int left, int top,
                       const rot_shelf_layout *layout, size_t count);
void rot_ground_cover(rot_shelf_ground *ground, const rot_shelf_layout *layout);
bool rot_ground_pending(const rot_shelf_ground *ground);
/* True once when a sample has ended, whether it succeeded or not. */
bool rot_ground_finish(rot_shelf_ground *ground);
void rot_ground_read(rot_shelf_ground *ground, const uint32_t *pixels, int width, int height);
rot_ground_tone rot_ground_under(const rot_shelf_ground *ground, const rot_shelf_layout *layout, rot_shelf_box box);

#endif
