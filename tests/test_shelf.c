#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

#include "shelf_socket.h"

static void messages(void) {
    int fds[2];
    assert(!socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds));
    rot_shelf_message m = {.version = 1, .op = ROT_SHELF_FRAME, .region = {.width = 1, .height = 2}};
    rot_shelf_message packet[2] = {m, m};
    rot_shelf_message out = {0};
    assert(send(fds[0], packet, sizeof m - 1, 0) > 0);
    assert(!rot_shelf_receive(fds[1], getuid(), &out));
    assert(send(fds[0], packet, sizeof packet, 0) > 0);
    assert(!rot_shelf_receive(fds[1], getuid(), &out));
    assert(send(fds[0], &m, sizeof m, 0) > 0);
    assert(!rot_shelf_receive(fds[1], getuid() ^ 1U, &out));
    assert(rot_shelf_receive(fds[1], getuid(), &out) && out.region.height == 2);
    m.region.width = 0;
    assert(send(fds[0], &m, sizeof m, 0) > 0);
    assert(!rot_shelf_receive(fds[1], getuid(), &out));
    close(fds[0]);
    close(fds[1]);
}

static void drive(rot_shelf_bus *bus) {
    struct pollfd fds[1 + ROT_SHELF_CLIENTS];
    rot_shelf_prepare(bus, fds);
    assert(poll(fds, 1 + ROT_SHELF_CLIENTS, 500) > 0);
    rot_shelf_dispatch(bus, fds);
}

static void states(void) {
    char dir[] = "build/shelf-XXXXXX";
    assert(mkdtemp(dir));
    char *path = realpath(dir, NULL);
    assert(path && !setenv("XDG_RUNTIME_DIR", path, 1) && !setenv("WAYLAND_DISPLAY", "test", 1));
    free(path);
    rot_shelf_bus bus;
    assert(rot_shelf_listen(&bus));
    rot_shelf_bus other;
    assert(!rot_shelf_listen(&other));
    rot_rect r = {.x = -100, .width = 100, .height = 50};
    int fd = rot_shelf_select();
    assert(fd >= 0);
    drive(&bus);
    drive(&bus);
    assert(rot_shelf_covered(&bus, r));
    rot_shelf_message msg = {.version = 1, .op = ROT_SHELF_SCROLL, .region = r};
    assert(send(fd, &msg, sizeof msg, 0) > 0);
    drive(&bus);
    assert(rot_shelf_covered(&bus, r));
    r.x = 0;
    assert(!rot_shelf_covered(&bus, r));
    r.x = -1;
    assert(rot_shelf_covered(&bus, r));
    char ack;
    assert(read(fd, &ack, 1) < 0);
    rot_shelf_reply(&bus, true);
    assert(read(fd, &ack, 1) == 1 && ack == 'K');
    bus.refresh = false;
    close(fd);
    drive(&bus);
    assert(!rot_shelf_covered(&bus, r) && bus.refresh);
    int64_t begin = rot_shelf_now();
    assert(rot_shelf_frame(-1, r, false) < 0);
    int64_t elapsed = rot_shelf_now() - begin;
    assert(elapsed >= 140 && elapsed < 180);
    rot_shelf_disconnect(&bus);
    assert(rot_shelf_frame(-1, r, false) < 0);
    assert(!chdir(dir) && !unlink("rotulus-shelf-test.sock.lock") && !chdir("../..") && !rmdir(dir));
}

int main(void) {
    messages();
    states();
    puts("shelf tests passed");
    return 0;
}
