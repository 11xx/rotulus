#ifndef ROTULUS_WAYLAND_CAPTURE_INTERNAL_H
#define ROTULUS_WAYLAND_CAPTURE_INTERNAL_H

#include "screen_stream_fmt.h"
#include "wayland_capture.h"

#include <wayland-client.h>

#include "color-management-v1-client-protocol.h"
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
    struct wp_color_management_output_v1 *color_output;
    struct wp_image_description_v1 *color_desc_obj;
    struct wp_image_description_info_v1 *color_info_obj;
    uint32_t registry_name;
    uint32_t output_version;
    uint32_t xdg_version;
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
    int32_t pend_logical_x;
    int32_t pend_logical_y;
    int32_t pend_logical_w;
    int32_t pend_logical_h;
    int32_t pend_phys_w;
    int32_t pend_phys_h;
    int32_t pend_transform;
    int32_t pend_int_scale;
    bool pend_has_logical;
    bool pend_dirty;
    rot_color_desc color;
    rot_color_desc pend_color;
    bool active;
    uint64_t gen;
} rot_wl_output;

typedef struct rot_wl_windows rot_wl_windows;

struct rot_wl_capture {
    struct wl_display *display;
    struct wl_registry *registry;
    bool has_layer_shell;
    bool has_presentation;
    struct wl_shm *shm;
    struct zxdg_output_manager_v1 *xdg_output_mgr;
    struct ext_image_copy_capture_manager_v1 *ext_copy_mgr;
    struct ext_output_image_capture_source_manager_v1 *ext_source_mgr;
    struct zwlr_screencopy_manager_v1 *wlr_mgr;
    struct wp_color_manager_v1 *color_mgr;
    uint32_t shm_name;
    uint32_t xdg_output_mgr_name;
    uint32_t xdg_output_mgr_version;
    uint32_t ext_copy_mgr_name;
    uint32_t ext_source_mgr_name;
    uint32_t wlr_mgr_name;
    uint32_t wlr_version;
    uint32_t color_mgr_name;
    uint32_t workspace_mgr_name;
    uint32_t window_source_mgr_name;
    rot_wl_windows *windows; /* Opened by the first stream that leaves other surfaces out. */
    rot_wl_output outputs[ROT_WL_MAX_OUTPUTS];
    size_t output_count;
    uint64_t topology_gen;
};

/* The windows of a workspace without anything above or below them, which Hyprland offers as a source. */
rot_status rot_wl_windows_open(rot_wl_capture *cap);
void rot_wl_windows_close(rot_wl_windows *windows);
/* WORKSPACE keeps what the output shows at the first call. NULL once it is gone. */
struct ext_image_capture_source_v1 *rot_wl_windows_source(const rot_wl_capture *cap, size_t output, void **workspace);

/* Ends with ROT_ERR_CANCELLED on a signal. A negative timeout is none. */
rot_status rot_wl_roundtrip(struct wl_display *dpy, int timeout_ms);
double rot_wl_output_scale(const rot_wl_output *o);
int32_t rot_wl_output_logical_w(const rot_wl_output *o);
int32_t rot_wl_output_logical_h(const rot_wl_output *o);
uint32_t rot_wl_output_upright_w(const rot_wl_output *o);
uint32_t rot_wl_output_upright_h(const rot_wl_output *o);
bool rot_wl_rects_intersect(rot_rect a, int32_t bx, int32_t by, int32_t bw, int32_t bh);
/* The outputs that REGION touches, the largest scale among them, and which of them has it first. */
rot_status rot_wl_pick_outputs(const rot_wl_capture *cap, rot_rect region, size_t *out_indices, size_t max_indices,
                               size_t *out_count, double *out_scale, size_t *out_sharpest);

#endif
