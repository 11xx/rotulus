#ifndef ROT_SHELF_LAYOUT_H
#define ROT_SHELF_LAYOUT_H

#include "store.h"

enum { ROT_SHELF_ROWS = 8 };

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
} rot_shelf_action;

typedef struct rot_shelf_box {
    int x, y, w, h;
} rot_shelf_box;

typedef struct rot_shelf_control {
    rot_shelf_box box;
    rot_shelf_action action;
    const char *label;
} rot_shelf_control;

typedef struct rot_shelf_layout {
    int width, height;
    rot_shelf_box pile[3], badge, close, hint, bar, terms;
    rot_shelf_box cards[ROT_SHELF_ROWS];
    rot_shelf_control controls[6];
    size_t rows, actions, first, selected;
} rot_shelf_layout;

typedef struct rot_shelf_result {
    rot_shelf_action action;
    char id[ROT_ID_LEN + 1];
    const char *label;
    int width;
    int64_t expires;
} rot_shelf_result;

typedef struct rot_shelf_model {
    const rot_item *items;
    const rot_shelf_result *result;
    size_t count, first, selected;
    bool expanded;
    const char *text, *terms;
} rot_shelf_model;

void rot_shelf_finish(rot_shelf_result *result, bool success, int64_t now);
bool rot_shelf_button_position(rot_rect region, rot_rect output, rot_rect *out);
void rot_shelf_arrange(rot_shelf_layout *layout, const rot_shelf_model *model, int width, int height,
                       const char *corner);
rot_shelf_action rot_shelf_hit(const rot_shelf_layout *layout, int x, int y, size_t *index);

#endif
