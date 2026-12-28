#define _POSIX_C_SOURCE 200809L
#include "layer_clear.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <time.h>

#include "presentation-time-client-protocol.h"

bool rot_layer_font(ush_font_set *font) {
    *font = (ush_font_set){0};
    for (int fontconfig = 0; fontconfig < 2; fontconfig++) {
        ush_font_discover_config cfg = {.skip_fontconfig = !fontconfig, .face_limit = 1};
        if (ush_fonts_discover(&cfg, font) == USH_OK && font->count) {
            return true;
        }
        ush_font_set_deinit(font);
    }
    return false;
}

bool rot_layer_wait(ush_layer *layer, int cancel_fd, int timeout_ms) {
    ush_status st = ush_layer_prepare_read(layer);
    if (st == USH_ERR_BUSY) {
        return ush_layer_dispatch(layer) == USH_OK;
    }
    if (st != USH_OK) {
        return false;
    }
    st = ush_layer_flush(layer);
    struct pollfd fds[] = {
        {.fd = ush_layer_display_fd(layer), .events = POLLIN | (st == USH_ERR_BUSY ? POLLOUT : 0)},
        {.fd = cancel_fd, .events = POLLIN},
    };
    int n = st == USH_ERR_IO ? 0 : poll(fds, 2, timeout_ms);
    if (n <= 0 || fds[1].revents || (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL))) {
        bool retry = n < 0 && errno == EINTR;
        ush_layer_cancel_read(layer);
        return retry;
    }
    if (!(fds[0].revents & POLLIN)) {
        ush_layer_cancel_read(layer);
        return true;
    }
    return ush_layer_read_events(layer) == USH_OK && ush_layer_dispatch(layer) == USH_OK;
}

typedef struct clear_batch {
    size_t pending;
    bool discarded;
} clear_batch;

static void sync_output(void *data, struct wp_presentation_feedback *feedback, struct wl_output *output) {
    (void)data;
    (void)feedback;
    (void)output;
}

static void presented(void *data, struct wp_presentation_feedback *feedback, uint32_t hi, uint32_t lo, uint32_t ns,
                      uint32_t refresh, uint32_t seq_hi, uint32_t seq_lo, uint32_t flags) {
    (void)feedback;
    (void)hi;
    (void)lo;
    (void)ns;
    (void)refresh;
    (void)seq_hi;
    (void)seq_lo;
    (void)flags;
    clear_batch *batch = data;
    batch->pending--;
}

static void discarded(void *data, struct wp_presentation_feedback *feedback) {
    (void)feedback;
    clear_batch *batch = data;
    batch->discarded = true;
}

static const struct wp_presentation_feedback_listener listener = {
    .sync_output = sync_output,
    .presented = presented,
    .discarded = discarded,
};

static int64_t now_ms(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

bool rot_layer_clear_presented(ush_layer *layer, struct wp_presentation *presentation, const rot_layer_target *targets,
                               size_t count, int cancel_fd) {
    struct wp_presentation_feedback **feedback = calloc(count, sizeof *feedback);
    if (!feedback) {
        return false;
    }
    bool ok = false;
    clear_batch batch = {0};
    for (size_t i = 0; i < count; i++) {
        ush_layer_surface *surface = targets[i].surface;
        if (ush_layer_surface_set_glass(surface, NULL) != USH_OK ||
            ush_layer_surface_set_input_region(surface, USH_LAYER_INPUT_NONE, NULL, 0) != USH_OK ||
            ush_layer_surface_set_keyboard_interactivity(surface, USH_LAYER_KEYBOARD_NONE) != USH_OK) {
            goto done;
        }
        if (targets[i].captured) {
            feedback[i] = wp_presentation_feedback(presentation, ush_layer_surface_wl_surface(surface));
            if (!feedback[i] || wp_presentation_feedback_add_listener(feedback[i], &listener, &batch) < 0) {
                goto done;
            }
            batch.pending++;
        }
        /* Even a previous empty frame needs a fresh commit for this feedback object. */
        ush_layer_cpu_target_invalidate(targets[i].cpu);
        ush_status st = targets[i].cpu ? ush_layer_cpu_target_draw(targets[i].cpu, &(umber_frame){0})
                                       : ush_layer_surface_commit(surface);
        if (st != USH_OK) {
            goto done;
        }
    }
    int64_t deadline = now_ms() + 2000;
    while (batch.pending && !batch.discarded) {
        int64_t remaining = deadline - now_ms();
        if (remaining <= 0 || !rot_layer_wait(layer, cancel_fd, (int)remaining)) {
            goto done;
        }
    }
    ok = !batch.discarded;
done:
    for (size_t i = 0; i < count; i++) {
        if (feedback[i]) {
            wp_presentation_feedback_destroy(feedback[i]);
        }
    }
    free(feedback);
    return ok;
}
