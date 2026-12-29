#ifndef ROTULUS_BENEATH_H
#define ROTULUS_BENEATH_H

#include "cli_opts.h"
#include "wayland_capture_internal.h"

/* Pictures without the bars, notifications and other overlays that lie on a page. Hyprland can draw the windows of a
 * workspace alone, so wherever a window fills the region, the page is there however much covers it on the screen. */

bool rot_layers_excluded(const rot_cli_opts *opts, const rot_config *cfg);
const char *rot_layers_name(bool excluded);

typedef struct rot_shot {
    rot_screen_stream *stream;
    rot_image kept;
    rot_frame frame;
    double scale;
    bool layers_excluded;
} rot_shot;

/* Takes one picture. With EXCLUDE overlays stay out if that is possible, and layers_excluded says whether it was. The
 * pile gives way only if it would be in the picture: SHELF is its connection. Free the shot also after a failure. */
rot_status rot_shot_take(rot_wl_capture *wl, rot_rect region, bool exclude, bool slurped, int *shelf, rot_shot *out);
void rot_shot_free(rot_shot *shot);

/* A stream of the windows alone, with its first frame. NULL if something else is part of what the region shows. */
rot_screen_stream *rot_beneath_stream(rot_wl_capture *wl, rot_rect region, double fps, rot_frame *first);
/* Whether windows fill a frame of such a stream. */
bool rot_beneath_filled(const rot_frame *frame);
/* One more picture of the windows, or an error if they no longer fill the region. */
rot_status rot_beneath_grab(rot_wl_capture *wl, rot_rect region, rot_image *out);

#endif
