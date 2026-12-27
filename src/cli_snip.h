#ifndef ROTULUS_CLI_SNIP_H
#define ROTULUS_CLI_SNIP_H

#include "cli_opts.h"
#include "store.h"
#include "wayland_capture.h"

int rot_cmd_snip(const rot_cli_opts *opts, const rot_config *cfg);
bool rot_prepare_replace(rot_cli_opts *opts, const rot_config *cfg, rot_origin *origin);
bool rot_output_bounds(const rot_wl_capture *wl, const char *monitor, rot_rect *rect);
bool rot_capture_origin(rot_origin *origin, const rot_wl_capture *wl, rot_rect rect, double scale);
bool rot_matches_snip(const rot_config *cfg, const rot_origin *origin, const rot_frame *frame);

#endif
