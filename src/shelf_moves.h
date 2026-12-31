#ifndef ROT_SHELF_MOVES_H
#define ROT_SHELF_MOVES_H

#include "motion.h"
#include "shelf_layout.h"

/* Where the pile is drawn while it is on its way to its layout. The layout itself changes at once, and the pointer
 * always meets that, so nothing ever waits for a movement. Every value approaches its aim by the same share in the same
 * time, which needs no plan and turns around at any moment. Distances are layout units. */
/* How many pictures follow a pile that is carried. */
enum { ROT_TRAIL = 7 };

typedef struct rot_shelf_moves {
    int64_t last; /* the last step, or 0 at rest */
    int64_t next; /* when to draw again at the latest, or 0 at rest */
    bool paced; /* NEXT is when to draw, and not the latest */
    bool folding, leaving; /* asked for by the caller: rows return to the pile, the pile leaves its corner */
    bool closing; /* and the settings card goes */
    float whole; /* from 0, out of the corner, to 1 */
    float open; /* from 0, all rows on the pile, to 1 */
    float land; /* from 0, the newest picture above the pile, to 1 */
    float bar, bar_rise; /* the row of buttons: how much it shows, and its distance from the corner */
    float panel; /* the settings card */
    float slide_x, slide_y; /* what the pile still lacks to a new place, in surface pixels, with the card open */
    int home_x, home_y;
    bool homed; /* they are known */
    float trail[ROT_TRAIL][2]; /* how far each picture is behind the pile, in surface pixels, the nearest first */
    int trail_x, trail_y; /* where the pile was then, across all outputs */
    bool carried, trailing; /* those are known, and not all have arrived */
    float turn[2]; /* across and down, how much of a change of sides is to come: from 1, all mirrored, to 0 */
    bool left, top, sided, turning; /* the sides the pile hangs at, once they are known, and that it changes them */
    float near; /* the control of the card under the pointer */
    float glow[ROT_SHELF_LAST_PROGRAM + 1]; /* how much each action is lit */
    size_t rows;
    struct {
        char id[ROT_ID_LEN + 1];
        float rise, show; /* the distance from the corner, and the opacity */
    } cards[ROT_SHELF_ROWS];
    char newest[ROT_ID_LEN + 1], over[ROT_ID_LEN + 1];
} rot_shelf_moves;

/* One step towards LAYOUT, for a frame at NOW. */
void rot_shelf_move(rot_shelf_moves *moves, rot_shelf_layout *layout, const rot_shelf_model *model, int64_t now);
/* How far picture ROW is above its place, down being positive. */
float rot_shelf_card_drift(const rot_shelf_moves *moves, const rot_shelf_layout *layout, size_t row);
/* How far B, a part of the pile, is from its place across (0) or down (1) while the pile changes sides. */
float rot_shelf_turn(const rot_shelf_moves *moves, const rot_shelf_layout *layout, rot_shelf_box b, int axis);
float rot_shelf_bar_drift(const rot_shelf_moves *moves, const rot_shelf_layout *layout);

#endif
