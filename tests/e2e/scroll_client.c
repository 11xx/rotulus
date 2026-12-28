#define _GNU_SOURCE

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "xdg-shell-client-protocol.h"

typedef struct client_buf {
    struct wl_buffer *buffer;
    uint8_t *data;
    size_t size;
    uint32_t width;
    uint32_t height;
    bool busy;
} client_buf;

typedef struct scroll_app {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *wm_base;
    struct wp_viewporter *viewporter;
    struct wp_fractional_scale_manager_v1 *frac_mgr;

    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *toplevel;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *frac_scale;
    struct wl_callback *frame_cb;

    uint32_t logical_w;
    uint32_t logical_h;
    uint32_t scale_120;
    uint32_t phys_w;
    uint32_t phys_h;
    uint32_t view_x;
    uint32_t view_y;
    bool configured;
    bool got_scale;
    bool ready_sent;
    bool ack_pending;
    bool quit;
    bool hole;

    client_buf bufs[2];
} scroll_app;

static uint32_t hash_u32(uint32_t x) {
    x ^= x >> 16U;
    x *= 0x7FEB352DU;
    x ^= x >> 15U;
    x *= 0x846CA68BU;
    x ^= x >> 16U;
    return x;
}

static void doc_pixel_rgb(uint32_t dx, uint32_t dy, uint8_t rgb[3]) {
    uint32_t band = dy % 64U;
    /* Clean blank gutter rows every 64 px so strip cutting finds quiet rows cleanly. */
    if (band >= 50U) {
        rgb[0] = 246U;
        rgb[1] = 244U;
        rgb[2] = 238U;
        return;
    }
    uint32_t bx = dx / 12U;
    uint32_t by = dy / 16U;
    uint32_t lx = dx % 12U;
    uint32_t ly = dy % 16U;
    uint32_t h = hash_u32(bx * 73856093U ^ by * 19349663U ^ 0x9E3779B9U);
    if (lx >= 2U && lx < 10U && ly >= 3U && ly < 13U) {
        uint32_t bit = ((ly - 3U) / 2U) * 4U + ((lx - 2U) / 2U);
        if (((h >> (bit & 31U)) & 1U) != 0U) {
            rgb[0] = (uint8_t)(24U + ((h >> 8U) & 63U));
            rgb[1] = (uint8_t)(28U + ((h >> 14U) & 63U));
            rgb[2] = (uint8_t)(42U + ((h >> 20U) & 95U));
            return;
        }
    }
    rgb[0] = (uint8_t)(240U + (h & 7U));
    rgb[1] = (uint8_t)(238U + ((h >> 3U) & 7U));
    rgb[2] = (uint8_t)(230U + ((h >> 6U) & 7U));
}

static void buf_release(void *data, struct wl_buffer *buf) {
    (void)buf;
    ((client_buf *)data)->busy = false;
}

static const struct wl_buffer_listener buf_listener = {.release = buf_release};

static void buf_free(client_buf *cb) {
    if (cb->buffer != NULL) {
        wl_buffer_destroy(cb->buffer);
    }
    if (cb->data != NULL && cb->data != MAP_FAILED) {
        munmap(cb->data, cb->size);
    }
    *cb = (client_buf){0};
}

static bool buf_alloc(struct wl_shm *shm, uint32_t w, uint32_t h, client_buf *cb) {
    buf_free(cb);
    uint32_t stride = w * 4U;
    size_t sz = (size_t)stride * (size_t)h;
    int fd = memfd_create("rotulus-e2e-scroll", MFD_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    if (ftruncate(fd, (off_t)sz) < 0) {
        close(fd);
        return false;
    }
    void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        close(fd);
        return false;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)sz);
    close(fd);
    if (pool == NULL) {
        munmap(mem, sz);
        return false;
    }
    struct wl_buffer *b =
        wl_shm_pool_create_buffer(pool, 0, (int32_t)w, (int32_t)h, (int32_t)stride, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    if (b == NULL) {
        munmap(mem, sz);
        return false;
    }
    *cb = (client_buf){.buffer = b, .data = mem, .size = sz, .width = w, .height = h};
    wl_buffer_add_listener(cb->buffer, &buf_listener, cb);
    return true;
}

static const struct wl_callback_listener frame_listener;

static void render_view(scroll_app *app, bool report_ack) {
    int idx = app->bufs[0].busy ? 1 : 0;
    client_buf *cb = &app->bufs[idx];
    if (cb->buffer == NULL || cb->width != app->phys_w || cb->height != app->phys_h) {
        if (!buf_alloc(app->shm, app->phys_w, app->phys_h, cb)) {
            app->quit = true;
            return;
        }
    }
    for (uint32_t y = 0U; y < cb->height; ++y) {
        uint8_t *row = cb->data + (size_t)y * (size_t)cb->width * 4U;
        for (uint32_t x = 0U; x < cb->width; ++x) {
            uint8_t rgb[3];
            uint32_t dx = app->view_x + x;
            uint32_t dy = app->view_y + y;
            if (app->hole && dx >= 200U && dx < 296U && dy >= 1152U && dy < 1200U) {
                memset(rgb, 200, sizeof rgb);
            } else {
                doc_pixel_rgb(dx, dy, rgb);
            }
            row[(size_t)x * 4U + 0U] = rgb[2];
            row[(size_t)x * 4U + 1U] = rgb[1];
            row[(size_t)x * 4U + 2U] = rgb[0];
            row[(size_t)x * 4U + 3U] = 255U;
        }
    }
    if (app->viewport != NULL) {
        wp_viewport_set_destination(app->viewport, (int32_t)app->logical_w, (int32_t)app->logical_h);
    }
    wl_surface_attach(app->surface, cb->buffer, 0, 0);
    wl_surface_damage_buffer(app->surface, 0, 0, (int32_t)cb->width, (int32_t)cb->height);
    if (app->frame_cb != NULL) {
        wl_callback_destroy(app->frame_cb);
    }
    app->frame_cb = wl_surface_frame(app->surface);
    wl_callback_add_listener(app->frame_cb, &frame_listener, app);
    app->ack_pending = report_ack;
    cb->busy = true;
    wl_surface_commit(app->surface);
    wl_display_flush(app->display);
}

static void on_frame_done(void *data, struct wl_callback *cb, uint32_t time) {
    (void)time;
    scroll_app *app = data;
    if (cb == app->frame_cb) {
        app->frame_cb = NULL;
    }
    wl_callback_destroy(cb);
    if (!app->ready_sent) {
        if (app->frac_scale != NULL && !app->got_scale) {
            return;
        }
        app->ready_sent = true;
        printf("READY %u %u %u %u\n", app->phys_w, app->phys_h, app->logical_w, app->logical_h);
        fflush(stdout);
        return;
    }
    if (app->ack_pending) {
        app->ack_pending = false;
        printf("SHOWN %u %u\n", app->view_x, app->view_y);
        fflush(stdout);
    }
}

static const struct wl_callback_listener frame_listener = {.done = on_frame_done};

static void update_phys_size(scroll_app *app) {
    uint32_t s = app->scale_120 > 0U ? app->scale_120 : 120U;
    app->phys_w = (uint32_t)llround((double)app->logical_w * (double)s / 120.0);
    app->phys_h = (uint32_t)llround((double)app->logical_h * (double)s / 120.0);
}

static void frac_scale_cb(void *data, struct wp_fractional_scale_v1 *fs, uint32_t scale) {
    (void)fs;
    scroll_app *app = data;
    app->scale_120 = scale;
    app->got_scale = true;
    if (app->configured) {
        uint32_t old_w = app->phys_w;
        uint32_t old_h = app->phys_h;
        update_phys_size(app);
        if (!app->ready_sent || app->phys_w != old_w || app->phys_h != old_h) {
            render_view(app, false);
        }
    }
}

static const struct wp_fractional_scale_v1_listener frac_listener = {.preferred_scale = frac_scale_cb};

static void wm_ping(void *data, struct xdg_wm_base *wm, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(wm, serial);
}

static const struct xdg_wm_base_listener wm_listener = {.ping = wm_ping};

static void xdg_surf_configure(void *data, struct xdg_surface *xs, uint32_t serial) {
    scroll_app *app = data;
    xdg_surface_ack_configure(xs, serial);
    if (app->logical_w == 0U || app->logical_h == 0U) {
        app->logical_w = 1280U;
        app->logical_h = 720U;
    }
    update_phys_size(app);
    bool first = !app->configured;
    app->configured = true;
    if (first) {
        render_view(app, false);
    }
}

static const struct xdg_surface_listener xdg_surf_listener = {.configure = xdg_surf_configure};

static void toplevel_configure(void *data, struct xdg_toplevel *tl, int32_t w, int32_t h, struct wl_array *states) {
    (void)tl;
    (void)states;
    scroll_app *app = data;
    if (w > 0 && h > 0) {
        app->logical_w = (uint32_t)w;
        app->logical_h = (uint32_t)h;
    }
}

static void toplevel_close(void *data, struct xdg_toplevel *tl) {
    (void)tl;
    ((scroll_app *)data)->quit = true;
}

static void toplevel_bounds(void *data, struct xdg_toplevel *tl, int32_t w, int32_t h) {
    (void)data;
    (void)tl;
    (void)w;
    (void)h;
}

static void toplevel_caps(void *data, struct xdg_toplevel *tl, struct wl_array *caps) {
    (void)data;
    (void)tl;
    (void)caps;
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure,
    .close = toplevel_close,
    .configure_bounds = toplevel_bounds,
    .wm_capabilities = toplevel_caps,
};

static void reg_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
    (void)ver;
    scroll_app *app = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        app->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, 4U);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        app->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1U);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        app->wm_base = wl_registry_bind(reg, name, &xdg_wm_base_interface, 1U);
        xdg_wm_base_add_listener(app->wm_base, &wm_listener, app);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
        app->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1U);
    } else if (strcmp(iface, wp_fractional_scale_manager_v1_interface.name) == 0) {
        app->frac_mgr = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1U);
    }
}

static void reg_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data;
    (void)reg;
    (void)name;
}

static const struct wl_registry_listener reg_listener = {.global = reg_global, .global_remove = reg_remove};

static void handle_command(scroll_app *app, const char *line) {
    uint32_t x = 0U;
    uint32_t y = 0U;
    if (strncmp(line, "QUIT", 4U) == 0) {
        app->quit = true;
    } else if (sscanf(line, "HOLE %u", &x) == 1) {
        /* A part of the page that has not loaded yet. */
        app->hole = x != 0U;
        render_view(app, true);
    } else if (sscanf(line, "VIEW %u %u", &x, &y) == 2) {
        app->view_x = x;
        app->view_y = y;
        render_view(app, true);
    }
}

static bool setup_wayland(scroll_app *app) {
    app->display = wl_display_connect(NULL);
    if (app->display == NULL) {
        return false;
    }
    app->registry = wl_display_get_registry(app->display);
    wl_registry_add_listener(app->registry, &reg_listener, app);
    if (wl_display_roundtrip(app->display) < 0 || app->compositor == NULL || app->shm == NULL || app->wm_base == NULL) {
        return false;
    }
    app->surface = wl_compositor_create_surface(app->compositor);
    app->xdg_surface = xdg_wm_base_get_xdg_surface(app->wm_base, app->surface);
    xdg_surface_add_listener(app->xdg_surface, &xdg_surf_listener, app);
    app->toplevel = xdg_surface_get_toplevel(app->xdg_surface);
    xdg_toplevel_add_listener(app->toplevel, &toplevel_listener, app);
    xdg_toplevel_set_title(app->toplevel, "rotulus-e2e-scroll");
    xdg_toplevel_set_fullscreen(app->toplevel, NULL);
    if (app->viewporter != NULL) {
        app->viewport = wp_viewporter_get_viewport(app->viewporter, app->surface);
    }
    if (app->frac_mgr != NULL) {
        app->frac_scale = wp_fractional_scale_manager_v1_get_fractional_scale(app->frac_mgr, app->surface);
        wp_fractional_scale_v1_add_listener(app->frac_scale, &frac_listener, app);
    }
    wl_surface_commit(app->surface);
    wl_display_flush(app->display);
    return true;
}

static void teardown_wayland(scroll_app *app) {
    if (app->frame_cb != NULL) {
        wl_callback_destroy(app->frame_cb);
    }
    buf_free(&app->bufs[0]);
    buf_free(&app->bufs[1]);
    if (app->frac_scale != NULL) {
        wp_fractional_scale_v1_destroy(app->frac_scale);
    }
    if (app->viewport != NULL) {
        wp_viewport_destroy(app->viewport);
    }
    if (app->toplevel != NULL) {
        xdg_toplevel_destroy(app->toplevel);
    }
    if (app->xdg_surface != NULL) {
        xdg_surface_destroy(app->xdg_surface);
    }
    if (app->surface != NULL) {
        wl_surface_destroy(app->surface);
    }
    if (app->frac_mgr != NULL) {
        wp_fractional_scale_manager_v1_destroy(app->frac_mgr);
    }
    if (app->viewporter != NULL) {
        wp_viewporter_destroy(app->viewporter);
    }
    if (app->wm_base != NULL) {
        xdg_wm_base_destroy(app->wm_base);
    }
    if (app->shm != NULL) {
        wl_shm_destroy(app->shm);
    }
    if (app->compositor != NULL) {
        wl_compositor_destroy(app->compositor);
    }
    if (app->registry != NULL) {
        wl_registry_destroy(app->registry);
    }
    if (app->display != NULL) {
        wl_display_disconnect(app->display);
    }
}

int main(void) {
    scroll_app app = {.scale_120 = 120U};
    if (!setup_wayland(&app)) {
        fprintf(stderr, "scroll_client: Wayland setup failed\n");
        teardown_wayland(&app);
        return 1;
    }

    char line_buf[256];
    size_t line_len = 0U;
    int wl_fd = wl_display_get_fd(app.display);
    while (!app.quit) {
        while (wl_display_prepare_read(app.display) != 0) {
            if (wl_display_dispatch_pending(app.display) < 0) {
                app.quit = true;
                break;
            }
        }
        if (app.quit) {
            wl_display_cancel_read(app.display);
            break;
        }
        wl_display_flush(app.display);
        struct pollfd pfds[2] = {
            {.fd = wl_fd, .events = POLLIN},
            {.fd = STDIN_FILENO, .events = POLLIN},
        };
        int rc = poll(pfds, 2U, -1);
        if (rc < 0) {
            wl_display_cancel_read(app.display);
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if ((pfds[0].revents & POLLIN) != 0) {
            if (wl_display_read_events(app.display) < 0 || wl_display_dispatch_pending(app.display) < 0) {
                break;
            }
        } else {
            wl_display_cancel_read(app.display);
        }
        if ((pfds[1].revents & (POLLIN | POLLHUP)) != 0) {
            char ch = '\0';
            ssize_t n = read(STDIN_FILENO, &ch, 1U);
            if (n <= 0) {
                break;
            }
            if (ch == '\n') {
                line_buf[line_len] = '\0';
                handle_command(&app, line_buf);
                line_len = 0U;
            } else if (line_len + 1U < sizeof line_buf) {
                line_buf[line_len++] = ch;
            }
        }
    }
    teardown_wayland(&app);
    return 0;
}
