#ifndef ROTULUS_WAYLAND_CAPTURE_INTERNAL_H
#define ROTULUS_WAYLAND_CAPTURE_INTERNAL_H

#include "wayland_capture.h"

#include <wayland-client.h>

#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "wlr-screencopy-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

enum {
    ROT_WL_MAX_OUTPUTS = 16,
};

typedef struct rot_wl_output {
    struct wl_output *output;
    struct zxdg_output_v1 *xdg_output;
    uint32_t registry_name;
    char name[64];
    int32_t logical_x;
    int32_t logical_y;
    int32_t logical_w;
    int32_t logical_h;
    int32_t phys_w;
    int32_t phys_h;
    int32_t transform;
    int32_t int_scale;
    bool has_logical;
    bool active;
    uint64_t gen;
} rot_wl_output;

struct rot_wl_capture {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_shm *shm;
    struct zxdg_output_manager_v1 *xdg_output_mgr;
    struct ext_image_copy_capture_manager_v1 *ext_copy_mgr;
    struct ext_output_image_capture_source_manager_v1 *ext_source_mgr;
    struct zwlr_screencopy_manager_v1 *wlr_mgr;
    uint32_t wlr_version;
    rot_wl_output outputs[ROT_WL_MAX_OUTPUTS];
    size_t output_count;
    uint64_t topology_gen;
};

double rot_wl_output_scale(const rot_wl_output *o);
int32_t rot_wl_output_logical_w(const rot_wl_output *o);
int32_t rot_wl_output_logical_h(const rot_wl_output *o);
bool rot_wl_rects_intersect(rot_rect a, int32_t bx, int32_t by, int32_t bw, int32_t bh);
rot_status rot_wl_pick_outputs(const rot_wl_capture *cap, rot_rect region, size_t *out_indices, size_t max_indices,
                               size_t *out_count, double *out_scale);

#endif
