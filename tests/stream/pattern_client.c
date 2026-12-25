#define _GNU_SOURCE

#include "pattern.h"

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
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

typedef struct app_state {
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
    bool configured;
    bool got_scale;
    bool ready_sent;
    bool quit;

    client_buf bufs[2];
    int last_buf;

    bool burst_active;
    uint32_t burst_id;
    uint32_t burst_rem;
    int64_t burst_first_ns;
} app_state;

static int64_t monotonic_ns(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static void buf_release(void *data, struct wl_buffer *buf) {
    (void)buf;
    client_buf *cb = data;
    cb->busy = false;
}

static const struct wl_buffer_listener buf_listener = {
    .release = buf_release,
};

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
    int fd = memfd_create("rotulus-pattern", MFD_CLOEXEC);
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
    *cb = (client_buf){
        .buffer = b,
        .data = mem,
        .size = sz,
        .width = w,
        .height = h,
        .busy = false,
    };
    wl_buffer_add_listener(cb->buffer, &buf_listener, cb);
    return true;
}

static client_buf *acquire_buf(app_state *app, bool copy_prev) {
    int idx = app->bufs[0].busy ? 1 : 0;
    client_buf *cb = &app->bufs[idx];
    if (cb->buffer == NULL || cb->width != app->phys_w || cb->height != app->phys_h) {
        if (!buf_alloc(app->shm, app->phys_w, app->phys_h, cb)) {
            return NULL;
        }
    }
    if (copy_prev && app->last_buf >= 0 && app->last_buf != idx) {
        const client_buf *prev = &app->bufs[app->last_buf];
        if (prev->data != NULL && prev->size == cb->size) {
            memcpy(cb->data, prev->data, cb->size);
        }
    }
    app->last_buf = idx;
    return cb;
}

static void fill_rect(client_buf *cb, uint32_t id, uint32_t rx, uint32_t ry, uint32_t rw, uint32_t rh) {
    uint32_t x1 = (rx + rw > cb->width) ? cb->width : (rx + rw);
    uint32_t y1 = (ry + rh > cb->height) ? cb->height : (ry + rh);
    for (uint32_t y = ry; y < y1; ++y) {
        uint8_t *row = cb->data + (size_t)y * (size_t)cb->width * 4U;
        for (uint32_t x = rx; x < x1; ++x) {
            uint8_t rgb[3];
            stream_pattern_rgb(id, x, y, rgb);
            row[x * 4U + 0U] = rgb[2];
            row[x * 4U + 1U] = rgb[1];
            row[x * 4U + 2U] = rgb[0];
            row[x * 4U + 3U] = 255U;
        }
    }
}

static const struct wl_callback_listener frame_listener;

static int64_t commit_pattern(app_state *app, uint32_t id, uint32_t rx, uint32_t ry, uint32_t rw, uint32_t rh,
                              bool subrect, bool request_cb) {
    client_buf *cb = acquire_buf(app, subrect);
    if (cb == NULL) {
        return 0;
    }
    fill_rect(cb, id, rx, ry, rw, rh);
    if (app->viewport != NULL) {
        wp_viewport_set_destination(app->viewport, (int32_t)app->logical_w, (int32_t)app->logical_h);
    }
    wl_surface_attach(app->surface, cb->buffer, 0, 0);
    wl_surface_damage_buffer(app->surface, (int32_t)rx, (int32_t)ry, (int32_t)rw, (int32_t)rh);
    if (request_cb) {
        if (app->frame_cb != NULL) {
            wl_callback_destroy(app->frame_cb);
        }
        app->frame_cb = wl_surface_frame(app->surface);
        wl_callback_add_listener(app->frame_cb, &frame_listener, app);
    }
    cb->busy = true;
    wl_surface_commit(app->surface);
    wl_display_flush(app->display);
    return monotonic_ns();
}

static void on_frame_done(void *data, struct wl_callback *cb, uint32_t time) {
    (void)time;
    app_state *app = data;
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
    if (app->burst_active) {
        if (app->burst_rem == 0U) {
            app->burst_active = false;
            printf("DONE60 %lld %lld\n", (long long)app->burst_first_ns, (long long)monotonic_ns());
            fflush(stdout);
            return;
        }
        uint32_t id = app->burst_id;
        app->burst_id += 1U;
        app->burst_rem -= 1U;
        int64_t ts = commit_pattern(app, id, 0U, 0U, app->phys_w, app->phys_h, false, true);
        if (app->burst_first_ns == 0) {
            app->burst_first_ns = ts;
        }
    }
}

static const struct wl_callback_listener frame_listener = {
    .done = on_frame_done,
};

static void update_phys_size(app_state *app) {
    uint32_t s = app->scale_120 > 0U ? app->scale_120 : 120U;
    app->phys_w = (uint32_t)llround((double)app->logical_w * (double)s / 120.0);
    app->phys_h = (uint32_t)llround((double)app->logical_h * (double)s / 120.0);
}

static void frac_preferred_scale(void *data, struct wp_fractional_scale_v1 *fs, uint32_t scale) {
    (void)fs;
    app_state *app = data;
    app->scale_120 = scale;
    app->got_scale = true;
    if (app->configured) {
        update_phys_size(app);
        if (!app->ready_sent) {
            commit_pattern(app, 1U, 0U, 0U, app->phys_w, app->phys_h, false, true);
        }
    }
}

static const struct wp_fractional_scale_v1_listener frac_listener = {
    .preferred_scale = frac_preferred_scale,
};

static void wm_ping(void *data, struct xdg_wm_base *wm, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(wm, serial);
}

static const struct xdg_wm_base_listener wm_listener = {
    .ping = wm_ping,
};

static void xdg_surf_configure(void *data, struct xdg_surface *xs, uint32_t serial) {
    app_state *app = data;
    xdg_surface_ack_configure(xs, serial);
    if (app->logical_w == 0U || app->logical_h == 0U) {
        app->logical_w = 1280U;
        app->logical_h = 720U;
    }
    update_phys_size(app);
    bool first = !app->configured;
    app->configured = true;
    if (first) {
        commit_pattern(app, 1U, 0U, 0U, app->phys_w, app->phys_h, false, true);
    }
}

static const struct xdg_surface_listener xdg_surf_listener = {
    .configure = xdg_surf_configure,
};

static void toplevel_configure(void *data, struct xdg_toplevel *tl, int32_t w, int32_t h, struct wl_array *states) {
    (void)tl;
    (void)states;
    app_state *app = data;
    if (w > 0 && h > 0) {
        app->logical_w = (uint32_t)w;
        app->logical_h = (uint32_t)h;
    }
}

static void toplevel_close(void *data, struct xdg_toplevel *tl) {
    (void)tl;
    ((app_state *)data)->quit = true;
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
    app_state *app = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        uint32_t v = ver < 4U ? ver : 4U;
        app->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, v);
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

static const struct wl_registry_listener reg_listener = {
    .global = reg_global,
    .global_remove = reg_remove,
};

static void handle_command(app_state *app, const char *line) {
    uint32_t id = 0U;
    uint32_t rx = 0U;
    uint32_t ry = 0U;
    uint32_t rw = 0U;
    uint32_t rh = 0U;
    uint32_t cnt = 0U;
    if (strncmp(line, "QUIT", 4U) == 0) {
        app->quit = true;
    } else if (sscanf(line, "DRAW %u", &id) == 1) {
        int64_t ts = commit_pattern(app, id, 0U, 0U, app->phys_w, app->phys_h, false, false);
        printf("DRAWN %u %lld\n", id, (long long)ts);
        fflush(stdout);
    } else if (sscanf(line, "SUBDRAW %u %u %u %u %u", &id, &rx, &ry, &rw, &rh) == 5) {
        int64_t ts = commit_pattern(app, id, rx, ry, rw, rh, true, false);
        printf("DRAWN %u %lld\n", id, (long long)ts);
        fflush(stdout);
    } else if (sscanf(line, "STREAM60 %u %u", &id, &cnt) == 2 && cnt > 0U) {
        app->burst_active = true;
        app->burst_id = id + 1U;
        app->burst_rem = cnt - 1U;
        app->burst_first_ns = commit_pattern(app, id, 0U, 0U, app->phys_w, app->phys_h, false, true);
    }
}

static bool setup_wayland(app_state *app) {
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
    xdg_toplevel_set_title(app->toplevel, "rotulus-pattern-client");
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

static void teardown_wayland(app_state *app) {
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
    app_state app = {
        .scale_120 = 120U,
        .last_buf = -1,
    };
    if (!setup_wayland(&app)) {
        fprintf(stderr, "pattern_client: Wayland setup failed\n");
        teardown_wayland(&app);
        return 1;
    }

    char line_buf[256];
    size_t line_len = 0U;
    int wl_fd = wl_display_get_fd(app.display);
    while (!app.quit) {
        bool read_prepared = false;
        while (wl_display_prepare_read(app.display) != 0) {
            if (wl_display_dispatch_pending(app.display) < 0) {
                app.quit = true;
                break;
            }
        }
        if (app.quit) {
            break;
        }
        read_prepared = true;
        wl_display_flush(app.display);
        struct pollfd pfds[2] = {
            {.fd = wl_fd, .events = POLLIN},
            {.fd = STDIN_FILENO, .events = POLLIN},
        };
        int rc = poll(pfds, 2U, -1);
        if (rc < 0) {
            if (read_prepared) {
                wl_display_cancel_read(app.display);
            }
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if ((pfds[0].revents & POLLIN) != 0) {
            if (wl_display_read_events(app.display) < 0 || wl_display_dispatch_pending(app.display) < 0) {
                break;
            }
        } else if (read_prepared) {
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
