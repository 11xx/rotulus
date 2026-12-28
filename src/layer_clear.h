#ifndef ROTULUS_LAYER_CLEAR_H
#define ROTULUS_LAYER_CLEAR_H

#include <umber-shell/layer.h>
#include <umber-shell/plat.h>

struct wp_presentation;

typedef struct rot_layer_target {
    ush_layer_surface *surface;
    ush_layer_cpu_target *cpu;
    bool captured;
} rot_layer_target;

/* The one sans-serif face the layers draw with, from the usual places or else from Fontconfig. */
bool rot_layer_font(ush_font_set *font);

/* Dispatch one batch or return false on cancellation, timeout or display failure. */
bool rot_layer_wait(ush_layer *layer, int cancel_fd, int timeout_ms);

/* Targets must be transparent and mapped. Leave them mapped until capture completes. Input on CANCEL_FD ends the wait.
 * A target without a CPU target must already have staged its strips and children as transparent.
 * Every target is cleared. Only captured ones must be presented, since a sleeping output presents nothing. */
bool rot_layer_clear_presented(ush_layer *layer, struct wp_presentation *presentation, const rot_layer_target *targets,
                               size_t count, int cancel_fd);

#endif
