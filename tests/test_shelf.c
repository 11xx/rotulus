#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "shelf_socket.h"
#include "shelf_layout.h"
#include "shelf_text.h"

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

static void layout(void) {
    rot_item items[14] = {0};
    json_t *record = json_pack("{s:i,s:i}", "width", 640, "height", 360);
    for (size_t i = 0; i < 14; i++) {
        items[i].record = record;
    }
    const char *corners[] = {"top-left", "bottom-left", "top-right", "bottom-right"};
    for (size_t i = 0; i < 4; i++) {
        rot_shelf_model model = {.items = items, .count = 14};
        rot_shelf_layout l;
        rot_shelf_arrange(&l, &model, 1280, 720, corners[i]);
        size_t idx = 0;
        assert(!l.rows && rot_shelf_hit(&l, l.pile[0].x + 40, l.pile[0].y + 40, &idx) == ROT_SHELF_PILE);
        assert(rot_shelf_hit(&l, 0, 0, &idx) == ROT_SHELF_NONE);
        model.expanded = true;
        model.first = 13;
        rot_shelf_arrange(&l, &model, 1024, 576, corners[i]);
        assert(l.rows == 3 && l.first == 11 && l.selected == 11);
        assert(rot_shelf_hit(&l, l.cards[2].x + 20, l.cards[2].y + 20, &idx) == ROT_SHELF_CARD && idx == 13);
        assert(rot_shelf_hit(&l, l.close.x + 10, l.close.y + 10, &idx) == ROT_SHELF_CLOSE);
        assert(l.bar.x >= 0 && l.bar.x + l.bar.w <= l.width);
        for (size_t j = 0; j < l.actions; j++) {
            rot_shelf_control c = l.controls[j];
            assert(rot_shelf_hit(&l, c.box.x + 5, c.box.y + 5, &idx) == c.action);
        }
    }
    json_decref(record);
}

static void buttons(void) {
    rot_rect output = {.x = -1024, .width = 1024, .height = 576};
    rot_rect button = {0};
    assert(!rot_shelf_button_position(output, output, &button));
    rot_rect crops[] = {
        {.x = -1024, .y = 100, .width = 320, .height = 180},
        {.x = -500, .y = 300, .width = 500, .height = 276},
        {.x = -1024, .width = 400, .height = 576},
        {.x = -600, .width = 600, .height = 576},
    };
    for (size_t i = 0; i < sizeof crops / sizeof *crops; i++) {
        assert(rot_shelf_button_position(crops[i], output, &button));
        assert(!rot_shelf_intersects(button, crops[i]));
        assert(button.x >= output.x && button.y >= 0 && (int64_t)button.x + button.width <= 0 &&
               (int64_t)button.y + button.height <= output.height);
    }
}

static void consent(void) {
    rot_shelf_text_notice shown = {
        .bytes = 38962707,
        .pin = "local/book",
        .license = "MIT",
        .terms = "39 MB, MIT",
    };
    rot_shelf_text_notice next = shown;
    next.bytes++;
    assert(!rot_shelf_same_offer(&shown, &next));
    next = shown;
    next.license[0] = 'X';
    assert(!rot_shelf_same_offer(&shown, &next));
    next = shown;
    next.pin[6] = 'x';
    assert(!rot_shelf_same_offer(&shown, &next));
    next = shown;
    next.terms[0] = 0;
    assert(rot_shelf_same_offer(&shown, &next));
}

static void results(void) {
    static const struct {
        rot_shelf_action action;
        bool success;
        const char *label;
    } cases[] = {
        {.action = ROT_SHELF_COPY, .success = true, .label = "Copied"},
        {.action = ROT_SHELF_COPY, .label = "Could not copy"},
        {.action = ROT_SHELF_SAVE, .success = true, .label = "Saved"},
        {.action = ROT_SHELF_SAVE, .label = "Could not save"},
        {.action = ROT_SHELF_REMOVE, .success = true},
        {.action = ROT_SHELF_REMOVE, .label = "Could not remove"},
    };
    json_t *record = json_pack("{s:i,s:i,s:s}", "width", 640, "height", 360, "kind", "snip");
    rot_item items[] = {{.id = "a", .record = record}, {.id = "b", .record = record}};
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        rot_shelf_result result = {.action = cases[i].action, .id = "a"};
        rot_shelf_finish(&result, cases[i].success, 100);
        if (!cases[i].label) {
            assert(!result.label && !result.expires);
            continue;
        }
        assert(result.expires == 1600 && !strcmp(result.label, cases[i].label));
        rot_shelf_model model = {.items = items, .count = 2, .expanded = true, .text = "Copy text", .result = &result};
        for (size_t j = 0; j < 2; j++) {
            model.selected = j;
            rot_shelf_layout l;
            rot_shelf_arrange(&l, &model, 1024, 576, "bottom-right");
            assert(l.bar.x >= 0);
            bool found = false;
            for (size_t k = 0; k < l.actions; k++) {
                if (!strcmp(l.controls[k].label, cases[i].label)) {
                    assert(l.controls[k].action == cases[i].action);
                    found = true;
                }
            }
            assert(found == (j == 0));
        }
    }
    json_decref(record);
}

int main(void) {
    consent();
    results();
    buttons();
    layout();
    messages();
    states();
    puts("shelf tests passed");
    return 0;
}
