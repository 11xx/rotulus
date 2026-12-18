#ifndef ROTULUS_CURSOR_H
#define ROTULUS_CURSOR_H

#include "rotulus/rotulus.h"

enum {
    ROT_CURSOR_MARGIN_ABOVE = 16,
    ROT_CURSOR_MARGIN_BELOW = 40,
    ROT_CURSOR_MARGIN_BESIDE = 40,
    ROT_CURSOR_DEFAULT_TIMEOUT_MS = 20,
    ROT_CURSOR_DEFAULT_PATIENCE = 3,
};

typedef struct rot_cursor_pos {
    int32_t x;
    int32_t y;
    bool valid;
} rot_cursor_pos;

typedef struct rot_cursor_watcher {
    char socket_path[108];
    bool enabled;
    uint32_t silences;
    uint32_t patience;
    int timeout_ms;
} rot_cursor_watcher;

/* Initializes a watcher from the compositor environment, disabling itself when unavailable. */
void rot_cursor_watcher_init(rot_cursor_watcher *watcher);

/* Initializes a watcher against an explicit Unix socket path with bounded patience and timeout. */
void rot_cursor_watcher_init_path(rot_cursor_watcher *watcher, const char *socket_path, uint32_t patience,
                                  int timeout_ms);

/* Reads the logical pointer position, backing off permanently after consecutive failures. */
rot_cursor_pos rot_cursor_watcher_sample(rot_cursor_watcher *watcher);

/* Parses a Hyprland j/cursorpos JSON object into logical pointer coordinates. */
bool rot_cursor_parse_json(const char *json, size_t len, rot_cursor_pos *out);

/* Computes the clamped pixel Y-band [out_y0, out_y1) potentially painted by a software cursor. */
bool rot_cursor_damaged_band(rot_rect region, uint32_t frame_height, const rot_cursor_pos *samples, size_t sample_count,
                             uint32_t *out_y0, uint32_t *out_y1);

#endif
