/* Preloaded into rotulus: appends "nanoseconds program event" to $CAPTURE_LOG at each step of a capture. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>

enum { SURFACES = 64, ARGS = 20 };

typedef struct layer {
    void *surface;
    char name[32];
    bool dimmed;
} layer;

static layer layers[SURFACES];

static void *next(const char *name) {
    static void *(*find)(void *, const char *);
    if (!find) {
        void *sym = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
        sym = sym ? sym : dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
        memcpy(&find, &sym, sizeof find);
    }
    void *sym = find(RTLD_NEXT, name);
    if (!sym) {
        sym = find(dlopen("libwayland-client.so.0", RTLD_LAZY), name);
    }
    return sym;
}

static void note(const char *event, const char *detail) {
    const char *path = getenv("CAPTURE_LOG");
    if (!path) {
        return;
    }
    int saved = errno;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    char line[160];
    int n = snprintf(line, sizeof line, "%ld%09ld %s %s%s\n", ts.tv_sec, ts.tv_nsec, program_invocation_short_name,
                     event, detail);
    int fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t ignored = write(fd, line, (size_t)n);
        (void)ignored;
        close(fd);
    }
    errno = saved;
}

static layer *find_layer(void *surface, bool add) {
    for (size_t i = 0; i < SURFACES; i++) {
        if (layers[i].surface == surface || (add && !layers[i].surface)) {
            layers[i].surface = surface;
            return &layers[i];
        }
    }
    return NULL;
}

struct wl_proxy *wl_proxy_marshal_flags(struct wl_proxy *proxy, uint32_t opcode, const struct wl_interface *iface,
                                        uint32_t version, uint32_t flags, ...) {
    static __typeof__(wl_proxy_marshal_array_flags) *real;
    if (!real) {
        void *sym = next("wl_proxy_marshal_array_flags");
        memcpy(&real, &sym, sizeof real);
    }
    const struct wl_interface *own = wl_proxy_get_interface(proxy);
    union wl_argument args[ARGS] = {0};
    size_t n = 0;
    va_list list;
    va_start(list, flags);
    for (const char *s = own->methods[opcode].signature; *s; s++) {
        switch (*s) {
        case 'i':
        case 'h':
            args[n++].i = va_arg(list, int32_t);
            break;
        case 'u':
            args[n++].u = va_arg(list, uint32_t);
            break;
        case 'f':
            args[n++].f = va_arg(list, wl_fixed_t);
            break;
        case 's':
            args[n++].s = va_arg(list, const char *);
            break;
        case 'o':
        case 'n':
            args[n++].o = va_arg(list, struct wl_object *);
            break;
        case 'a':
            args[n++].a = va_arg(list, struct wl_array *);
            break;
        default:
            break;
        }
    }
    va_end(list);
    const char *method = own->methods[opcode].name;
    layer *l = NULL;
    if (!strcmp(method, "get_layer_surface") && (l = find_layer(args[1].o, true))) {
        snprintf(l->name, sizeof l->name, "%s", args[4].s);
        l->dimmed = false;
    } else if (!strcmp(method, "get_subsurface") && (l = find_layer(args[2].o, false))) {
        l->dimmed = true;
    } else if (!strcmp(own->name, "wl_surface") && !strcmp(method, "commit") && (l = find_layer(proxy, false))) {
        note(l->dimmed ? "draw " : "commit ", l->name);
    } else if (!strcmp(own->name, "ext_image_copy_capture_frame_v1")) {
        if (!strcmp(method, "capture") || !strcmp(method, "destroy")) {
            note("frame ", method);
        }
    }
    return real(proxy, opcode, iface, version, flags, args);
}

void wl_proxy_destroy(struct wl_proxy *proxy) {
    static __typeof__(wl_proxy_destroy) *real;
    if (!real) {
        void *sym = next("wl_proxy_destroy");
        memcpy(&real, &sym, sizeof real);
    }
    if (!strcmp(wl_proxy_get_class(proxy), "wp_presentation_feedback")) {
        note("presented", "");
    }
    real(proxy);
}

struct wl_display *wl_display_connect(const char *name) {
    static __typeof__(wl_display_connect) *real;
    if (!real) {
        void *sym = next("wl_display_connect");
        memcpy(&real, &sym, sizeof real);
    }
    struct wl_display *display = real(name);
    note("connected", "");
    return display;
}

int renameat2(int a, const char *from, int b, const char *to, unsigned flags) {
    static __typeof__(renameat2) *real;
    if (!real) {
        void *sym = next("renameat2");
        memcpy(&real, &sym, sizeof real);
    }
    int rc = real(a, from, b, to, flags);
    note("published", "");
    return rc;
}

/* Only the selector waits without a limit on exactly two descriptors. */
int poll(struct pollfd *fds, nfds_t count, int timeout) {
    static __typeof__(poll) *real;
    if (!real) {
        void *sym = next("poll");
        memcpy(&real, &sym, sizeof real);
    }
    if (count == 2 && timeout == -1) {
        note("listening", "");
    }
    return real(fds, count, timeout);
}

/* umber-shell looks libwayland up at run time, past the preloaded names. */
void *dlsym(void *lib, const char *name) {
    static const struct {
        const char *name;
        void (*fn)(void);
    } own[] = {
        {"wl_proxy_marshal_flags", (void (*)(void))wl_proxy_marshal_flags},
        {"wl_proxy_destroy", (void (*)(void))wl_proxy_destroy},
        {"wl_display_connect", (void (*)(void))wl_display_connect},
    };
    for (size_t i = 0; i < sizeof own / sizeof *own; i++) {
        if (!strcmp(name, own[i].name)) {
            void *sym;
            memcpy(&sym, &own[i].fn, sizeof sym);
            return sym;
        }
    }
    static void *(*real)(void *, const char *);
    if (!real) {
        void *sym = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
        sym = sym ? sym : dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
        memcpy(&real, &sym, sizeof real);
    }
    return real(lib, name);
}
