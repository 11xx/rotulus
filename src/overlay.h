#ifndef ROTULUS_OVERLAY_H
#define ROTULUS_OVERLAY_H

#include "rotulus/rotulus.h"

typedef struct rot_overlay rot_overlay;

/* Unless STILL, the border fades in and from one colour to the other, for which rot_overlay_timeout asks. */
/* Opens outside-the-region synced border strips across all intersecting outputs (1px outward gap). */
rot_status rot_overlay_open(const char *output_name, rot_rect local_region, uint32_t border_width, uint32_t locked_rgba,
                            uint32_t lost_rgba, bool still, rot_overlay **out);
/* Opens border strips for a global logical region across all intersecting outputs. */
rot_status rot_overlay_open_region(rot_rect global_region, uint32_t border_width, uint32_t locked_rgba,
                                   uint32_t lost_rgba, bool still, rot_overlay **out);
void rot_overlay_set_locked(rot_overlay *ov, bool locked);
/* Milliseconds until the next step of a fade, or -1. */
int rot_overlay_timeout(const rot_overlay *ov);
/* Prepares the overlay Wayland fd for caller poll(); returns fd >= 0 or -1 when unavailable. */
int rot_overlay_prepare_poll(rot_overlay *ov, short *out_events);
void rot_overlay_finish_poll(rot_overlay *ov, short revents);
void rot_overlay_close(rot_overlay *ov);

#endif
