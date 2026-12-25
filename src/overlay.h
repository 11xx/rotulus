#ifndef ROTULUS_OVERLAY_H
#define ROTULUS_OVERLAY_H

#include "rotulus/rotulus.h"

typedef struct rot_overlay rot_overlay;

/* Opens 4 outside-the-region synced plain-fill strips via umber-shell ush_layer (1px outward gap). */
rot_status rot_overlay_open(const char *output_name, rot_rect local_region, uint32_t border_width, uint32_t locked_rgba,
                            uint32_t lost_rgba, rot_overlay **out);
void rot_overlay_set_locked(rot_overlay *ov, bool locked);
void rot_overlay_poll(rot_overlay *ov);
/* Prepares the overlay Wayland fd for caller poll(); returns fd >= 0 or -1 when unavailable. */
int rot_overlay_prepare_poll(rot_overlay *ov, short *out_events);
void rot_overlay_finish_poll(rot_overlay *ov, short revents);
void rot_overlay_close(rot_overlay *ov);

#endif
