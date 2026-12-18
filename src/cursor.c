#define _GNU_SOURCE

#include "cursor.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static int64_t monotonic_ms(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000L);
}

static bool is_unix_socket(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return false;
    }
    struct stat st = {0};
    return stat(path, &st) == 0 && S_ISSOCK(st.st_mode);
}

static bool resolve_hypr_socket(char *out, size_t cap) {
    const char *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (sig == NULL || sig[0] == '\0') {
        return false;
    }
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    if (runtime != NULL && runtime[0] != '\0') {
        int n = snprintf(out, cap, "%s/hypr/%s/.socket.sock", runtime, sig);
        if (n > 0 && (size_t)n < cap && is_unix_socket(out)) {
            return true;
        }
    }
    int n = snprintf(out, cap, "/tmp/hypr/%s/.socket.sock", sig);
    if (n > 0 && (size_t)n < cap && is_unix_socket(out)) {
        return true;
    }
    out[0] = '\0';
    return false;
}

static bool wait_fd(int fd, short events, int64_t deadline_ms) {
    for (;;) {
        int64_t rem = deadline_ms - monotonic_ms();
        if (rem <= 0) {
            return false;
        }
        int timeout = (rem > INT_MAX) ? INT_MAX : (int)rem;
        struct pollfd pfd = {
            .fd = fd,
            .events = events,
        };
        int rc = poll(&pfd, 1U, timeout);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (rc == 0) {
            return false;
        }
        if ((pfd.revents & (POLLERR | POLLNVAL)) != 0) {
            return false;
        }
        return (pfd.revents & (events | POLLHUP)) != 0;
    }
}

static bool parse_json_int_field(const char *json, size_t len, char key, int32_t *out) {
    for (size_t i = 0; i + 3U < len; ++i) {
        if (json[i] != '"' || json[i + 1U] != key || json[i + 2U] != '"') {
            continue;
        }
        size_t pos = i + 3U;
        while (pos < len && isspace((unsigned char)json[pos])) {
            pos += 1U;
        }
        if (pos >= len || json[pos] != ':') {
            continue;
        }
        pos += 1U;
        while (pos < len && isspace((unsigned char)json[pos])) {
            pos += 1U;
        }
        if (pos >= len) {
            return false;
        }
        bool neg = false;
        if (json[pos] == '-') {
            neg = true;
            pos += 1U;
        } else if (json[pos] == '+') {
            pos += 1U;
        }
        if (pos >= len || !isdigit((unsigned char)json[pos])) {
            return false;
        }
        int64_t acc = 0;
        while (pos < len && isdigit((unsigned char)json[pos])) {
            acc = acc * 10 + (int64_t)(json[pos] - '0');
            if (acc > (int64_t)INT32_MAX + 1) {
                return false;
            }
            pos += 1U;
        }
        int64_t val = neg ? -acc : acc;
        if (val < INT32_MIN || val > INT32_MAX) {
            return false;
        }
        *out = (int32_t)val;
        return true;
    }
    return false;
}

bool rot_cursor_parse_json(const char *json, size_t len, rot_cursor_pos *out) {
    if (json == NULL || len == 0U || out == NULL) {
        return false;
    }
    int32_t x = 0;
    int32_t y = 0;
    if (!parse_json_int_field(json, len, 'x', &x) || !parse_json_int_field(json, len, 'y', &y)) {
        return false;
    }
    *out = (rot_cursor_pos){
        .x = x,
        .y = y,
        .valid = true,
    };
    return true;
}

static rot_cursor_pos query_hypr_socket(const char *path, int timeout_ms) {
    rot_cursor_pos none = {0};
    if (path == NULL || path[0] == '\0' || timeout_ms <= 0) {
        return none;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return none;
    }

    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    size_t path_len = strlen(path);
    if (path_len >= sizeof addr.sun_path) {
        close(fd);
        return none;
    }
    memcpy(addr.sun_path, path, path_len + 1U);

    int64_t deadline_ms = monotonic_ms() + (int64_t)timeout_ms;
    if (connect(fd, (const struct sockaddr *)&addr, sizeof addr) < 0) {
        if (errno != EINPROGRESS || !wait_fd(fd, POLLOUT, deadline_ms)) {
            close(fd);
            return none;
        }
        int so_err = 0;
        socklen_t so_len = (socklen_t)sizeof so_err;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
            close(fd);
            return none;
        }
    }

    static const char query[] = "j/cursorpos";
    size_t sent = 0U;
    size_t query_len = sizeof query - 1U;
    while (sent < query_len) {
        ssize_t n = send(fd, query + sent, query_len - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (!wait_fd(fd, POLLOUT, deadline_ms)) {
                close(fd);
                return none;
            }
            continue;
        }
        close(fd);
        return none;
    }

    char buf[4096];
    size_t total = 0U;
    while (total + 1U < sizeof buf) {
        ssize_t n = recv(fd, buf + total, sizeof buf - 1U - total, 0);
        if (n > 0) {
            total += (size_t)n;
            continue;
        }
        if (n == 0) {
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (!wait_fd(fd, POLLIN, deadline_ms)) {
                break;
            }
            continue;
        }
        close(fd);
        return none;
    }
    close(fd);

    if (total == 0U) {
        return none;
    }
    buf[total] = '\0';
    rot_cursor_pos parsed = {0};
    if (!rot_cursor_parse_json(buf, total, &parsed)) {
        return none;
    }
    return parsed;
}

void rot_cursor_watcher_init(rot_cursor_watcher *watcher) {
    if (watcher == NULL) {
        return;
    }
    *watcher = (rot_cursor_watcher){
        .enabled = false,
        .silences = 0U,
        .patience = ROT_CURSOR_DEFAULT_PATIENCE,
        .timeout_ms = ROT_CURSOR_DEFAULT_TIMEOUT_MS,
    };
    if (resolve_hypr_socket(watcher->socket_path, sizeof watcher->socket_path)) {
        watcher->enabled = true;
    }
}

void rot_cursor_watcher_init_path(rot_cursor_watcher *watcher, const char *socket_path, uint32_t patience,
                                  int timeout_ms) {
    if (watcher == NULL) {
        return;
    }
    *watcher = (rot_cursor_watcher){
        .enabled = false,
        .silences = 0U,
        .patience = (patience > 0U) ? patience : ROT_CURSOR_DEFAULT_PATIENCE,
        .timeout_ms = (timeout_ms > 0) ? timeout_ms : ROT_CURSOR_DEFAULT_TIMEOUT_MS,
    };
    if (socket_path != NULL && socket_path[0] != '\0') {
        size_t len = strlen(socket_path);
        if (len < sizeof watcher->socket_path) {
            memcpy(watcher->socket_path, socket_path, len + 1U);
            watcher->enabled = true;
        }
    }
}

rot_cursor_pos rot_cursor_watcher_sample(rot_cursor_watcher *watcher) {
    rot_cursor_pos none = {0};
    if (watcher == NULL || !watcher->enabled) {
        return none;
    }
    rot_cursor_pos seen = query_hypr_socket(watcher->socket_path, watcher->timeout_ms);
    if (seen.valid) {
        watcher->silences = 0U;
        return seen;
    }
    watcher->silences += 1U;
    if (watcher->silences >= watcher->patience) {
        watcher->enabled = false;
    }
    return none;
}

bool rot_cursor_damaged_band(rot_rect region, uint32_t frame_height, const rot_cursor_pos *samples, size_t sample_count,
                             uint32_t *out_y0, uint32_t *out_y1) {
    if (out_y0 == NULL || out_y1 == NULL || region.height == 0U || frame_height == 0U || samples == NULL ||
        sample_count == 0U) {
        return false;
    }

    double scale = (double)frame_height / (double)region.height;
    int64_t x_min = (int64_t)region.x - (int64_t)ROT_CURSOR_MARGIN_BESIDE;
    int64_t x_max = (int64_t)region.x + (int64_t)region.width + (int64_t)ROT_CURSOR_MARGIN_BESIDE;

    bool has_band = false;
    double min_top = 0.0;
    double max_bot = 0.0;

    for (size_t i = 0; i < sample_count; ++i) {
        if (!samples[i].valid) {
            continue;
        }
        int64_t px = (int64_t)samples[i].x;
        if (px < x_min || px >= x_max) {
            continue;
        }
        double rel_y = (double)((int64_t)samples[i].y - (int64_t)region.y);
        double top = floor((rel_y - (double)ROT_CURSOR_MARGIN_ABOVE) * scale);
        double bot = ceil((rel_y + (double)ROT_CURSOR_MARGIN_BELOW) * scale);
        if (!has_band) {
            min_top = top;
            max_bot = bot;
            has_band = true;
        } else {
            if (top < min_top) {
                min_top = top;
            }
            if (bot > max_bot) {
                max_bot = bot;
            }
        }
    }

    if (!has_band || max_bot <= 0.0 || min_top >= (double)frame_height) {
        return false;
    }

    double clamped_top = (min_top < 0.0) ? 0.0 : min_top;
    double clamped_bot = (max_bot > (double)frame_height) ? (double)frame_height : max_bot;
    uint32_t y0 = (uint32_t)clamped_top;
    uint32_t y1 = (uint32_t)clamped_bot;
    if (y1 <= y0) {
        return false;
    }
    *out_y0 = y0;
    *out_y1 = y1;
    return true;
}
