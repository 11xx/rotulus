#ifndef ROT_SHELF_LAYOUT_H
#define ROT_SHELF_LAYOUT_H

#include "actions.h"
#include "store.h"

enum { ROT_SHELF_ROWS = 8, ROT_SHELF_BUTTONS = 5 + ROT_ACTIONS_SHOWN };
/* No picture is open: the pointer has not reached one. */
#define ROT_SHELF_NO_ROW SIZE_MAX

typedef enum rot_shelf_action {
    ROT_SHELF_NONE,
    ROT_SHELF_PILE,
    ROT_SHELF_CARD,
    ROT_SHELF_CLOSE,
    ROT_SHELF_COPY,
    ROT_SHELF_SAVE,
    ROT_SHELF_REMOVE,
    ROT_SHELF_START_SCROLL,
    ROT_SHELF_TEXT,
    ROT_SHELF_SETTINGS,
    ROT_SHELF_PANEL,
    ROT_SHELF_STOP, /* Ends the scroll that is running. */
    ROT_SHELF_PROGRAM, /* The first action of another program that a picture shows, then the second. */
    ROT_SHELF_LAST_PROGRAM = ROT_SHELF_PROGRAM + ROT_ACTIONS_SHOWN - 1,
    /* Only drawn: the icons that a program can choose from. */
    ROT_ICON_PLAIN,
    ROT_ICON_SOUND,
    ROT_ICON_SEND,
    ROT_ICON_OPEN,
    ROT_ICON_EDIT,
    ROT_ICON_SEARCH,
} rot_shelf_action;

typedef struct rot_shelf_box {
    int x, y, w, h;
} rot_shelf_box;

typedef struct rot_shelf_control {
    rot_shelf_box box, stripe;
    rot_shelf_action action, icon;
    const char *label;
} rot_shelf_control;

/* Boxes are in layout units, SIZE surface pixels each, from the origin. PANEL, the origin and the surface are in
 * surface pixels. */
typedef struct rot_shelf_layout {
    const struct rot_skin *skin;
    float size;
    int width, height, surface_width, surface_height, origin_x, origin_y;
    int screen_x, screen_y; /* the surface on the output */
    int corner_x, corner_y; /* where the pile hangs, on the surface, from which everything counts */
    rot_shelf_box sample; /* the Scroll button that the settings show in its fixed place, in surface pixels */
    bool left, top, leaving;
    rot_shelf_box travel; /* what a movement can pass over, in surface pixels */
    rot_shelf_box pile[3], badge, close, settings, hint, bar, terms, panel;
    rot_shelf_box stop; /* the label on the pile while a scroll is running */
    rot_shelf_box cards[ROT_SHELF_ROWS];
    rot_shelf_control controls[ROT_SHELF_BUTTONS];
    size_t rows, actions, first, selected, wide;
} rot_shelf_layout;

typedef struct rot_shelf_result {
    rot_shelf_action action;
    char id[ROT_ID_LEN + 1];
    const char *label;
    int width;
    int64_t expires;
} rot_shelf_result;

typedef struct rot_shelf_motion {
    int edge[ROT_SHELF_BUTTONS], origin[ROT_SHELF_BUTTONS];
    size_t actions, wide;
    int64_t start, next;
    bool opening;
} rot_shelf_motion;

typedef struct rot_shelf_model {
    uint32_t colour_rgba;
    rot_shelf_motion *motion;
    const struct rot_shelf_moves *moves; /* NULL where nothing moves */
    bool still; /* the person wants no movement */
    const char *reading; /* the picture whose text is being read, or NULL */
    int64_t reading_since;
    int64_t now;
    rot_shelf_action hover;
    bool text_reporting;
    const struct rot_skin *skin;
    const char *size;
    const rot_config *shown;
    json_t *programs; /* What rot_actions_find gave. */
    struct rot_shelf_settings *settings; /* NULL while the settings card is closed. */
    const struct rot_shelf_settings
        *carried; /* NULL unless the pile is being dragged to another place, or its pictures still
                                                * follow. */
    int desk_x, desk_y; /* where the output is */
    rot_shelf_action pressed;
    float departure;
    const rot_item *items;
    const rot_shelf_result *result;
    size_t count, first, selected;
    int standing; /* the height an open pile already has, which it keeps. Another size costs a new buffer. */
    bool expanded;
    bool alone; /* the settings card without a pile */
    bool sampling; /* nothing is known yet of the ground beneath the controls */
    const char *text, *terms;
    const char *stop; /* what the pile says during a scroll, or NULL */
    bool stopping; /* the scroll was asked to end */
} rot_shelf_model;

typedef struct rot_shelf_hint {
    int64_t due, remaining, next;
    float departure;
} rot_shelf_hint;

void rot_shelf_tick(rot_shelf_hint *hint, bool open, bool held, int64_t now);
enum { ROT_SHELF_BOXES = ROT_SHELF_ROWS + 9 };
/* Every box a frame draws in, in surface pixels. */
size_t rot_shelf_boxes(const rot_shelf_layout *layout, rot_shelf_box *boxes);
/* Where the pointer stays with the pile, in surface pixels: also between two pictures, and between a picture and its
 * actions. */
enum { ROT_SHELF_TOUCHED = 5 };
size_t rot_shelf_touched(const rot_shelf_layout *layout, rot_shelf_box *boxes);
/* How far a frame reaches beyond those boxes. */
int rot_shelf_reach(const rot_shelf_layout *layout);
bool rot_shelf_inside(rot_shelf_box b, int x, int y);
static inline bool rot_shelf_is_program(rot_shelf_action action) {
    return action >= ROT_SHELF_PROGRAM && action <= ROT_SHELF_LAST_PROGRAM;
}
/* The icon that a program chose, or the plain one. */
rot_shelf_action rot_shelf_program_icon(const json_t *program);
void rot_shelf_finish(rot_shelf_result *result, bool success, int64_t now);
/* Where the Scroll button for REGION stands on an output: at PLACE if that is one clear of the region, and else beside
 * the region. With OVER it may cover the region if there is no room beside it. */
bool rot_shelf_button_position(rot_rect region, rot_rect output, const char *place, bool over, rot_rect *out);
/* PLACE is that of the pile on an output of WIDTH by HEIGHT. The surface covers all of it with the settings open. */
void rot_shelf_arrange(rot_shelf_layout *layout, const rot_shelf_model *model, int width, int height,
                       const char *place);
/* The place for a pile whose middle is at X and Y of an output, in surface pixels. Within SNAP of an edge or of the
 * middle of the output it takes that, and SNAPPED tells of it for each direction. */
rot_spot rot_shelf_spot(const rot_shelf_layout *layout, int width, int height, float x, float y, float snap,
                        bool snapped[2]);
/* The same for a box of which HALF is from its middle to its sides. */
rot_spot rot_spot_near(const float half[2], int width, int height, float x, float y, float snap, bool snapped[2]);
/* The box of the Scroll button in a fixed place, on the output. */
rot_shelf_box rot_shelf_button_at(rot_spot spot, int width, int height);
/* Carry the open row and the scroll position over to a changed list. A picture that left is followed by its
 * replacement, or by the next older one, which takes its place on screen. */
void rot_shelf_follow(rot_shelf_model *model, const rot_item *items, size_t count);
/* Every surface pixel that B touches. */
rot_shelf_box rot_shelf_outer(const rot_shelf_layout *layout, rot_shelf_box b);
/* X and Y are surface pixels. */
rot_shelf_action rot_shelf_hit(const rot_shelf_layout *layout, int x, int y, size_t *index);

#endif
