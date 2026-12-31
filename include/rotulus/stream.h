#ifndef ROTULUS_STREAM_H
#define ROTULUS_STREAM_H

#include <rotulus/rotulus.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Wayland output discovery and change-driven screen region streaming.
 * A stream holds one capture session and one buffer per output for its whole life,
 * delivering a frame only when the compositor reports that the output was redrawn.
 */
typedef struct rot_wl_capture rot_wl_capture;

typedef struct rot_wl_caps {
    bool has_ext_image_copy;
    bool has_wlr_screencopy;
    bool has_xdg_output;
    bool has_window_source; /* windows_only works */
    uint32_t output_count;
} rot_wl_caps;

/* Returns ROT_ERR_CANCELLED when a signal handler ran before the compositor had answered. */
rot_status rot_wl_open(rot_wl_capture **out);
void rot_wl_close(rot_wl_capture *cap);
rot_wl_caps rot_wl_capabilities(const rot_wl_capture *cap);

/* The name of the first output that region touches, and region from the corner of that output. */
rot_status rot_wl_resolve_output(const rot_wl_capture *cap, rot_rect region, char *out_name, size_t out_name_cap,
                                 rot_rect *out_local_rect);

rot_status rot_wl_grab(rot_wl_capture *cap, rot_rect region, rot_image *out);

typedef struct rot_screen_stream rot_screen_stream;

typedef struct rot_screen_stream_config {
    rot_rect region;
    double max_fps; /* 0 for every redraw */
    /*
     * Leaves out bars, notifications, wallpaper and whatever else is not a window of the workspace on the screen. The
     * fourth byte of a pixel is then its opacity: below 255 something else shows through or is there instead. A frame
     * comes with every refresh of the screen, changed or not. ROT_ERR_UNSUPPORTED without has_window_source.
     */
    bool windows_only;
} rot_screen_stream_config;

rot_status rot_screen_stream_open(rot_wl_capture *capture, const rot_screen_stream_config *cfg,
                                  rot_screen_stream **out);
void rot_screen_stream_close(rot_screen_stream *stream);
/* Output scale resolved for the stream's region (1.0 when unknown). */
double rot_screen_stream_scale(const rot_screen_stream *stream);
/* Where a frame shows each output that the region touches. Writes up to capacity boxes and returns how many there are. */
size_t rot_screen_stream_outputs(const rot_screen_stream *stream, rot_box *out, size_t capacity);
/* Waits up to timeout_ms; ROT_OK lends a frame, ROT_ERR_EMPTY times out, ROT_ERR_CANCELLED on signal.
 * After the first frame, ROT_ERR_UNSUPPORTED says that the region now shows another part of the outputs. */
rot_status rot_screen_stream_next(rot_screen_stream *stream, int timeout_ms, rot_frame *out);
/* Integrates with caller poll(); every ROT_OK must pair with finish_poll or cancel_poll. */
rot_status rot_screen_stream_prepare_poll(rot_screen_stream *stream, int *out_fd, short *out_events,
                                          int *out_timeout_ms);
rot_status rot_screen_stream_finish_poll(rot_screen_stream *stream, short revents, rot_frame *out);
/* Releases a prepared Wayland read without dispatching or advancing capture state. */
void rot_screen_stream_cancel_poll(rot_screen_stream *stream);

#ifdef __cplusplus
}
#endif

#endif
