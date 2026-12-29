#define _GNU_SOURCE
#include "beneath.h"

#include <math.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <jansson.h>

#include "cli_snip.h"
#include "shelf_socket.h"

enum { ANSWER_MS = 200, FRAME_MS = 500, MAX_LAYERS = 64 };

bool rot_layers_excluded(const rot_cli_opts *opts, const rot_config *cfg) {
    return opts->layers ? !strcmp(opts->layers, "exclude") : cfg->layers_excluded;
}

const char *rot_layers_name(bool excluded) {
    return excluded ? "excluded" : "included";
}

/* Hyprland answers a question on a socket and closes it. */
static json_t *ask(const char *question) {
    const char *runtime = getenv("XDG_RUNTIME_DIR"), *instance = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    int n = runtime && instance
                ? snprintf(addr.sun_path, sizeof addr.sun_path, "%s/hypr/%s/.socket.sock", runtime, instance)
                : -1;
    int fd = n > 0 && (size_t)n < sizeof addr.sun_path ? socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0) : -1;
    if (fd < 0) {
        return NULL;
    }
    json_t *answer = NULL;
    char *text = NULL;
    size_t len = 0, room = 0;
    size_t size = strlen(question);
    if (!connect(fd, (struct sockaddr *)&addr, sizeof addr) &&
        send(fd, question, size, MSG_NOSIGNAL) == (ssize_t)size) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        while (poll(&pfd, 1, ANSWER_MS) > 0) {
            if (room - len < 65536) {
                char *more = realloc(text, room = len + 262144);
                if (!more) {
                    break;
                }
                text = more;
            }
            ssize_t got = read(fd, text + len, room - len);
            if (got <= 0) {
                answer = got ? NULL : json_loadb(text, len, 0, NULL);
                break;
            }
            len += (size_t)got;
        }
    }
    free(text);
    close(fd);
    return answer;
}

static rot_rect box_of(json_t *x, json_t *y, json_t *w, json_t *h) {
    return (rot_rect){.x = (int32_t)json_integer_value(x),
                      .y = (int32_t)json_integer_value(y),
                      .width = json_integer_value(w) > 0 ? (uint32_t)json_integer_value(w) : 0,
                      .height = json_integer_value(h) > 0 ? (uint32_t)json_integer_value(h) : 0};
}

/* A special workspace and pinned windows lie above the workspace and are not part of it. */
static bool other_windows(rot_rect region) {
    json_t *monitors = ask("j/monitors"), *clients = ask("j/clients");
    bool found = !json_is_array(monitors) || !json_is_array(clients);
    size_t i;
    json_t *item;
    json_array_foreach(monitors, i, item) {
        double scale = json_number_value(json_object_get(item, "scale"));
        rot_rect box = box_of(json_object_get(item, "x"), json_object_get(item, "y"), json_object_get(item, "width"),
                              json_object_get(item, "height"));
        if (json_integer_value(json_object_get(item, "transform")) % 2) {
            uint32_t turned = box.width;
            box.width = box.height;
            box.height = turned;
        }
        box.width = scale > 0 ? (uint32_t)ceil(box.width / scale) : box.width;
        box.height = scale > 0 ? (uint32_t)ceil(box.height / scale) : box.height;
        /* With none open the name is empty. */
        const char *special = json_string_value(json_object_get(json_object_get(item, "specialWorkspace"), "name"));
        found |= (!special || *special) && rot_shelf_intersects(box, region);
    }
    json_array_foreach(clients, i, item) {
        json_t *at = json_object_get(item, "at"), *size = json_object_get(item, "size");
        found |= json_is_true(json_object_get(item, "pinned")) &&
                 rot_shelf_intersects(box_of(json_array_get(at, 0), json_array_get(at, 1), json_array_get(size, 0),
                                             json_array_get(size, 1)),
                                      region);
    }
    json_decref(monitors);
    json_decref(clients);
    return found;
}

static bool hole_in(const rot_image *image, rot_rect region, rot_rect box) {
    double sx = (double)image->width / region.width, sy = (double)image->height / region.height;
    double left = floor(((double)box.x - region.x) * sx), top = floor(((double)box.y - region.y) * sy);
    double right = ceil(((double)box.x + box.width - region.x) * sx);
    double bottom = ceil(((double)box.y + box.height - region.y) * sy);
    uint32_t x0 = left > 0 ? (uint32_t)left : 0, y0 = top > 0 ? (uint32_t)top : 0;
    uint32_t x1 = right < image->width ? (uint32_t)right : image->width;
    uint32_t y1 = bottom < image->height ? (uint32_t)bottom : image->height;
    for (uint32_t y = y0; y < y1; y++) {
        const uint8_t *row = image->rgba + y * image->stride;
        for (uint32_t x = x0; x < x1; x++) {
            if (row[x * 4 + 3] != 255) {
                return true;
            }
        }
    }
    return false;
}

/* Whether an overlay lies where no window hides what is behind it, so that only the screen shows what is there. */
static bool overlay_on_hole(const rot_image *image, rot_rect region) {
    json_t *outputs = ask("j/layers");
    bool found = !json_is_object(outputs);
    const char *name, *level;
    json_t *output, *layers, *layer;
    size_t i;
    json_object_foreach(outputs, name, output) {
        json_object_foreach(json_object_get(output, "levels"), level, layers) {
            json_array_foreach(layers, i, layer) {
                const char *space = json_string_value(json_object_get(layer, "namespace"));
                rot_rect box = box_of(json_object_get(layer, "x"), json_object_get(layer, "y"),
                                      json_object_get(layer, "w"), json_object_get(layer, "h"));
                /* Those of rotulus give way by themselves. Levels 0 and 1 lie behind the windows. */
                found |= atoi(level) > 1 && !(space && !strncmp(space, "rotulus-", 8)) &&
                         rot_shelf_intersects(box, region) && hole_in(image, region, box);
            }
        }
    }
    json_decref(outputs);
    return found;
}

bool rot_beneath_filled(const rot_frame *frame) {
    for (uint32_t y = 0; y < frame->height; y++) {
        const uint8_t *row = frame->pixels + y * frame->stride;
        uint8_t all = 255;
        for (uint32_t x = 0; x < frame->width; x++) {
            all &= row[x * 4 + 3];
        }
        if (all != 255) {
            return false;
        }
    }
    return true;
}

static rot_status windows_stream(rot_wl_capture *wl, rot_rect region, double fps, rot_screen_stream **stream,
                                 rot_frame *first) {
    const rot_screen_stream_config cfg = {.region = region, .max_fps = fps, .windows_only = true};
    rot_status st = rot_screen_stream_open(wl, &cfg, stream);
    if (st == ROT_OK && (st = rot_screen_stream_next(*stream, FRAME_MS, first)) != ROT_OK) {
        rot_screen_stream_close(*stream);
    }
    return st;
}

static rot_status windows_image(rot_wl_capture *wl, rot_rect region, rot_image *out, double *scale) {
    rot_screen_stream *stream;
    rot_frame frame;
    rot_status st = windows_stream(wl, region, 0, &stream, &frame);
    if (st != ROT_OK) {
        return st;
    }
    *scale = rot_screen_stream_scale(stream);
    rot_image image;
    st = rot_image_alloc(frame.width, frame.height, &image);
    if (st == ROT_OK) {
        size_t red = frame.bgr ? 2 : 0;
        for (uint32_t y = 0; y < frame.height; y++) {
            const uint8_t *from = frame.pixels + y * frame.stride;
            uint8_t *to = image.rgba + y * image.stride;
            for (uint32_t x = 0; x < frame.width; x++, from += 4, to += 4) {
                to[0] = from[red];
                to[1] = from[1];
                to[2] = from[2 - red];
                to[3] = from[3];
            }
        }
        *out = image;
    }
    rot_screen_stream_close(stream);
    return st;
}

static rot_frame frame_of(const rot_image *image) {
    return (rot_frame){.width = image->width, .height = image->height, .stride = image->stride, .pixels = image->rgba};
}

rot_status rot_beneath_grab(rot_wl_capture *wl, rot_rect region, rot_image *out) {
    double scale;
    rot_image image = {0};
    rot_status st = windows_image(wl, region, &image, &scale);
    rot_frame frame = frame_of(&image);
    if (st == ROT_OK && !rot_beneath_filled(&frame)) {
        rot_image_free(&image);
        st = ROT_ERR_UNSUPPORTED;
    }
    if (st == ROT_OK) {
        *out = image;
    }
    return st;
}

rot_screen_stream *rot_beneath_stream(rot_wl_capture *wl, rot_rect region, double fps, rot_frame *first) {
    rot_screen_stream *stream;
    if (!rot_wl_capabilities(wl).has_window_source || other_windows(region) ||
        windows_stream(wl, region, fps, &stream, first) != ROT_OK) {
        return NULL;
    }
    if (!rot_beneath_filled(first)) {
        rot_screen_stream_close(stream);
        return NULL;
    }
    return stream;
}

/* Puts the windows over a picture of the screen. What no window hides stays as the screen shows it. */
static rot_status lay_windows(rot_shot *shot, const rot_image *windows) {
    if (shot->frame.width != windows->width || shot->frame.height != windows->height) {
        return ROT_OK;
    }
    rot_image image;
    rot_status st = rot_image_alloc(windows->width, windows->height, &image);
    if (st != ROT_OK) {
        return st;
    }
    size_t red = shot->frame.bgr ? 2 : 0;
    for (uint32_t y = 0; y < image.height; y++) {
        const uint8_t *screen = shot->frame.pixels + y * shot->frame.stride;
        const uint8_t *window = windows->rgba + y * windows->stride;
        uint8_t *to = image.rgba + y * image.stride;
        for (uint32_t x = 0; x < image.width; x++, screen += 4, window += 4, to += 4) {
            bool above = window[3] == 255;
            to[0] = above ? window[0] : screen[red];
            to[1] = above ? window[1] : screen[1];
            to[2] = above ? window[2] : screen[2 - red];
            to[3] = 255;
        }
    }
    rot_image_free(&shot->kept);
    shot->kept = image;
    shot->frame = frame_of(&image);
    shot->layers_excluded = true;
    return ROT_OK;
}

rot_status rot_shot_take(rot_wl_capture *wl, rot_rect region, bool exclude, bool slurped, int *shelf, rot_shot *out) {
    *out = (rot_shot){0};
    rot_image windows = {0};
    if (exclude && rot_wl_capabilities(wl).has_window_source && !other_windows(region) &&
        windows_image(wl, region, &windows, &out->scale) == ROT_OK) {
        rot_frame frame = frame_of(&windows);
        if (rot_beneath_filled(&frame)) {
            out->kept = windows;
            out->frame = frame;
            out->layers_excluded = true;
            rot_shelf_release(*shelf);
            *shelf = -1;
            return ROT_OK;
        }
        if (overlay_on_hole(&windows, region)) {
            rot_image_free(&windows);
        }
    }
    *shelf = rot_shelf_frame(*shelf, region, false);
    const rot_screen_stream_config cfg = {.region = region};
    rot_status st = rot_screen_stream_open(wl, &cfg, &out->stream);
    if (st == ROT_OK) {
        out->scale = rot_screen_stream_scale(out->stream);
        st = rot_first_frame(wl, out->stream, slurped, &out->kept, &out->frame);
    }
    if (st == ROT_OK && windows.rgba) {
        st = lay_windows(out, &windows);
    }
    rot_image_free(&windows);
    return st;
}

void rot_shot_free(rot_shot *shot) {
    rot_image_free(&shot->kept);
    rot_screen_stream_close(shot->stream);
    *shot = (rot_shot){0};
}
