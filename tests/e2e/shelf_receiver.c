/* Reuse the native Umber Shell fixture, with PNG as the single-file payload. */
#define main ush_drag_fixture_main
int ush_drag_fixture_main(int argc, char **argv);
#include <tests/drag/test_drag.c>
#undef main

static void capture_mime(void *data, struct wl_data_offer *offer, const char *type) {
    fixture *f = data;
    mime(data, offer, type);
    f->raw |= !strcmp(type, "image/png");
}

static void capture_offer(void *data, struct wl_data_device *device, struct wl_data_offer *offer) {
    (void)device;
    static const struct wl_data_offer_listener listener = {
        .offer = capture_mime,
        .source_actions = actions,
        .action = action,
    };
    assert(wl_data_offer_add_listener(offer, &listener, data) == 0);
}

static void capture_enter(void *data, struct wl_data_device *device, uint32_t serial, struct wl_surface *surface,
                          wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *offer) {
    fixture *f = data;
    assert(f->uri && f->raw == f->single);
    if (f->single) {
        enter(data, device, serial, surface, x, y, offer);
    } else {
        f->offer = offer;
        wl_data_offer_accept(offer, serial, uri_mime);
        wl_data_offer_set_actions(offer, COPY, COPY);
    }
}

static void capture_drop(void *data, struct wl_data_device *device) {
    fixture *f = data;
    if (f->single) {
        f->readers[0] = receive(f->offer, "image/png");
    }
    drop(data, device);
}

static void drain(int fd, const char *path) {
    FILE *out = fopen(path, "wb");
    assert(out);
    assert(!fcntl(fd, F_SETFL, 0));
    char buffer[8192];
    ssize_t len;
    while ((len = read(fd, buffer, sizeof buffer)) > 0) {
        assert(fwrite(buffer, 1, (size_t)len, out) == (size_t)len);
    }
    assert(!len && !fclose(out));
    close(fd);
}

int main(int argc, char **argv) {
    assert(argc == 2 && getenv("XDG_RUNTIME_DIR") && !strcmp(getenv("XDG_RUNTIME_DIR"), "/run/nested"));
    fixture f = {.single = !strcmp(argv[1], "one"), .files = -1};
    static const struct wl_data_device_listener listener = {
        .data_offer = capture_offer,
        .enter = capture_enter,
        .leave = leave,
        .motion = motion,
        .drop = capture_drop,
        .selection = selection,
    };
    assert(ush_layer_open(NULL, &f.dst) == USH_OK && ush_layer_roundtrip(f.dst) == USH_OK);
    f.device = wl_data_device_manager_get_data_device(f.dst->data_manager, f.dst->seat);
    assert(wl_data_device_add_listener(f.device, &listener, &f) == 0);
    map(f.dst, 400, 360);
    puts("READY");
    fflush(stdout);
    while (f.files < 0) {
        assert(wl_display_dispatch(ush_layer_wl_display(f.dst)) >= 0);
    }
    assert(ush_layer_roundtrip(f.dst) == USH_OK);
    drain(f.files, "received.uris");
    if (f.single) {
        drain(f.readers[0], "received.png");
    }
    wl_data_device_release(f.device);
    ush_layer_close(f.dst);
    return 0;
}
