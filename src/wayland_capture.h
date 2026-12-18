#ifndef ROTULUS_WAYLAND_CAPTURE_H
#define ROTULUS_WAYLAND_CAPTURE_H

#include "rotulus/rotulus.h"

typedef struct rot_wl_capture rot_wl_capture;

typedef struct rot_wl_caps {
    bool has_ext_image_copy;
    bool has_wlr_screencopy;
    bool has_xdg_output;
    uint32_t output_count;
} rot_wl_caps;

rot_status rot_wl_open(rot_wl_capture **out);
void rot_wl_close(rot_wl_capture *cap);
rot_wl_caps rot_wl_capabilities(const rot_wl_capture *cap);

/* Finds the output name containing rect; returns ROT_ERR_MIXED_SCALE if rect spans different scales. */
rot_status rot_wl_resolve_output(const rot_wl_capture *cap, rot_rect region, char *out_name, size_t out_name_cap,
                                 rot_rect *out_local_rect);

rot_status rot_wl_grab(rot_wl_capture *cap, rot_rect region, bool mask_cursor, rot_image *out);

#endif
