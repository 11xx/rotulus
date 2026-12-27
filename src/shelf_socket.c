#define _GNU_SOURCE
#include "shelf_socket.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

enum { VERSION = 1, LIMIT_MS = 149 };

int64_t rot_shelf_now(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool address(struct sockaddr_un *addr) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    const char *display = getenv("WAYLAND_DISPLAY");
    struct stat st;
    if (!dir || dir[0] != '/' || lstat(dir, &st) || !S_ISDIR(st.st_mode) || st.st_uid != getuid() ||
        (st.st_mode & 077)) {
        return false;
    }
    if (!display || !*display) {
        display = "wayland-0";
    }
    const char *slash = strrchr(display, '/');
    addr->sun_family = AF_UNIX;
    int n =
        snprintf(addr->sun_path, sizeof addr->sun_path, "%s/rotulus-shelf-%s.sock", dir, slash ? slash + 1 : display);
    return n > 0 && (size_t)n < sizeof addr->sun_path;
}

static bool owned(int fd, uid_t owner) {
    struct ucred cred;
    socklen_t len = sizeof cred;
    return !getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) && len == sizeof cred && cred.uid == owner;
}

static int open_socket(void) {
    return socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
}

void rot_shelf_release(int fd) {
    if (fd >= 0) {
        close(fd);
    }
}

static int submit(int fd, rot_shelf_op op, rot_rect rect, bool wait) {
    int64_t deadline = rot_shelf_now() + LIMIT_MS;
    if (fd < 0) {
        struct sockaddr_un addr = {0};
        if (!address(&addr)) {
            return -1;
        }
        fd = open_socket();
        if (fd < 0 || connect(fd, (struct sockaddr *)&addr, sizeof addr) || !owned(fd, getuid())) {
            goto fail;
        }
    }
    rot_shelf_message msg = {.version = VERSION, .op = op, .region = rect};
    if (send(fd, &msg, sizeof msg, MSG_NOSIGNAL) != sizeof msg) {
        goto fail;
    }
    if (!wait) {
        return fd;
    }
    struct pollfd pfd = {.fd = fd, .events = POLLIN};
    for (;;) {
        int64_t left = deadline - rot_shelf_now();
        if (left <= 0) {
            break;
        }
        int n = poll(&pfd, 1, (int)left);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        char ack;
        if (n > 0 && recv(fd, &ack, 1, MSG_TRUNC) == 1 && ack == 'K') {
            return fd;
        }
        break;
    }
fail:
    rot_shelf_release(fd);
    return -1;
}

int rot_shelf_select(void) {
    return submit(-1, ROT_SHELF_SELECT, (rot_rect){0}, false);
}

int rot_shelf_frame(int selection, rot_rect region, bool scroll) {
    return submit(selection, scroll ? ROT_SHELF_SCROLL : ROT_SHELF_FRAME, region, true);
}

bool rot_shelf_notify(rot_shelf_op op) {
    int fd = submit(-1, op, (rot_rect){0}, op == ROT_SHELF_HIDE || op == ROT_SHELF_SHOW);
    rot_shelf_release(fd);
    return fd >= 0;
}

bool rot_shelf_receive(int fd, uid_t owner, rot_shelf_message *out) {
    rot_shelf_message msg;
    if (!owned(fd, owner) || recv(fd, &msg, sizeof msg, MSG_TRUNC | MSG_DONTWAIT) != sizeof msg ||
        msg.version != VERSION || msg.op < ROT_SHELF_SELECT || msg.op > ROT_SHELF_SNIP) {
        return false;
    }
    rot_rect r = msg.region;
    if (msg.op == ROT_SHELF_FRAME || msg.op == ROT_SHELF_SCROLL) {
        if (!r.width || !r.height) {
            return false;
        }
    } else if (r.x || r.y || r.width || r.height) {
        return false;
    }
    *out = msg;
    return true;
}

bool rot_shelf_listen(rot_shelf_bus *bus) {
    struct sockaddr_un addr = {0};
    char lock[sizeof addr.sun_path + 6];
    if (!address(&addr)) {
        return false;
    }
    int n = snprintf(lock, sizeof lock, "%s.lock", addr.sun_path);
    if (n <= 0 || (size_t)n >= sizeof lock) {
        return false;
    }
    int fd = open(lock, O_CLOEXEC | O_NOFOLLOW | O_CREAT | O_RDWR, 0600);
    if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB)) {
        rot_shelf_release(fd);
        return false;
    }
    int listener = open_socket();
    struct stat st;
    if (!lstat(addr.sun_path, &st) && S_ISSOCK(st.st_mode) && st.st_uid == getuid()) {
        unlink(addr.sun_path);
    }
    if (listener < 0 || bind(listener, (struct sockaddr *)&addr, sizeof addr) || listen(listener, ROT_SHELF_CLIENTS)) {
        rot_shelf_release(listener);
        close(fd);
        return false;
    }
    *bus = (rot_shelf_bus){.listener = listener, .lock = fd, .refresh = true};
    for (size_t i = 0; i < ROT_SHELF_CLIENTS; i++) {
        bus->peers[i].fd = -1;
    }
    return true;
}

void rot_shelf_disconnect(rot_shelf_bus *bus) {
    for (size_t i = 0; i < ROT_SHELF_CLIENTS; i++) {
        rot_shelf_release(bus->peers[i].fd);
    }
    struct sockaddr_un addr = {0};
    if (address(&addr)) {
        unlink(addr.sun_path);
    }
    close(bus->listener);
    close(bus->lock);
}

void rot_shelf_prepare(const rot_shelf_bus *bus, struct pollfd *fds) {
    fds[0] = (struct pollfd){.fd = bus->listener, .events = POLLIN};
    for (size_t i = 0; i < ROT_SHELF_CLIENTS; i++) {
        fds[i + 1] = (struct pollfd){.fd = bus->peers[i].fd, .events = POLLIN};
    }
}

static void drop(rot_shelf_bus *bus, rot_shelf_peer *peer) {
    bus->refresh |= peer->request.op == ROT_SHELF_SCROLL;
    close(peer->fd);
    *peer = (rot_shelf_peer){.fd = -1};
}

static void receive_peer(rot_shelf_bus *bus, rot_shelf_peer *peer) {
    rot_shelf_message msg;
    if (!rot_shelf_receive(peer->fd, getuid(), &msg) ||
        (peer->request.op &&
         (peer->request.op != ROT_SHELF_SELECT || (msg.op != ROT_SHELF_FRAME && msg.op != ROT_SHELF_SCROLL)))) {
        drop(bus, peer);
        return;
    }
    peer->request = msg;
    if (msg.op == ROT_SHELF_REFRESH || msg.op == ROT_SHELF_SNIP) {
        bus->refresh = true;
        bus->snip |= msg.op == ROT_SHELF_SNIP;
        drop(bus, peer);
        return;
    }
    if (msg.op == ROT_SHELF_HIDE || msg.op == ROT_SHELF_SHOW) {
        bus->hidden = msg.op == ROT_SHELF_HIDE;
        bus->refresh |= !bus->hidden;
    }
    peer->pending = msg.op != ROT_SHELF_SELECT;
}

void rot_shelf_dispatch(rot_shelf_bus *bus, const struct pollfd *fds) {
    for (size_t i = 0; i < ROT_SHELF_CLIENTS; i++) {
        if (fds[i + 1].revents) {
            receive_peer(bus, &bus->peers[i]);
        }
    }
    if (fds[0].revents & POLLIN) {
        int fd = accept4(bus->listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (fd >= 0) {
            for (size_t i = 0; i < ROT_SHELF_CLIENTS; i++) {
                if (bus->peers[i].fd < 0) {
                    bus->peers[i].fd = fd;
                    return;
                }
            }
            close(fd);
        }
    }
}

bool rot_shelf_intersects(rot_rect a, rot_rect b) {
    return a.width && a.height && b.width && b.height && (int64_t)a.x < (int64_t)b.x + b.width &&
           (int64_t)b.x < (int64_t)a.x + a.width && (int64_t)a.y < (int64_t)b.y + b.height &&
           (int64_t)b.y < (int64_t)a.y + a.height;
}

bool rot_shelf_covered(const rot_shelf_bus *bus, rot_rect rect) {
    if (bus->hidden || rot_shelf_intersects(bus->existing_scroll, rect)) {
        return true;
    }
    for (size_t i = 0; i < ROT_SHELF_CLIENTS; i++) {
        rot_shelf_message m = bus->peers[i].request;
        if (m.op == ROT_SHELF_SELECT || rot_shelf_intersects(m.region, rect)) {
            return true;
        }
    }
    return false;
}

void rot_shelf_reply(rot_shelf_bus *bus, bool presented) {
    for (size_t i = 0; i < ROT_SHELF_CLIENTS; i++) {
        rot_shelf_peer *peer = &bus->peers[i];
        if (peer->pending) {
            peer->pending = false;
            if (!presented || send(peer->fd, "K", 1, MSG_NOSIGNAL) != 1 || peer->request.op == ROT_SHELF_HIDE ||
                peer->request.op == ROT_SHELF_SHOW) {
                drop(bus, peer);
            }
        }
    }
}
