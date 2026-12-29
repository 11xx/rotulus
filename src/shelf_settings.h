#ifndef ROT_SHELF_SETTINGS_H
#define ROT_SHELF_SETTINGS_H

#include <sys/types.h>

#include "config.h"
#include "shelf_picker.h"
#include "shelf_text.h"

struct rot_canvas;
struct rot_skin;

typedef enum rot_setting {
    ROT_SET_SKIN,
    ROT_SET_COLOUR,
    ROT_SET_SIZE,
    ROT_SET_HINT,
    ROT_SET_CORNER,
    ROT_SET_MOTION,
    ROT_SET_ACTIONS, /* The value of a choice is twice the place of the program, and one more for on. */
    ROT_SET_COPY,
    ROT_SET_LAYERS,
    ROT_SET_FOLDER,
    ROT_SET_LANGUAGES,
    ROT_SET_READER,
} rot_setting;

enum { ROT_SETTING_COUNT = ROT_SET_READER + 1 };

enum { ROT_PROGRAMS_LISTED = 6 };

typedef enum rot_part_kind {
    ROT_PART_NONE,
    ROT_PART_HEADING,
    ROT_PART_NOTE,
    ROT_PART_WARNING,
    ROT_PART_DERIVED,
    ROT_PART_PROGRAM, /* VALUE is its icon. */
    ROT_PART_BACK, /* The pointer reaches this kind and those after it. */
    ROT_PART_CHOICE,
    ROT_PART_FIELD,
    ROT_PART_HUE,
    ROT_PART_READER,
} rot_part_kind;

typedef struct rot_part {
    rot_part_kind kind;
    rot_setting setting;
    int value;
    const char *label, *aside; /* Smaller words at the right end of a choice. */
    rot_shelf_box box;
} rot_part;

typedef struct rot_shelf_settings {
    bool open, held; /* HELD keeps the card where it is while the pointer uses it. */
    int offset, lift; /* Surface pixels from the corner to the card. */
    int scroll, reach; /* Card units above the visible rows, and the most there can be. */
    float fit; /* Surface pixels for each card unit. */
    rot_shelf_box body;
    rot_part parts[104], hover, pressed;
    size_t count;
    rot_hsv hue;
    const char *home, *error;
    rot_shelf_text_notice reader;
    const rot_shelf_reader *readers;
    size_t reader_count;
    json_t *programs; /* By id. The card lists the first ROT_PROGRAMS_LISTED. */
    bool ask_readers; /* A choice was made that changes what they answer. */
    bool can_choose, alone; /* ALONE is the card without a pile. */
    char keep[32], folder[512], offer[256], others[80], lacks[64];
    /* The mark of the choice in force, on its way from the one before. */
    struct {
        bool known;
        int value;
        float x, y, w, h; /* what its box still lacks to the new one, in card units */
    } marks[ROT_SETTING_COUNT];
    rot_config saved; /* The file as last read. */
    uint32_t pending; /* Settings shown but not yet sent, one bit each. */
    bool saving;
    rot_setting sent;
    pid_t child, chooser;
    int child_fd, chooser_fd;
} rot_shelf_settings;

typedef enum rot_panel_event {
    ROT_PANEL_MOVE,
    ROT_PANEL_PRESS,
    ROT_PANEL_RELEASE,
} rot_panel_event;

/* The largest surface the card needs, before its place is known. */
rot_shelf_box rot_settings_room(rot_shelf_settings *st, const rot_shelf_model *model);
void rot_settings_arrange(rot_shelf_settings *st, rot_shelf_layout *layout, const rot_shelf_model *model);
void rot_settings_draw(struct rot_canvas *canvas);
/* Moves the marks for MS milliseconds. Returns whether any is still on its way. */
bool rot_settings_glide(rot_shelf_settings *st, const rot_config *shown, float ms);

void rot_settings_open(rot_shelf_settings *st, rot_config *shown);
void rot_settings_wheel(rot_shelf_settings *st, double value);
/* X and Y are surface pixels. Changes SHOWN at once. Returns the control that the caller has to act on. */
rot_part_kind rot_settings_pointer(rot_shelf_settings *st, rot_config *shown, const rot_shelf_layout *layout,
                                   rot_panel_event event, int x, int y);
/* The pointer was taken away. A colour being dragged stays as it is shown. */
void rot_settings_leave(rot_shelf_settings *st);
/* A language that the card offers, or NULL past the last. */
const char *rot_settings_language(int index);
/* The tags in the settings file that the card has no button for. */
void rot_settings_other_languages(const rot_config *cfg, char *out, size_t cap);
/* The name of a tag, or the tag itself. */
const char *rot_settings_language_name(const char *tag);
bool rot_settings_reads(const rot_config *cfg, int index);
/* Whether a choice is the one in force. */
bool rot_settings_chose(const rot_shelf_settings *st, const rot_config *cfg, const rot_part *part);
int rot_setting_value(const rot_shelf_settings *st, const rot_config *cfg, rot_setting setting);

/* Saving. SHOWN always equals the file plus the settings not yet confirmed. */
void rot_settings_change(rot_shelf_settings *st, rot_setting setting);
bool rot_settings_next(rot_shelf_settings *st, const rot_config *shown, const char **key, char *value, size_t cap);
/* FILE is NULL if it could not be read. A failure drops every unconfirmed change. */
void rot_settings_finish(rot_shelf_settings *st, rot_config *shown, bool success, const rot_config *file);
void rot_settings_reload(rot_shelf_settings *st, rot_config *shown, const rot_config *file);
/* Start the next save if none is running. */
void rot_settings_save(rot_shelf_settings *st, rot_config *shown, const char *config_path);
void rot_settings_saved(rot_shelf_settings *st, rot_config *shown, const char *config_path);
void rot_settings_chosen(rot_shelf_settings *st, rot_config *shown);
/* Blocks until every change is written. */
void rot_settings_close(rot_shelf_settings *st, rot_config *shown, const char *config_path);

#endif
