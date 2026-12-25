#ifndef ROT_SCREEN_STREAM_H
#define ROT_SCREEN_STREAM_H

#include "wayland_capture.h"

/*
 * A region of the screen as a stream of changes: one capture session and one buffer for its whole life,
 * and a frame only when the compositor reports that the output was redrawn.
 */
typedef struct rot_screen_stream rot_screen_stream;

typedef struct rot_screen_stream_config {
    rot_rect region;
    double max_fps; /* 0 for every redraw */
} rot_screen_stream_config;

rot_status rot_screen_stream_open(rot_wl_capture *capture, const rot_screen_stream_config *cfg,
                                  rot_screen_stream **out);
void rot_screen_stream_close(rot_screen_stream *stream);
/*
 * Waits at most timeout_ms. ROT_OK lends a frame until the next call; ROT_ERR_EMPTY means nothing changed
 * in time and the request stays pending; ROT_ERR_CANCELLED means a signal arrived.
 */
rot_status rot_screen_stream_next(rot_screen_stream *stream, int timeout_ms, rot_frame *out);

#endif
