#ifndef ROTULUS_CONFIG_H
#define ROTULUS_CONFIG_H

#include "rotulus/rotulus.h"

#include <stdio.h>

typedef enum rot_copy_mode {
    ROT_COPY_NONE = 0,
    ROT_COPY_PATH,
    ROT_COPY_IMAGE,
    ROT_COPY_TEXT,
    ROT_COPY_AUTO,
} rot_copy_mode;

/* Where something stands on an output: from 0, touching the left or upper edge, to 1, touching the other one. */
typedef struct rot_spot {
    float across, down;
} rot_spot;

enum { ROT_SPOT_TEXT = 16 };

typedef struct rot_config {
    double fps; /* most frames a second; 0 for every redraw of the screen */
    bool overlay_enabled;
    uint32_t overlay_color_rgba;
    uint32_t overlay_width;
    char output_dir[512];
    rot_image_format format;
    rot_copy_mode copy;
    bool notify;
    bool select_slurp;
    rot_copy_mode snip_copy;
    bool snip_notify;
    rot_copy_mode capture_copy;
    bool capture_notify;
    bool layers_excluded;
    bool motion; /* Things of the interface may move. */
    bool shelf_enabled, shelf_hint;
    uint32_t shelf_colour_rgba;
    char shelf_skin[16];
    char shelf_size[7];
    char shelf_place[ROT_SPOT_TEXT];
    char scroll_button[ROT_SPOT_TEXT]; /* "box" for beside the region, or a place. */
    bool scroll_escape, scroll_tray; /* What else ends a scroll: the key and an icon. */
    char text_languages[1024];
    char text_provider[258];
    bool text_ask_download;
    char actions_enabled[512]; /* Ids separated by commas. */
    uint32_t max_age_hours;
    uint32_t max_mb;
    bool marks;
} rot_config;

bool rot_config_path(const char *override, char *path, size_t cap, bool *explicit_path);
void rot_config_strip_comment(char *line);
/* Opens a regular file for reading and never waits. Anything else fails with EINVAL. */
FILE *rot_config_open(const char *path);
/* "include" or "exclude" */
bool rot_parse_layers(const char *value, bool *excluded);
/* The word of a corner, such as "bottom-right", or two shares such as "62.5% 100%", across and down. */
bool rot_parse_spot(const char *value, rot_spot *out);
void rot_print_spot(rot_spot place, char out[ROT_SPOT_TEXT]);
bool rot_parse_copy(const char *value, rot_copy_mode *out);
/* Set the value of a dotted name, as a line of the file would. */
bool rot_config_apply(rot_config *cfg, const char *name, char *value);
rot_config rot_config_default(void);
bool rot_parse_hex_rgba(const char *hex, uint32_t *out_rgba);
bool rot_parse_overlay_width(const char *s, uint32_t *out_width);
rot_status rot_config_load(const char *path_override, rot_config *out, char *err_buf, size_t err_cap);
void rot_default_config_path(char *buf, size_t cap);

#endif
