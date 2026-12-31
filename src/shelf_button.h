#ifndef ROT_SHELF_BUTTON_H
#define ROT_SHELF_BUTTON_H

#include "shelf_ground.h"
#include "shelf_layer.h"
#include "shelf_layout.h"
#include "store.h"

typedef enum rot_button_role {
    ROT_BUTTON_SCROLL,
    ROT_BUTTON_STOP,
    ROT_BUTTON_SAVING, /* The scroll was asked to end. */
} rot_button_role;

typedef struct rot_shelf_button {
    rot_shelf_view view;
    rot_button_role role;
    char id[ROT_ID_LEN + 1];
    int64_t expires, colour_due;
    uint32_t colour;
    rot_rect region;
    rot_shelf_ground ground;
    bool over_region; /* The capture does not see the button. */
    bool pressed, over;
    bool changed; /* since it was last drawn */
    float show, glow;
    int64_t last, next; /* the last step of a movement, and when the next one is due */
} rot_shelf_button;

void rot_shelf_button_update(rot_shelf_button *button, const rot_item *item, bool snip);
/* During a scroll the button offers to end it, for as long as that takes. */
void rot_shelf_button_follow(rot_shelf_button *button, rot_shelf_run run, uint32_t colour_rgba);
bool rot_shelf_button_show(rot_shelf_button *button, rot_shelf_layer *layer, const rot_shelf_bus *bus,
                           const char *place);
/* The output that shows most of REGION, or else one whose NAMES starts with. False without a usable output. */
bool rot_shelf_output_of(ush_layer *host, rot_rect region, const char *names, ush_layer_output_info *out);
extern const rot_shelf_layout rot_button_alone;
rot_shelf_box rot_button_box(const struct rot_skin *skin);
/* It fades in, lights up under the pointer, and has faded out when its time is over. */
void rot_shelf_button_move(rot_shelf_button *button, bool still, int64_t now);
bool rot_shelf_button_draw(rot_shelf_button *button);

#endif
