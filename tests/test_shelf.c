#define _GNU_SOURCE
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "shelf_colour.h"
#include "shelf_settings.h"
#include "shelf_skin.h"
#include "shelf_draw.h"
#include "shelf_socket.h"
#include "shelf_layout.h"
#include "shelf_text.h"

static bool apart(rot_shelf_box a, rot_shelf_box b);
static void in_surface(const rot_shelf_layout *l, rot_shelf_box b);
static void check_box(const rot_shelf_layout *l, rot_shelf_box b, rot_shelf_action action, size_t item);

static void messages(void) {
    int fds[2];
    assert(!socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fds));
    rot_shelf_message m = {.version = 1, .op = ROT_SHELF_FRAME, .region = {.width = 1, .height = 2}};
    rot_shelf_message packet[2] = {m, m};
    rot_shelf_message out = {0};
    int file;
    assert(send(fds[0], packet, sizeof m - 1, 0) > 0);
    assert(!rot_shelf_receive(fds[1], getuid(), &out, &file));
    assert(send(fds[0], packet, sizeof packet, 0) > 0);
    assert(!rot_shelf_receive(fds[1], getuid(), &out, &file));
    assert(send(fds[0], &m, sizeof m, 0) > 0);
    assert(!rot_shelf_receive(fds[1], getuid() ^ 1U, &out, &file));
    assert(rot_shelf_receive(fds[1], getuid(), &out, &file) && out.region.height == 2);
    int both[2] = {fds[0], fds[1]}, next = dup(fds[0]);
    close(next);
    union {
        struct cmsghdr header;
        char room[CMSG_SPACE(sizeof both)];
    } control = {.header = {.cmsg_level = SOL_SOCKET, .cmsg_type = SCM_RIGHTS, .cmsg_len = CMSG_LEN(sizeof both)}};
    memcpy(CMSG_DATA(&control.header), both, sizeof both);
    struct iovec body = {.iov_base = &m, .iov_len = sizeof m};
    struct msghdr two = {.msg_iov = &body, .msg_iovlen = 1, .msg_control = &control, .msg_controllen = sizeof control};
    assert(sendmsg(fds[0], &two, 0) == sizeof m && rot_shelf_receive(fds[1], getuid(), &out, &file));
    int after = dup(fds[0]);
    assert(file == next && after == next + 1 && !close(file) && !close(after));
    m.region.width = 0;
    assert(send(fds[0], &m, sizeof m, 0) > 0);
    assert(!rot_shelf_receive(fds[1], getuid(), &out, &file));
    close(fds[0]);
    close(fds[1]);
}

static void drive(rot_shelf_bus *bus) {
    struct pollfd fds[1 + ROT_SHELF_CLIENTS];
    rot_shelf_prepare(bus, fds);
    assert(poll(fds, 1 + ROT_SHELF_CLIENTS, 500) > 0);
    rot_shelf_dispatch(bus, fds);
}

static void announce(rot_shelf_bus *bus, const char *id, rot_image image) {
    bus->refresh = bus->snip = false;
    assert(rot_shelf_announce(id, image));
    drive(bus);
    drive(bus);
    assert(bus->refresh && bus->snip);
}

/* A thumbnail arrives with every pixel, and whatever does not fit changes nothing. */
static void arrivals(rot_shelf_bus *bus) {
    rot_image image = {0};
    assert(rot_image_alloc(ROT_SHELF_THUMB_WIDTH, 7, &image) == ROT_OK);
    for (size_t i = 0; i < image.stride * image.height; i++) {
        image.rgba[i] = (uint8_t)(i * 31 >> 3);
    }
    const char *id = "1800000000000000000";
    announce(bus, id, (rot_image){0});
    assert(!bus->arrival.image.rgba);
    announce(bus, id, image);
    const rot_image *got = &bus->arrival.image;
    assert(!strcmp(bus->arrival.id, id) && got->width == image.width && got->height == image.height);
    for (uint32_t y = 0; y < image.height; y++) {
        assert(!memcmp(got->rgba + y * got->stride, image.rgba + y * image.stride, (size_t)image.width * 4));
    }
    char short_id[ROT_ID_LEN + 1] = "180";
    announce(bus, short_id, image);
    rot_image_free(&image);
    assert(rot_image_alloc(ROT_SHELF_THUMB_WIDTH + 1, 7, &image) == ROT_OK);
    announce(bus, "1800000000000000001", image);
    assert(!strcmp(bus->arrival.id, id));
    rot_image_free(&image);
    rot_shelf_images images;
    rot_shelf_images_init(&images);
    rot_shelf_images_add(&images, id, bus->arrival.image);
    bus->arrival = (rot_shelf_arrival){0};
    rot_item item = {.id = "1800000000000000000"};
    assert(rot_shelf_find(&images, &item) && images.ready < 0);
    rot_shelf_images_close(&images);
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
    arrivals(&bus);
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
        model.selected = 11;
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
    assert(!rot_shelf_button_position(output, output, "box", false, &button));
    rot_rect crops[] = {
        {.x = -1024, .y = 100, .width = 320, .height = 180},
        {.x = -500, .y = 300, .width = 500, .height = 276},
        {.x = -1024, .width = 400, .height = 576},
        {.x = -600, .width = 600, .height = 576},
    };
    for (size_t i = 0; i < sizeof crops / sizeof *crops; i++) {
        assert(rot_shelf_button_position(crops[i], output, "box", false, &button));
        assert(!rot_shelf_intersects(button, crops[i]));
        assert(button.x >= output.x && button.y >= 0 && (int64_t)button.x + button.width <= 0 &&
               (int64_t)button.y + button.height <= output.height);
    }
}

static bool clear_of(rot_rect a, rot_rect b) {
    return !rot_shelf_intersects(a, b);
}

/* A place of its own holds wherever the region leaves it free, and nothing but a capture of windows has the button in
 * its region. */
static void fixed_button(void) {
    rot_rect left = {.x = -1024, .width = 1024, .height = 576}, b;
    rot_rect region = {.x = -900, .y = 100, .width = 300, .height = 200};
    assert(rot_shelf_button_position(region, left, "100.0% 0.0%", false, &b) && b.x == -112 && b.y == 0);
    assert(rot_shelf_button_position(region, left, "bottom-left", false, &b) && b.x == -1024 && b.y == 576 - 58);
    rot_rect beside;
    assert(rot_shelf_button_position(region, left, "box", false, &beside));
    assert(rot_shelf_button_position(region, left, "20% 40%", false, &b) && b.x == beside.x && b.y == beside.y);
    /* A region that fills its output leaves room only on the next one, at the end where the two meet. */
    rot_rect right = {.width = 1920, .height = 1080};
    assert(!rot_shelf_button_position(left, left, "50% 50%", false, &b));
    assert(rot_shelf_button_position(left, right, "box", false, &b) && clear_of(b, left) && b.x == 0);
    assert(rot_shelf_button_position(left, left, "box", true, &b) && b.x == -112 && b.y == 576 - 58);
    assert(rot_shelf_button_position(left, left, "50% 50%", true, &b) && b.x == -568 && b.y == 259);
    const char *good[] = {"top-left", "0% 0%", "bottom-right", "62.5% 40%", "62.54% 40%"};
    const char *kept[] = {"top-left", "top-left", "bottom-right", "62.5% 40.0%", "62.5% 40.0%"};
    for (size_t i = 0; i < 5; i++) {
        rot_spot spot;
        char text[ROT_SPOT_TEXT];
        assert(rot_parse_spot(good[i], &spot));
        rot_print_spot(spot, text);
        assert(!strcmp(text, kept[i]));
    }
    const char *bad[] = {"", "box", "50%", "50% 50", "101% 0%", "-1% 0%", "50%50%", "nan% 1%", "5% 5% ", "0x1% 1%"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        rot_spot spot = {.across = 9};
        assert(!rot_parse_spot(bad[i], &spot) && spot.across == 9);
    }
}

/* During a scroll the pile is one button in every look, with its label clear of the number. */
static void stopping(const rot_skin *skin, rot_item *items) {
    const char *places[] = {"bottom-right", "top-left"};
    for (int i = 0; i < 2 * 3; i++) {
        rot_shelf_model m = {.skin = skin, .items = items, .count = (size_t[]){1, 3, 100}[i / 2], .expanded = true};
        m.stop = "Stop scroll";
        rot_shelf_layout l;
        rot_shelf_arrange(&l, &m, 1280, 720, places[i % 2]);
        assert(!l.rows && !l.close.w && apart(l.stop, l.badge));
        in_surface(&l, l.stop);
        check_box(&l, l.stop, ROT_SHELF_STOP, 0);
        m.alone = true;
        rot_shelf_arrange(&l, &m, 1280, 720, places[i % 2]);
        assert(!l.stop.w);
    }
}

static void consent(void) {
    rot_shelf_text_notice shown = {
        .bytes = 38962707,
        .pin = "local/book",
        .license = "MIT",
        .terms = "Needs a one-time 39 MB download",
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
    shown.state = ROT_TEXT_OFFER;
    assert(!rot_shelf_text_terms(&shown, ROT_SHELF_CARD) && !rot_shelf_text_terms(&shown, ROT_SHELF_COPY));
    assert(!strcmp(rot_shelf_text_terms(&shown, ROT_SHELF_TEXT), shown.terms));
    shown.state = ROT_TEXT_BUSY;
    assert(!strcmp(rot_shelf_text_terms(&shown, ROT_SHELF_NONE), shown.terms));
}

static void follow_one(size_t selected, size_t first, const char *ids, size_t want, size_t want_first) {
    rot_item old[6] = {0}, now[7] = {0};
    for (size_t i = 0; i < 6; i++) {
        old[i].id[0] = (char)('a' + i);
    }
    size_t count = strlen(ids);
    for (size_t i = 0; i < count; i++) {
        now[i].id[0] = ids[i];
        if (ids[i] == 'z') {
            now[i].record = json_pack("{s:s}", "replaces", "c");
        }
    }
    rot_shelf_model m = {.items = old, .count = 6, .selected = selected, .first = first};
    rot_shelf_follow(&m, now, count);
    assert(m.items == now && m.count == count && m.selected == want && m.first == want_first);
    for (size_t i = 0; i < count; i++) {
        json_decref(now[i].record);
    }
}

static void following(void) {
    const size_t none = ROT_SHELF_NO_ROW;
    follow_one(2, 1, "abcdef", 2, 1);
    follow_one(2, 1, "nabcdef", 3, 2);
    follow_one(2, 1, "abdef", 2, 1);
    follow_one(0, 0, "bcdef", 0, 0);
    follow_one(5, 3, "abcde", none, 3);
    follow_one(5, 0, "abcde", none, 0);
    follow_one(2, 1, "zabdef", 0, 0);
    follow_one(none, 0, "nabcdef", none, 0);
    follow_one(none, 2, "nabcdef", none, 3);
    follow_one(none, 2, "abdef", none, 2);
    follow_one(none, 4, "ab", none, 1);
    follow_one(1, 0, "", none, 0);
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
        {.action = ROT_SHELF_PROGRAM, .success = true},
        {.action = ROT_SHELF_LAST_PROGRAM, .label = "Did not work"},
    };
    json_t *record = json_pack("{s:i,s:i,s:s}", "width", 640, "height", 360, "kind", "snip");
    rot_item items[] = {{.id = "a", .record = record}, {.id = "b", .record = record}};
    json_t *programs = json_pack("{s:{s:s},s:{s:s}}", "a", "name", "Read aloud", "b", "name", "Send");
    rot_config cfg = rot_config_default();
    snprintf(cfg.actions_enabled, sizeof cfg.actions_enabled, "a,b");
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        rot_shelf_result result = {.action = cases[i].action, .id = "a"};
        rot_shelf_finish(&result, cases[i].success, 100);
        if (!cases[i].label) {
            assert(!result.label && !result.expires);
            continue;
        }
        assert(result.expires == 1600 && !strcmp(result.label, cases[i].label));
        rot_shelf_model model = {.items = items,
                                 .count = 2,
                                 .expanded = true,
                                 .text = "Copy text",
                                 .result = &result,
                                 .programs = programs,
                                 .shown = &cfg};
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
    json_decref(programs);
}

static void hint_clock(void) {
    rot_shelf_hint h = {0};
    rot_shelf_tick(&h, true, false, 10);
    assert(h.next == 4010 && h.departure == 0);
    rot_shelf_tick(&h, true, false, 2100);
    assert(h.next == 4010);
    rot_shelf_tick(&h, true, true, 3010);
    assert(!h.next && h.remaining == 1000);
    rot_shelf_tick(&h, true, true, 9999);
    assert(!h.next && h.departure == 0);
    rot_shelf_tick(&h, true, false, 10000);
    assert(h.next == 11000);
    rot_shelf_tick(&h, true, true, 10900);
    rot_shelf_tick(&h, true, false, 11100);
    assert(h.next == 12100);
    rot_shelf_tick(&h, true, false, 12200);
    assert(h.departure > 0 && h.departure < 1 && h.next <= 12216);
    rot_shelf_tick(&h, true, true, 12500);
    assert(h.departure == 1 && !h.next);
    rot_shelf_tick(&h, true, false, 16500);
    assert(h.departure == 1 && !h.next);
    rot_shelf_tick(&h, false, false, 16510);
    assert(!h.next && !h.due && h.departure == 0);
    rot_shelf_tick(&h, true, false, 17000);
    assert(h.next == 21000);
    rot_shelf_tick(&h, true, true, 18000);
    rot_shelf_tick(&h, true, false, 19000);
    assert(h.next == 22000);
    rot_shelf_tick(&h, false, false, 19100);
    assert(!h.next && !h.due);
}

static bool apart(rot_shelf_box a, rot_shelf_box b) {
    return !a.w || !b.w || a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y || b.y + b.h <= a.y;
}

static void in_surface(const rot_shelf_layout *l, rot_shelf_box b) {
    assert(b.x >= 0 && b.y >= 0 && b.x + b.w <= l->width && b.y + b.h <= l->height);
}

static void check_box(const rot_shelf_layout *l, rot_shelf_box b, rot_shelf_action action, size_t item) {
    in_surface(l, b);
    assert(b.w > 0 && b.h > 0);
    const int xs[] = {b.x, b.x + b.w / 2, b.x + b.w - 1}, ys[] = {b.y, b.y + b.h / 2, b.y + b.h - 1};
    for (size_t x = 0; x < 3; x++) {
        for (size_t y = 0; y < 3; y++) {
            size_t index = SIZE_MAX;
            assert(rot_shelf_hit(l, xs[x], ys[y], &index) == action);
            if (action == ROT_SHELF_CARD) {
                assert(index == item);
            }
        }
    }
}

static void geometry(const rot_shelf_layout *l, const rot_shelf_model *m) {
    for (size_t i = 0; i < 3; i++) {
        in_surface(l, l->pile[i]);
    }
    in_surface(l, l->badge);
    if (!l->rows) {
        assert(!l->hint.w && !l->actions && !l->bar.w && !l->terms.w);
        return;
    }
    assert(l->first <= m->first && m->first < l->first + l->rows);
    assert(l->selected == m->selected);
    assert(l->actions == (rot_item_can_scroll(&m->items[m->selected]) ? 5U : 4U) + (m->programs ? 2 : 0));
    check_box(l, l->close, ROT_SHELF_CLOSE, 0);
    check_box(l, l->settings, ROT_SHELF_SETTINGS, 0);
    assert(apart(l->settings, l->close) && apart(l->settings, l->hint) && apart(l->settings, l->terms));
    check_box(l, l->hint, ROT_SHELF_PILE, 0);
    in_surface(l, l->terms);
    in_surface(l, l->bar);
    assert(apart(l->terms, l->bar) && apart(l->hint, l->bar) && apart(l->terms, l->hint));
    assert(apart(l->close, l->hint) && apart(l->close, l->bar) && apart(l->close, l->terms));
    for (size_t i = 0; i < l->rows; i++) {
        rot_shelf_box b = l->cards[i];
        check_box(l, b, ROT_SHELF_CARD, l->first + i);
        assert(apart(b, l->bar) && apart(b, l->terms) && apart(b, l->hint) && apart(b, l->close));
        assert(b.h >= 100 && b.h <= 160);
        if (i) {
            assert(apart(rot_expand(b, 6), rot_expand(l->cards[i - 1], 6)));
        }
        if (l->skin != &rot_roll) {
            assert(apart(b, l->pile[0]) && apart(b, l->pile[1]) && apart(b, l->pile[2]));
        }
    }
    for (size_t i = 0; i < l->actions; i++) {
        rot_shelf_control c = l->controls[i];
        check_box(l, c.box, c.action, 0);
        assert(rot_shelf_inside(l->bar, c.box.x, c.box.y));
        assert(rot_shelf_inside(l->bar, c.box.x + c.box.w - 1, c.box.y + c.box.h - 1));
        if (i) {
            assert(apart(l->controls[i - 1].box, c.box));
        }
    }
}

static void bounds(const rot_skin *skin, rot_item *items) {
    const char *corners[] = {"top-left", "top-right", "bottom-left", "bottom-right"};
    const int outputs[][2] = {{196, 176}, {320, 240}, {500, 290}, {640, 360}, {1024, 576}, {1280, 720}, {2560, 1440}};
    rot_shelf_model m = {.skin = skin,
                         .items = items,
                         .expanded = true,
                         .text = "Enable text",
                         .terms = "Needs a one-time 39 MB download"};
    json_t *programs = json_pack("{s:{s:s},s:{s:s}}", "a", "name", "Read aloud", "b", "name", "WWWWWWWWWWWWWWWW");
    rot_config cfg = rot_config_default();
    snprintf(cfg.actions_enabled, sizeof cfg.actions_enabled, "b,a");
    m.shown = &cfg;
    for (size_t i = 0; i < 4; i++) {
        for (size_t j = 0; j < sizeof outputs / sizeof *outputs; j++) {
            int w = outputs[j][0], h = outputs[j][1];
            for (m.count = 1; m.count <= 40; m.count++) {
                m.programs = m.count % 2 ? programs : NULL;
                for (m.first = 0; m.first < m.count; m.first++) {
                    m.selected = m.first;
                    rot_shelf_layout l;
                    rot_shelf_arrange(&l, &m, w, h, corners[i]);
                    assert(l.width <= w && l.height <= h);
                    assert((l.rows > 0) == (w >= 500 && h >= skin->start + 100 + skin->tail));
                    geometry(&l, &m);
                    rot_shelf_layout open = l;
                    m.selected = ROT_SHELF_NO_ROW;
                    rot_shelf_arrange(&l, &m, w, h, corners[i]);
                    assert(l.selected == ROT_SHELF_NO_ROW && !l.actions && !l.bar.w && !l.terms.w);
                    assert(l.rows == open.rows && l.first == open.first && l.height == open.height);
                    for (size_t k = 0; k < l.rows; k++) {
                        check_box(&l, l.cards[k], ROT_SHELF_CARD, l.first + k);
                    }
                }
            }
        }
    }
    json_decref(programs);
}

static void sizes(const rot_skin *skin, rot_item *items) {
    const char *names[] = {"small", "medium", "large"}, *corners[] = {"top-left", "bottom-right"};
    const float factors[] = {.8f, 1, 1.25f};
    const int outputs[][2] = {{196, 176}, {520, 300}, {640, 360}, {1366, 768}, {2560, 1440}};
    for (size_t i = 0; i < 3 * 2 * 5; i++) {
        int w = outputs[i / 6][0], h = outputs[i / 6][1];
        const char *corner = corners[i / 3 % 2];
        rot_shelf_model m = {
            .skin = skin, .items = items, .count = 9, .expanded = true, .text = "Copy text", .size = names[i % 3]};
        rot_shelf_layout l, plain;
        rot_shelf_arrange(&l, &m, w, h, corner);
        m.size = NULL;
        rot_shelf_arrange(&plain, &m, w, h, corner);
        bool large = i % 3 == 2;
        assert(l.size == factors[i % 3] || (large && l.size == 1 && w <= 640) || (w < 400 && l.size == 1));
        assert(i % 3 != 1 ||
               (l.width == plain.width && l.height == plain.height && !memcmp(l.cards, plain.cards, sizeof l.cards)));
        assert(l.rows || !plain.rows);
        assert(l.surface_width <= w && l.surface_height <= h);
        assert(fabsf((float)l.width * l.size - (float)l.surface_width) < .01f);
        assert(fabsf((float)l.height * l.size - (float)l.surface_height) < .01f);
        for (size_t j = 0; j < l.rows + 2 && l.rows; j++) {
            rot_shelf_box b = j < l.rows ? l.cards[j] : j == l.rows ? l.close : l.settings;
            rot_shelf_action want = j < l.rows ? ROT_SHELF_CARD : j == l.rows ? ROT_SHELF_CLOSE : ROT_SHELF_SETTINGS;
            rot_shelf_box outer = rot_shelf_outer(&l, b);
            size_t index = 0;
            assert(outer.x >= 0 && outer.x + outer.w <= l.surface_width);
            assert(outer.y >= 0 && outer.y + outer.h <= l.surface_height);
            assert(rot_shelf_hit(&l, outer.x + 1, outer.y + 1, &index) == want);
            assert(rot_shelf_hit(&l, outer.x + outer.w - 2, outer.y + outer.h - 2, &index) == want);
            assert(j >= l.rows || index == l.first + j);
        }
    }
}

static void clearing(const rot_skin *skin, rot_item *items) {
    rot_shelf_model m = {.skin = skin, .items = items, .count = 100, .expanded = true};
    rot_shelf_layout l;
    rot_shelf_arrange(&l, &m, 1280, 720, "bottom-right");
    rot_shelf_view v = {0};
    rot_shelf_bus bus = {.existing.region = {.x = l.hint.x + 50, .y = l.hint.y + 12, .width = 1, .height = 1}};
    check_box(&l, l.hint, ROT_SHELF_PILE, 0);
    assert(rot_shelf_overlap(&bus, &v, &l));
    rot_shelf_box bar = l.bar, hint = l.hint;
    for (int phase = 1; phase <= 2; phase++) {
        m.count++;
        m.departure = (float)phase / 2;
        rot_shelf_arrange(&l, &m, 1280, 720, "bottom-right");
        assert(rot_shelf_overlap(&bus, &v, &l) == (phase == 1));
        assert(l.bar.x == bar.x && l.bar.y == bar.y);
        check_box(&l, hint, ROT_SHELF_NONE, 0);
    }
    bus.existing.region.x = l.bar.x - skin->margin;
    bus.existing.region.y = l.bar.y + 10;
    assert(rot_shelf_overlap(&bus, &v, &l));
    bus.existing.region.x--;
    assert(!rot_shelf_overlap(&bus, &v, &l));
}

/* Words in a look without a font of its own are measured in Inter, which stands for the font of the system. */
static umber *measuring(const rot_skin *skin, char *why, size_t cap) {
    const rot_skin *lender = skin->fonts ? skin : &rot_liquid;
    return umber_open(NULL, lender->faces, lender->fonts, why, cap);
}

static void labels(const rot_skin *skin, rot_item *items) {
    char why[128];
    umber *core = measuring(skin, why, sizeof why);
    assert(core);
    rot_shelf_images images = {0};
    rot_shelf_ground ground = {0};
    rot_shelf_result result = {0};
    rot_shelf_model m = {.skin = skin,
                         .items = items,
                         .expanded = true,
                         .text = "Enable text",
                         .terms = "Needs a one-time 9223372036 GB download",
                         .result = &result,
                         .count = 100};
    rot_shelf_layout l;
    const float scales[] = {1, 1.25f, 1.5f, 2};
    const rot_shelf_action actions[] = {ROT_SHELF_COPY, ROT_SHELF_SAVE, ROT_SHELF_REMOVE};
    for (size_t i = 0; i < 4; i++) {
        for (size_t j = 0; j < 3; j++) {
            result.action = actions[j];
            rot_shelf_finish(&result, false, 0);
            for (int width = 500; width <= 800; width += 150) {
                rot_shelf_arrange(&l, &m, width, 1440, "top-left");
                rot_canvas c = {.scale = scales[i],
                                .core = core,
                                .l = &l,
                                .m = &m,
                                .images = &images,
                                .ground = &ground,
                                .hover = actions[j],
                                .number = "100",
                                .title = "100 shots",
                                .hint = "Drag the pile to take all 100"};
                skin->draw(&c);
                skin->caption(&c, 0);
                skin->button(&c, rot_area(10, 10, 92, 38), ROT_SHELF_START_SCROLL, "Scroll");
                skin->button(&c, rot_area(10, 10, 92, 38), ROT_SHELF_NONE, "Saving");
                size_t n = 0;
                for (uint32_t k = 0; k < c.count; k++) {
                    const umber_command *cmd = &c.commands[k];
                    if (cmd->kind != UMBER_TEXT) {
                        continue;
                    }
                    umber_extent e =
                        umber_measure(core, cmd->text, cmd->length, cmd->p[0], (int)cmd->p[1], cmd->ref, 0, NULL, 0);
                    assert(e.width > 0 && e.width <= cmd->w);
                    assert(cmd->x >= 0 && cmd->x + e.width <= c.scale * (float)l.width);
                    n++;
                }
                if (skin == &rot_spines) {
                    assert(n == 6 && l.controls[l.wide].action == actions[j]);
                    assert(!strcmp(l.controls[l.wide].label, result.label));
                } else {
                    assert(n >= l.actions + 5);
                }
            }
        }
    }
    umber_close(core);
}

static void within(const rot_shelf_layout *l, const rot_canvas *c, umber_cpu *cpu) {
    float scale = c->surface;
    int w = (int)((float)l->surface_width * scale), h = (int)((float)l->surface_height * scale);
    uint8_t *pixels = calloc((size_t)w * (size_t)h, 4);
    assert(pixels);
    umber_frame frame = {.commands = c->commands,
                         .count = c->count,
                         .clips = c->clip,
                         .clip_count = 2,
                         .materials = &c->material,
                         .material_count = 1,
                         .placements = &c->lens,
                         .placement_count = 1};
    assert(umber_cpu_draw(cpu, &frame, pixels, w, h));
    rot_shelf_box boxes[ROT_SHELF_BOXES];
    size_t n = rot_shelf_boxes(l, boxes);
    for (size_t i = 0; i < n; i++) {
        rot_shelf_box b = rot_expand(boxes[i], rot_shelf_reach(l));
        int left = (int)(fmaxf(0, (float)b.x) * scale), right = (int)((float)(b.x + b.w) * scale);
        for (int y = 0; y < h; y++) {
            if ((float)y >= (float)b.y * scale && (float)y < (float)(b.y + b.h) * scale && left < w) {
                memset(pixels + 4 * (y * w + left), 0, 4 * (size_t)((right < w ? right : w) - left));
            }
        }
    }
    for (int i = 0; i < w * h; i++) {
        assert(!pixels[4 * i + 3]);
    }
    free(pixels);
    for (uint32_t i = 0; i < c->pane_count; i++) {
        ush_glass_shape p = c->panes[i];
        bool inside = false;
        for (size_t j = 0; j < n; j++) {
            rot_shelf_box b = boxes[j];
            float half = 1.01f / scale; /* The settings card, and all at another size, stand on whole output pixels. */
            inside |= p.x >= (float)b.x - half && p.y >= (float)b.y - half &&
                      p.x + p.width <= (float)(b.x + b.w) + half && p.y + p.height <= (float)(b.y + b.h) + half;
        }
        float round = 2 * p.radii[0] - (c->snap ? 1 / scale : 0);
        assert(inside && p.material < 2 && p.width >= round && p.height >= round);
    }
}

/* Everything a frame shows, glass included, lies within the margin a capture clears. */
static void reach(const rot_skin *skin, rot_item *items) {
    char why[128];
    umber *core = measuring(skin, why, sizeof why);
    umber_cpu *cpu = umber_cpu_open(skin->faces, skin->fonts, why, sizeof why);
    assert(core && cpu && umber_cpu_set_backdrop(cpu, &(umber_cpu_backdrop){0}));
    bool glass = skin == &rot_liquid || skin == &rot_water;
    rot_config cfg = rot_config_default();
    rot_shelf_model m = {.skin = skin, .items = items, .count = 100, .text = "Copy text", .shown = &cfg};
    rot_shelf_images images = {0};
    rot_shelf_ground ground = {0};
    for (size_t i = 0; i < ROT_SHELF_ROWS + 4; i++) {
        snprintf(items[i].id, sizeof items[i].id, "%zu", i);
        memcpy(images.slots[i].id, items[i].id, sizeof items[i].id);
        assert(rot_image_alloc(60, 40, &images.slots[i].image) == ROT_OK);
        memset(images.slots[i].image.rgba, 200, images.slots[i].image.stride * 40);
    }
    for (int i = 0; i < 48; i++) {
        rot_shelf_settings st = {.can_choose = true, .home = "/home/someone", .hover = {.kind = ROT_PART_BACK}};
        m.settings = i % 32 > 15 ? &st : NULL;
        m.size = i > 15 ? (const char *[]){"small", "medium", "large"}[i % 3] : NULL;
        m.expanded = i > 1;
        m.selected = (size_t)i % 3;
        m.terms = i & 1 ? "39 MB, MIT" : NULL;
        m.departure = i % 16 == 2 || !glass ? 0 : (float)(i % 16) / 15;
        memset(ground.cells, i % 3 * 50, sizeof ground.cells);
        rot_shelf_layout l;
        rot_shelf_arrange(&l, &m, 1280, 720, i % 4 > 2 ? "top-left" : "bottom-right");
        float scale = (float[]){2, 1.25f, 1, 1.5f}[i / 4 % 4];
        rot_canvas c = {.scale = scale * l.size,
                        .surface = scale,
                        .snap = l.size != 1,
                        .core = core,
                        .cpu = cpu,
                        .l = &l,
                        .m = &m,
                        .images = &images,
                        .ground = &ground,
                        .hover = ROT_SHELF_SAVE,
                        .has_glass = i & 1,
                        .number = "100",
                        .title = "100 shots",
                        .hint = "Drag the pile to take all 100"};
        if (glass) {
            skin->draw(&c);
            if (l.hint.w) {
                skin->caption(&c, m.departure);
            }
            rot_settings_draw(&c);
            assert(!c.pane_count == (!c.has_glass || !l.rows));
            within(&l, &c, cpu);
        }
    }
    for (size_t i = 0; i < ROT_SHELF_ROWS + 4; i++) {
        rot_image_free(&images.slots[i].image);
        items[i].id[0] = 0;
    }
    umber_cpu_close(cpu);
    umber_close(core);
}

/* The pointer never leaves an open pile on its way from the pile to a picture, to the next one or to an action. The
 * actions stand in one order in every look, counted from the picture, and all pictures end where they start. */
static void paths(const rot_skin *skin) {
    static const rot_shelf_action order[] = {ROT_SHELF_START_SCROLL, ROT_SHELF_TEXT, ROT_SHELF_COPY, ROT_SHELF_SAVE,
                                             ROT_SHELF_REMOVE};
    rot_item items[4] = {0};
    for (int i = 0; i < 4; i++) {
        items[i].record =
            json_pack("{s:i,s:i,s:s}", "width", (const int[]){900, 200, 400, 90}[i], "height", 400, "kind", "snip");
    }
    const char *places[] = {"bottom-right", "top-left"};
    for (int k = 0; k < 2 * 4; k++) {
        rot_shelf_model m = {.skin = skin,
                             .items = items,
                             .count = 4,
                             .expanded = true,
                             .text = "Copy text",
                             .selected = (size_t)k / 2,
                             .size = k % 3 ? NULL : "large"};
        rot_shelf_layout l;
        rot_shelf_arrange(&l, &m, 1600, 1200, places[k % 2]);
        assert(l.rows == 4 && l.actions == 5);
        for (size_t i = 0; i < 5; i++) {
            assert(l.controls[i].action == order[i]);
            rot_shelf_box a = l.controls[i ? i - 1 : 0].box, b = l.controls[i].box;
            assert(!i || (l.left ? b.x > a.x : b.x < a.x));
        }
        rot_shelf_box touched[ROT_SHELF_TOUCHED], card = l.cards[l.selected - l.first], pile = l.pile[0];
        size_t n = rot_shelf_touched(&l, touched);
        const rot_shelf_box ways[][2] = {{pile, l.cards[0]},        {l.cards[0], l.cards[1]}, {l.cards[2], l.cards[3]},
                                         {card, l.controls[4].box}, {pile, l.close},          {pile, l.settings}};
        for (size_t i = 0; i < sizeof ways / sizeof *ways; i++) {
            for (int step = 0; step <= 100; step++) {
                rot_shelf_box a = ways[i][0], b = ways[i][1];
                int x = (a.x + a.w / 2) * (100 - step) / 100 + (b.x + b.w / 2) * step / 100;
                int y = (a.y + a.h / 2) * (100 - step) / 100 + (b.y + b.h / 2) * step / 100;
                rot_shelf_box at = rot_shelf_outer(&l, rot_area(x, y, 1, 1));
                bool inside = false;
                for (size_t t = 0; t < n; t++) {
                    inside |= rot_shelf_inside(touched[t], at.x, at.y);
                }
                assert(inside);
            }
        }
        m.selected = ROT_SHELF_NO_ROW;
        rot_shelf_arrange(&l, &m, 1600, 1200, places[k % 2]);
        /* The newest is the widest here. A place beside a narrow one, or between two, belongs to a picture. */
        for (int y = 0; y < l.height; y++) {
            size_t index = SIZE_MAX;
            rot_shelf_box near = rot_area(l.cards[0].x + (l.left ? 2 : l.cards[0].w - 3), y, 1, 1);
            near = rot_shelf_outer(&l, near);
            rot_shelf_action hit = rot_shelf_hit(&l, near.x, near.y, &index);
            for (size_t i = 0; i < l.rows; i++) {
                assert(y < l.cards[i].y || y >= l.cards[i].y + l.cards[i].h ||
                       (hit == ROT_SHELF_CARD && index == l.first + i));
            }
        }
        for (size_t i = 1; i < l.rows; i++) {
            rot_shelf_box a = l.cards[0], b = l.cards[i];
            assert(l.left ? a.x + a.w == b.x + b.w : a.x == b.x);
        }
    }
    for (int i = 0; i < 4; i++) {
        json_decref(items[i].record);
    }
}

/* The middle of the pile goes evenly from one edge to the other, and it opens wherever it stands. */
static void places(const rot_skin *skin, rot_item *items) {
    const int outputs[][2] = {{1280, 720}, {2048, 1152}, {2560, 1440}, {1440, 2560}};
    const char *sizes[] = {"small", "medium", "large"};
    for (int k = 0; k < 4 * 3 * 9 * 9 * 2; k++) {
        int w = outputs[k % 4][0], h = outputs[k % 4][1];
        rot_spot spot = {.across = (float)(k / 12 % 9) / 8, .down = (float)(k / 108 % 9) / 8};
        char text[ROT_SPOT_TEXT];
        rot_print_spot(spot, text);
        rot_config cfg = rot_config_default();
        rot_shelf_settings st = {.home = "/home/someone"};
        rot_shelf_model m = {.skin = skin,
                             .items = items,
                             .count = 9,
                             .expanded = true,
                             .selected = ROT_SHELF_NO_ROW,
                             .size = sizes[k / 4 % 3],
                             .shown = &cfg,
                             .settings = k / 972 ? &st : NULL};
        rot_shelf_layout l;
        rot_shelf_arrange(&l, &m, w, h, text);
        assert(l.rows && l.screen_x >= 0 && l.screen_y >= 0);
        assert(l.screen_x + l.surface_width <= w && l.screen_y + l.surface_height <= h);
        rot_shelf_box boxes[ROT_SHELF_BOXES];
        for (size_t i = rot_shelf_boxes(&l, boxes); i-- > 0;) {
            assert(boxes[i].x >= 0 && boxes[i].x + boxes[i].w <= l.surface_width);
            assert(boxes[i].y >= 0 && boxes[i].y + boxes[i].h <= l.surface_height);
        }
        float half_x = (float)skin->center * l.size, half_y = (float)skin->middle * l.size;
        float x = (float)(l.screen_x + l.corner_x) + (l.left ? half_x : -half_x);
        float y = (float)(l.screen_y + l.corner_y) + (l.top ? half_y : -half_y);
        assert(fabsf(x - (half_x + spot.across * ((float)w - 2 * half_x))) <= 1);
        assert(fabsf(y - (half_y + spot.down * ((float)h - 2 * half_y))) <= 1);
        bool snapped[2];
        rot_spot back = rot_shelf_spot(&l, w, h, x, y, 0, snapped);
        assert(fabsf(back.across - spot.across) < .002f && fabsf(back.down - spot.down) < .002f);
        back = rot_shelf_spot(&l, w, h, (float)w / 2 + 9, y, 10, snapped);
        assert(snapped[0] && back.across == .5f);
        back = rot_shelf_spot(&l, w, h, (float)w / 2 + 11, -500, 10, snapped);
        assert(!snapped[0] && back.across > .5f && snapped[1] && back.down == 0);
    }
}

/* On the map a place is dragged, and the buttons beneath align one direction and leave the other. */
static void mapping(void) {
    rot_config cfg = rot_config_default();
    rot_shelf_settings st = {.home = "/home/someone", .tab = ROT_TAB_PLACE};
    rot_shelf_model m = {.skin = &rot_spines, .expanded = true, .alone = true, .shown = &cfg, .settings = &st};
    rot_shelf_layout l;
    rot_shelf_arrange(&l, &m, 2560, 1440, cfg.shelf_place);
    rot_part map = {0}, align[6] = {0};
    for (size_t i = 0; i < st.count; i++) {
        map = st.parts[i].kind == ROT_PART_MAP ? st.parts[i] : map;
        if (st.parts[i].kind == ROT_PART_ALIGN) {
            align[st.parts[i].value] = st.parts[i];
        }
    }
    assert(map.box.w == 312 && map.box.h == 175 && align[5].box.w);
    int x = l.panel.x + map.box.x, y = l.panel.y + map.box.y;
    rot_settings_pointer(&st, &cfg, &l, ROT_PANEL_PRESS, x + map.box.w / 4, y + map.box.h / 3);
    assert(!st.pending && strstr(cfg.shelf_place, "%"));
    rot_settings_pointer(&st, &cfg, &l, ROT_PANEL_MOVE, x + map.box.w / 2 + 2, y + map.box.h + 90);
    assert(st.snapped[0] && st.snapped[1] && !strcmp(cfg.shelf_place, "50.0% 100.0%"));
    /* The file is read again meanwhile, and the drag goes on. */
    rot_config file = rot_config_default();
    rot_settings_reload(&st, &cfg, &file);
    assert(!strcmp(cfg.shelf_place, "50.0% 100.0%"));
    rot_settings_pointer(&st, &cfg, &l, ROT_PANEL_RELEASE, x + map.box.w / 2 + 2, y + map.box.h + 90);
    assert(st.pending == 1U << ROT_SET_PLACE);
    const char *after[] = {"bottom-left", "50.0% 100.0%", "bottom-right", "top-right", "100.0% 50.0%", "bottom-right"};
    for (int i = 0; i < 6; i++) {
        int ax = l.panel.x + align[i].box.x + 9, ay = l.panel.y + align[i].box.y + 9;
        rot_settings_pointer(&st, &cfg, &l, ROT_PANEL_PRESS, ax, ay);
        assert(rot_settings_pointer(&st, &cfg, &l, ROT_PANEL_RELEASE, ax, ay) == ROT_PART_ALIGN);
        assert(!strcmp(cfg.shelf_place, after[i]));
    }
}

/* What a wheel step, a removal and a frame without news must not cost: a new surface size, or an upload. */
static void savings(void) {
    rot_item items[9] = {0};
    json_t *records[] = {json_pack("{s:i,s:i}", "width", 320, "height", 900),
                         json_pack("{s:i,s:i}", "width", 900, "height", 300)};
    rot_shelf_images images = {0};
    for (size_t i = 0; i < 9; i++) {
        items[i].record = records[i % 3 == 0];
        snprintf(items[i].id, sizeof items[i].id, "%zu", i);
        memcpy(images.slots[i].id, items[i].id, sizeof items[i].id);
        assert(rot_image_alloc(60, 40, &images.slots[i].image) == ROT_OK);
    }
    char why[128];
    umber_cpu *cpu = umber_cpu_open(NULL, 0, why, sizeof why);
    assert(cpu);
    const rot_skin *skin;
    for (size_t i = 0; (skin = rot_skin_at(i)); i++) {
        rot_shelf_model m = {.skin = skin, .items = items, .count = 9, .expanded = true};
        rot_shelf_layout l;
        rot_shelf_arrange(&l, &m, 1280, 900, "bottom-right");
        m.standing = l.height;
        int height = l.surface_height;
        for (m.first = 0; m.first < m.count; m.first++) {
            rot_shelf_arrange(&l, &m, 1280, 900, "bottom-right");
            assert(l.surface_height == height && l.surface_width <= skin->open);
        }
        m.first = 0;
        for (m.count = 8; m.count; m.count--) {
            rot_shelf_arrange(&l, &m, 1280, 900, "bottom-right");
            assert(l.surface_height == height);
        }
    }
    uint32_t refs[9];
    for (size_t i = 0; i < 18; i++) {
        const rot_shelf_thumb *thumb = rot_shelf_image(&images, cpu, &items[i % 9]);
        assert(thumb && thumb->ref && (i < 9 || thumb->ref == refs[i % 9]));
        refs[i % 9] = thumb->ref;
    }
    assert(images.last == 9);
    rot_shelf_images_rest(&images);
    assert(rot_shelf_image(&images, cpu, &items[0])->ref == refs[0]);
    rot_shelf_images_forget(&images);
    images.ready = -1;
    rot_shelf_images_close(&images);
    umber_cpu_close(cpu);
    json_decref(records[0]);
    json_decref(records[1]);
}

static void ground(void) {
    static uint32_t pixels[100][100];
    const char *corners[] = {"bottom-right", "top-left"};
    rot_item items[2] = {{.record = json_pack("{s:s}", "kind", "snip")}};
    items[1].record = items[0].record;
    rot_shelf_model m = {.skin = &rot_water, .items = items, .count = 2, .expanded = true};
    for (size_t i = 0; i < 2; i++) {
        rot_shelf_ground *g = calloc(1, sizeof *g);
        assert(g);
        rot_shelf_layout l;
        rot_shelf_arrange(&l, &m, 1280, 720, corners[i]);
        rot_shelf_box over = rot_area(l.bar.x + 100, l.bar.y, 100, 48);
        assert(rot_ground_under(g, &l, over) == ROT_GROUND_MIXED);
        g->area = rot_area(l.bar.x, l.bar.y - 20, 400, 100);
        g->sampled = l;
        for (int part = 0; part < 4; part++) {
            for (int p = 0; p < 10000; p++) {
                bool pale = part == 0 || (part == 2 && p % 100 < 37) || (part == 3 && p % 100 == 37 && p < 3600);
                pixels[p / 100][p % 100] = pale ? 0xfffbfaf6U : 0xff15171cU;
            }
            rot_ground_read(g, pixels[0], 100, 100);
            rot_ground_tone expected = part == 0 ? ROT_GROUND_LIGHT : part == 2 ? ROT_GROUND_MIXED : ROT_GROUND_DARK;
            assert(rot_ground_under(g, &l, over) == expected);
        }
        /* A taller pile keeps what is known, because rows count from the screen edge. */
        rot_shelf_layout taller = l;
        taller.height += 200;
        taller.surface_height += 200;
        taller.corner_y += l.top ? 0 : 200;
        over.y += l.top ? 0 : 200;
        assert(rot_ground_under(g, &taller, over) == ROT_GROUND_DARK);
        over.y -= l.top ? 0 : 200;
        /* So does a larger one, which reaches the same place with other units. */
        rot_shelf_layout large;
        m.size = "large";
        rot_shelf_arrange(&large, &m, 1280, 720, corners[i]);
        m.size = NULL;
        assert(large.size == 1.25f && large.surface_width == rot_water.open * 5 / 4);
        rot_shelf_box same = rot_area(l.left ? over.x : over.x + rot_water.open / 4,
                                      over.y + (l.top ? 0 : large.surface_height - l.height), 100, 48);
        same = rot_area(same.x * 4 / 5, same.y * 4 / 5, 80, 38);
        assert(rot_ground_under(g, &large, same) == ROT_GROUND_DARK);
        /* What the pile covers keeps its last clean reading. */
        for (size_t p = 0; p < sizeof g->cells; p++) {
            g->cells[p] |= 128;
        }
        memset(pixels, 255, sizeof pixels);
        rot_ground_read(g, pixels[0], 100, 100);
        assert(rot_ground_under(g, &l, over) == ROT_GROUND_DARK);
        /* A page that changed around the pile takes the old readings beneath it along. */
        for (int p = 0; p < 10000; p++) {
            size_t at = (size_t)(p % (int)(sizeof g->cells / 2));
            g->cells[2 * at] &= 127;
        }
        rot_ground_read(g, pixels[0], 100, 100);
        assert(rot_ground_under(g, &l, over) == ROT_GROUND_LIGHT);
        for (size_t p = 0; p < sizeof g->cells; p++) {
            assert(!(g->cells[p] & 128) || g->cells[p] == 128);
        }
        rot_ground_reset(g);
        assert(rot_ground_under(g, &l, over) == ROT_GROUND_MIXED);
        /* The caption and the close box wait for a running sample and nothing else does. */
        m.sampling = true;
        rot_shelf_layout waiting;
        rot_shelf_arrange(&waiting, &m, 1280, 720, corners[i]);
        assert(!waiting.hint.w && !waiting.close.w && !waiting.settings.w && waiting.rows == l.rows &&
               waiting.bar.w == l.bar.w);
        m.sampling = false;
        free(g);
    }
    json_decref(items[0].record);
}

static void zones(void) {
    rot_item item = {0};
    rot_shelf_motion motion = {0};
    rot_shelf_model m = {.items = &item, .count = 1, .expanded = true, .motion = &motion};
    json_t *programs =
        json_pack("{s:{s:s,s:s},s:{s:s}}", "a", "name", "Read aloud", "icon", "sound", "b", "name", "Send");
    rot_config cfg = rot_config_default();
    m.programs = programs;
    m.shown = &cfg;
    const char *corners[] = {"top-left", "bottom-right"};
    for (size_t side = 0; side < 2; side++) {
        for (size_t n = 3; n <= 7; n++) {
            /* Seven zones do not fit a screen this narrow at their usual width. */
            const int wide = n == 7 ? 46 : 50;
            snprintf(cfg.actions_enabled, sizeof cfg.actions_enabled, "%s", n == 7 ? "a,b" : n == 6 ? "a" : "");
            item.record = json_pack("{s:s}", "kind", n >= 5 ? "snip" : "scroll");
            m.text = n > 3 ? "Copy text" : NULL;
            m.hover = ROT_SHELF_NONE;
            rot_shelf_layout l;
            rot_shelf_arrange(&l, &m, 500, 360, corners[side]);
            assert(l.actions == n && !l.wide && l.bar.w == wide * (int)n);
            for (size_t j = 5; j < n; j++) {
                assert(l.controls[j - 3].action == (rot_shelf_action)(ROT_SHELF_PROGRAM + j - 5));
                assert(!strcmp(l.controls[j - 3].label, j == 5 ? "Read aloud" : "Send"));
                assert(l.controls[j - 3].icon == (j == 5 ? ROT_ICON_SOUND : ROT_ICON_PLAIN));
            }
            for (size_t j = 0; j < n; j++) {
                rot_shelf_box zone = l.controls[j].box;
                assert(zone.w == wide && zone.h == 100);
                assert(zone.x == (l.left ? l.bar.x + wide * (int)j : l.bar.x + l.bar.w - wide * (int)(j + 1)));
                for (int x = zone.x; x < zone.x + zone.w; x++) {
                    size_t index = SIZE_MAX;
                    m.hover = rot_shelf_hit(&l, x, zone.y, &index);
                    assert(m.hover == l.controls[j].action);
                    for (int frame = 0; frame <= 7; frame++) {
                        m.now += 16;
                        rot_shelf_arrange(&l, &m, 500, 360, corners[side]);
                        assert(l.wide == j && l.controls[j].box.x == zone.x);
                        rot_shelf_box stripe = l.controls[j].stripe;
                        assert(stripe.x <= zone.x && stripe.x + stripe.w >= zone.x + zone.w);
                        int total = 0;
                        for (size_t k = 0; k < n; k++) {
                            rot_shelf_box b = l.controls[k].stripe;
                            assert(b.w >= 30 && b.h == zone.h);
                            assert(b.x == (l.left ? l.bar.x + total : l.bar.x + l.bar.w - total - b.w));
                            total += b.w;
                        }
                        assert(total == l.bar.w);
                        if (frame == 0 && x == zone.x && j) {
                            assert(motion.next == m.now + 16);
                        }
                    }
                    assert(!motion.next && l.controls[j].stripe.w == l.bar.w - (int)(n - 1) * 31);
                }
            }
            if (m.text) {
                m.text_reporting = true;
                m.text = "Working…";
                m.hover = ROT_SHELF_REMOVE;
                rot_shelf_arrange(&l, &m, 500, 360, corners[side]);
                assert(l.controls[l.wide].action == ROT_SHELF_REMOVE);
                m.hover = ROT_SHELF_NONE;
                rot_shelf_arrange(&l, &m, 500, 360, corners[side]);
                assert(l.controls[l.wide].action == ROT_SHELF_TEXT);
                m.text_reporting = false;
            }
            rot_shelf_result saved = {.action = ROT_SHELF_SAVE};
            rot_shelf_finish(&saved, true, 0);
            m.result = &saved;
            m.hover = ROT_SHELF_REMOVE;
            rot_shelf_arrange(&l, &m, 500, 360, corners[side]);
            assert(l.controls[l.wide].action == ROT_SHELF_REMOVE);
            m.hover = ROT_SHELF_NONE;
            rot_shelf_arrange(&l, &m, 500, 360, corners[side]);
            assert(l.controls[l.wide].action == ROT_SHELF_SAVE);
            m.result = NULL;
            json_decref(item.record);
        }
    }
    json_decref(programs);
}

static void swatch(rot_image img, int first, int count, uint32_t rgb) {
    for (int i = first; i < first + count; i++) {
        uint8_t *p = img.rgba + i * 4;
        p[0] = (uint8_t)(rgb >> 16);
        p[1] = (uint8_t)(rgb >> 8);
        p[2] = (uint8_t)rgb;
        p[3] = 255;
    }
}

static void extraction(void) {
    rot_image img = {0};
    assert(rot_image_alloc(40, 25, &img) == ROT_OK);
    swatch(img, 0, 1000, 0xffffff);
    for (int row = 2; row < 23; row += 3) {
        swatch(img, row * 40, 32, 0);
    }
    swatch(img, 80, 8, 0x0055ee);
    uint32_t blue = rot_thumbnail_colour(img);
    assert((blue & 255) > 180 && (blue >> 16) < 100);
    swatch(img, 0, 1000, 0x1f2430);
    swatch(img, 10, 14, 0xe58f6e);
    swatch(img, 88, 9, 0x7fc1a5);
    swatch(img, 160, 7, 0x7aa7e0);
    swatch(img, 201, 110, 0xc6ccd6);
    uint32_t editor = rot_thumbnail_colour(img);
    assert((editor >> 16) > 190 && (editor & 255) < 150);
    for (int i = 0; i < 1000; i++) {
        swatch(img, i, 1, 0x24564c + (uint32_t)(i / 10) * 0x010101);
    }
    rot_oklch photo = rot_to_oklch(rot_thumbnail_colour(img));
    assert(photo.radians > 2.5f && photo.radians < 3.2f);
    assert(photo.lightness >= .49f && photo.lightness <= .73f && photo.chroma > .06f);
    swatch(img, 0, 1000, 0x808080);
    assert(rot_thumbnail_colour(img) == ROT_SLATE);
    swatch(img, 0, 1, 0xff0000);
    assert(rot_thumbnail_colour(img) == ROT_SLATE);
    swatch(img, 0, 1000, 0xffffff);
    swatch(img, 0, 200, 0xff0000);
    uint32_t red = rot_thumbnail_colour(img);
    assert((red >> 16) > 200 && (red & 255) < 120);
    rot_image_free(&img);
}

static double channel(uint32_t byte) {
    double x = (byte & 255) / 255.;
    return x <= .04045 ? x / 12.92 : pow((x + .055) / 1.055, 2.4);
}

static double luminance(uint32_t rgb) {
    return .05 + .2126 * channel(rgb >> 16) + .7152 * channel(rgb >> 8) + .0722 * channel(rgb);
}

static double distance(uint32_t first, uint32_t second) {
    rot_oklch a = rot_to_oklch(first), b = rot_to_oklch(second);
    return hypot(a.lightness - b.lightness, hypot(a.chroma * cos(a.radians) - b.chroma * cos(b.radians),
                                                  a.chroma * sin(a.radians) - b.chroma * sin(b.radians)));
}

static void palette(void) {
    for (uint32_t r = 0; r <= 255; r += 17) {
        for (uint32_t g = 0; g <= 255; g += 17) {
            for (uint32_t b = 0; b <= 255; b += 17) {
                uint32_t main_colour = r << 16 | g << 8 | b;
                assert(rot_from_oklch(rot_to_oklch(main_colour)) == main_colour);
                assert(rot_distinct(main_colour, main_colour) != main_colour);
                uint32_t previous = main_colour;
                for (size_t i = 0; i <= 6; i++) {
                    uint32_t rgb = rot_derived(main_colour, i);
                    if (i) {
                        rgb = rot_distinct(rgb, previous);
                        assert(distance(rgb, previous) >= .06);
                    } else {
                        assert(rgb == main_colour);
                    }
                    previous = rgb;
                    for (size_t j = 0; j < 5; j++) {
                        uint32_t shade = rot_stripe_shade(rgb, j);
                        double on = luminance(rot_stripe_ink(shade)), background = luminance(shade);
                        assert(fmax(on / background, background / on) >= 4.5);
                    }
                }
            }
        }
    }
    assert(rot_distinct(0x878787, 0x808080) != 0x878787);
    assert(rot_distinct(0xaaaaaa, 0x808080) == 0xaaaaaa);
}

static void picker(void) {
    for (uint32_t rgb = 0; rgb <= 0xffffff; rgb += 0x01040d) {
        assert(rot_from_hsv(rot_to_hsv(rgb, (rot_hsv){0})) == rgb);
    }
    rot_hsv colour = rot_to_hsv(0x2f7fae, (rot_hsv){0});
    float hue = colour.hue;
    rot_shelf_box box = rot_area(12, 40, 312, 84);
    rot_pick_field(&colour, box, 0, 500);
    assert(rot_from_hsv(colour) == 0 && colour.hue == hue);
    colour = rot_to_hsv(0, colour);
    rot_pick_field(&colour, box, 900, -9);
    assert(colour.saturation == 1 && colour.value == 1 && colour.hue == hue);
    rot_pick_hue(&colour, box, 900);
    assert(rot_from_hsv(colour) == 0xff0000);
    rot_pick_hue(&colour, box, 12 + 104);
    assert(rot_from_hsv(colour) == 0x00ff00);
}

/* Move over a part and expect the card to find exactly it. */
static bool reached(rot_shelf_settings *st, rot_config *cfg, const rot_shelf_layout *l, rot_part part) {
    float x = (float)part.box.x + (float)part.box.w / 2, y = (float)part.box.y + (float)part.box.h / 2;
    int px = l->panel.x + (int)(x * st->fit), py = l->panel.y + (int)(y * st->fit);
    assert(rot_settings_pointer(st, cfg, l, ROT_PANEL_MOVE, px, py) == ROT_PART_NONE);
    bool found = st->hover.kind == part.kind && st->hover.setting == part.setting && st->hover.value == part.value;
    if (found) {
        size_t index;
        assert(rot_shelf_hit(l, px, py, &index) == ROT_SHELF_PANEL);
        assert(px >= 0 && py >= 0 && px < l->surface_width && py < l->surface_height);
    }
    st->held = false;
    st->hover = (rot_part){0};
    return found;
}

static void draw_card(umber *core, const rot_shelf_layout *l, const rot_shelf_model *m, float scale) {
    static rot_shelf_images images;
    images.ready = 1;
    rot_shelf_ground *ground = calloc(1, sizeof *ground);
    assert(ground);
    rot_canvas c = {.core = core,
                    .ground = ground,
                    .l = l,
                    .m = m,
                    .images = &images,
                    .scale = scale * l->size,
                    .surface = scale,
                    .number = "40"};
    l->skin->draw(&c);
    uint32_t first = c.count;
    rot_settings_draw(&c);
    for (uint32_t i = first; i < c.count; i++) {
        const umber_command *cmd = &c.commands[i];
        if (cmd->kind == UMBER_TEXT) {
            umber_extent e =
                umber_measure(core, cmd->text, cmd->length, cmd->p[0], (int)cmd->p[1], cmd->ref, 0, NULL, 0);
            assert(e.width > 0 && e.width <= cmd->w && cmd->p[0] >= 9 * scale * m->settings->fit);
        }
    }
    free(ground);
}

static void card(const rot_skin *skin, rot_item *items) {
    char why[128];
    umber *core = measuring(skin, why, sizeof why);
    assert(core);
    const char *corners[] = {"top-left", "top-right", "bottom-left", "bottom-right"};
    const char *sizes[] = {"small", "medium", "large"};
    const int outputs[][2] = {{500, 290}, {640, 360}, {853, 480}, {1024, 576}, {1280, 720}, {2560, 1440}};
    json_t *programs = json_object();
    static const char *const icons[] = {"sound", "send", "open", "edit", "search", "other", "sound"};
    for (int i = 0; i <= ROT_PROGRAMS_LISTED; i++) {
        char id[8];
        snprintf(id, sizeof id, "p%d", i);
        json_object_set_new(
            programs, id,
            json_pack("{s:s,s:s,s:s}", "name", i % 2 ? "WWWWWWWWWWWWWWWW" : "Read aloud", "program",
                      i % 3 ? "\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9 and twelve"
                            : "fari",
                      "icon", icons[i]));
    }
    for (size_t k = 0; k < 4 * 3 * 6 * 2 * ROT_TAB_COUNT; k++) {
        rot_config cfg = rot_config_default();
        bool extra = k % 2;
        const char *corner = corners[k / 2 % 4];
        int w = outputs[k / 24 % 6][0], h = outputs[k / 24 % 6][1];
        rot_shelf_reader readers[ROT_READERS];
        for (size_t i = 0; i < ROT_READERS; i++) {
            readers[i] =
                (rot_shelf_reader){.name = "A reader with a long name", .state = "Not installed, not Portuguese"};
        }
        rot_shelf_settings st = {
            .can_choose = extra, .readers = readers, .home = "/home/someone", .tab = (rot_tab)(k / 144)};
        st.reader_count = extra ? ROT_READERS : 0;
        st.reader = (rot_shelf_text_notice){
            .state = ROT_TEXT_OFFER, .license = "Apache-2.0", .terms = "Needs a one-time 39 MB download"};
        if (extra) {
            snprintf(cfg.output_dir, sizeof cfg.output_dir, "%0500d", 7);
            snprintf(cfg.text_languages, sizeof cfg.text_languages, "pt,ja");
            snprintf(cfg.actions_enabled, sizeof cfg.actions_enabled, "p1,p2,p3");
            snprintf(cfg.scroll_button, sizeof cfg.scroll_button, "62.5%% 40%%");
            st.programs = programs;
        }
        rot_shelf_model m = {.skin = skin,
                             .items = items,
                             .count = 40,
                             .expanded = true,
                             .size = sizes[k / 8 % 3],
                             .shown = &cfg,
                             .settings = &st};
        rot_shelf_layout l;
        rot_shelf_arrange(&l, &m, w, h, corner);
        assert(l.surface_width <= w && l.surface_height <= h && l.selected == ROT_SHELF_NO_ROW && !l.bar.w);
        bool left = strstr(corner, "left");
        assert(l.panel.x >= 0 && l.panel.y >= 12 && l.panel.x + l.panel.w <= l.surface_width);
        assert(l.panel.y + l.panel.h <= l.surface_height - 12);
        if (l.rows) {
            rot_shelf_box own[] = {rot_shelf_outer(&l, l.close), rot_shelf_outer(&l, l.settings),
                                   rot_shelf_outer(&l, l.pile[0]), rot_shelf_outer(&l, l.cards[0])};
            for (size_t i = 0; i < 4; i++) {
                assert(apart(own[i], l.panel) && own[i].x >= 0 && own[i].x + own[i].w <= l.surface_width);
                assert(own[i].y >= 0 && own[i].y + own[i].h <= l.surface_height);
                assert(left ? own[i].x < l.panel.x : own[i].x > l.panel.x);
            }
            size_t index;
            assert(rot_shelf_hit(&l, own[1].x + own[1].w / 2, own[1].y + own[1].h / 2, &index) == ROT_SHELF_SETTINGS);
            assert(rot_shelf_hit(&l, own[0].x + own[0].w / 2, own[0].y + own[0].h / 2, &index) == ROT_SHELF_CLOSE);
        }
        draw_card(core, &l, &m, k % 3 ? 1.25f : 2);
        bool seen[sizeof st.parts / sizeof *st.parts] = {0};
        size_t count = st.count;
        for (int turn = 0; turn < 40; turn++) {
            for (size_t i = 0; i < count; i++) {
                rot_part part = st.parts[i];
                if (part.kind < ROT_PART_BACK || reached(&st, &cfg, &l, part)) {
                    seen[i] = true;
                }
            }
            rot_settings_wheel(&st, 1);
            rot_shelf_arrange(&l, &m, w, h, corner);
            assert(st.scroll >= 0 && st.count == count);
        }
        for (size_t i = 0; i < count; i++) {
            assert(seen[i]);
        }
        /* Used controls stay where they are when the pile beside them grows, and move clear afterwards. */
        rot_shelf_box before = l.panel;
        for (int held = 1; held >= 0; held--) {
            st.held = held;
            m.size = "large";
            rot_shelf_arrange(&l, &m, w, h, corner);
            assert(!held || !memcmp(&l.panel, &before, sizeof before));
            assert(held || w < 853 ||
                   (apart(rot_shelf_outer(&l, l.close), l.panel) && apart(rot_shelf_outer(&l, l.pile[0]), l.panel)));
        }
        /* The card belongs to the area that a capture clears, with its shadow. */
        rot_shelf_view v = {0};
        rot_shelf_bus bus = {.existing.region = {.x = l.panel.x + 5, .y = l.panel.y + 5, .width = 1, .height = 1}};
        assert(rot_shelf_overlap(&bus, &v, &l));
        bus.existing.region.x = l.panel.x + l.panel.w + (skin->card.blur ? skin->card.blur - 1 : skin->card.drop) - 1;
        assert(rot_shelf_overlap(&bus, &v, &l));
    }
    /* Without a pile only the card is there, whether pictures exist or not. */
    for (size_t k = 0; k < 24; k++) {
        rot_config cfg = rot_config_default();
        rot_shelf_settings st = {.alone = true, .home = "/home/someone"};
        rot_shelf_model m = {.skin = skin,
                             .items = items,
                             .count = k % 2 ? 40 : 0,
                             .expanded = true,
                             .alone = true,
                             .size = sizes[k / 8 % 3],
                             .shown = &cfg,
                             .settings = &st};
        rot_shelf_layout l;
        int w = k < 12 ? 500 : 1280, h = k < 12 ? 290 : 720;
        rot_shelf_arrange(&l, &m, w, h, corners[k / 2 % 4]);
        assert(!l.rows && l.panel.x >= 0 && l.panel.y >= 0 && l.panel.x + l.panel.w <= l.surface_width);
        assert(l.surface_width <= w && l.surface_height <= h);
        for (int y = 0; y < l.surface_height; y += 3) {
            for (int x = 0; x < l.surface_width; x += 3) {
                size_t index;
                rot_shelf_action hit = rot_shelf_hit(&l, x, y, &index);
                assert(hit == ROT_SHELF_NONE || hit == ROT_SHELF_PANEL);
            }
        }
        draw_card(core, &l, &m, 1.25f);
    }
    json_decref(programs);
    umber_close(core);
}

static void languages(void) {
    rot_config cfg = rot_config_default();
    snprintf(cfg.text_languages, sizeof cfg.text_languages, "JA, zh-Hant,en");
    int count = 0;
    for (int i = 0; rot_settings_language(i); i++) {
        bool on = !strcmp(rot_settings_language(i), "Japanese") || !strcmp(rot_settings_language(i), "English");
        assert(rot_settings_reads(&cfg, i) == on);
        count++;
    }
    assert(count == 12 && !rot_settings_language(-1));
    char others[12];
    rot_settings_other_languages(&cfg, others, sizeof others);
    assert(!strcmp(others, "zh-Hant"));
    snprintf(cfg.text_languages, sizeof cfg.text_languages, "xx,en,a-tag-too-long,yy");
    rot_settings_other_languages(&cfg, others, sizeof others);
    assert(!strcmp(others, "xx, yy"));
}

/* Programs that are missing now keep their place, and one that is turned on comes last. */
static void turning(void) {
    json_t *programs = json_pack("{s:{},s:{}}", "b", "d");
    rot_config cfg = rot_config_default();
    snprintf(cfg.actions_enabled, sizeof cfg.actions_enabled, "gone, b");
    rot_shelf_settings st = {.programs = programs, .fit = 1, .body = {.w = 100, .h = 400}, .count = 4};
    for (int i = 0; i < 4; i++) {
        st.parts[i] = (rot_part){
            .kind = ROT_PART_CHOICE, .setting = ROT_SET_ACTIONS, .value = i, .box = {.y = 20 * i, .w = 100, .h = 20}};
        assert(rot_settings_chose(&st, &cfg, &st.parts[i]) == (i == 1 || i == 2));
    }
    rot_shelf_layout l = {.panel = {.w = 100, .h = 400}};
    static const struct {
        int press;
        const char *list;
    } steps[] = {{1, "gone, b"}, {3, "gone,b,d"}, {0, "gone,d"}, {1, "gone,d,b"}, {2, "gone,b"}, {0, "gone"}};
    for (size_t i = 0; i < sizeof steps / sizeof *steps; i++) {
        int y = 20 * steps[i].press + 10;
        rot_settings_pointer(&st, &cfg, &l, ROT_PANEL_PRESS, 50, y);
        assert(rot_settings_pointer(&st, &cfg, &l, ROT_PANEL_RELEASE, 50, y) == ROT_PART_CHOICE);
        assert(!strcmp(cfg.actions_enabled, steps[i].list));
        assert(i ? st.pending == 1U << ROT_SET_ACTIONS : !st.pending);
    }
    json_decref(programs);
}

static void saving(void) {
    rot_shelf_settings st = {.home = "/home/someone"};
    rot_config file = rot_config_default(), shown = file;
    st.saved = file;
    const char *key;
    char value[1024];
    assert(!rot_settings_next(&st, &shown, &key, value, sizeof value));
    memcpy(shown.shelf_size, "small", 6);
    rot_settings_change(&st, ROT_SET_SIZE);
    shown.shelf_hint = false;
    rot_settings_change(&st, ROT_SET_HINT);
    assert(rot_settings_next(&st, &shown, &key, value, sizeof value));
    assert(!strcmp(key, "shelf.size") && !strcmp(value, "small"));
    assert(!rot_settings_next(&st, &shown, &key, value, sizeof value));
    /* The file is read while one change is running and another waits. */
    file.max_mb = 7;
    rot_settings_reload(&st, &shown, &file);
    assert(shown.max_mb == 7 && !shown.shelf_hint && !strcmp(shown.shelf_size, "small"));
    /* A second choice made during the save of the first is sent after it. */
    memcpy(shown.shelf_size, "large", 6);
    rot_settings_change(&st, ROT_SET_SIZE);
    memcpy(file.shelf_size, "small", 6);
    rot_settings_finish(&st, &shown, true, &file);
    assert(!strcmp(shown.shelf_size, "large") && !st.error);
    assert(rot_settings_next(&st, &shown, &key, value, sizeof value) && !strcmp(value, "large"));
    rot_settings_finish(&st, &shown, false, &file);
    assert(!strcmp(shown.shelf_size, "small") && shown.shelf_hint && !st.pending);
    assert(!strcmp(st.error, "Size not saved. The old one is back."));
    /* The next choice clears the message. A file that cannot be read leaves the last known values. */
    shown.shelf_colour_rgba = 0x2f7faeff;
    rot_settings_change(&st, ROT_SET_COLOUR);
    assert(!st.error && rot_settings_next(&st, &shown, &key, value, sizeof value) && !strcmp(value, "#2F7FAE"));
    rot_settings_finish(&st, &shown, true, NULL);
    assert(st.error && !shown.shelf_colour_rgba && !strcmp(shown.shelf_size, "small"));
    st.pressed.kind = ROT_PART_HUE;
    shown.shelf_colour_rgba = 0x102030ff;
    rot_settings_reload(&st, &shown, &file);
    assert(shown.shelf_colour_rgba == 0x102030ff);
    rot_settings_leave(&st);
    assert(rot_settings_next(&st, &shown, &key, value, sizeof value) && !strcmp(value, "#102030"));
    rot_settings_finish(&st, &shown, true, &file);
    const struct {
        rot_setting setting;
        const char *key, *value;
    } cases[] = {
        {.setting = ROT_SET_SKIN, .key = "shelf.skin", .value = "spines"},
        {.setting = ROT_SET_COLOUR, .key = "shelf.colour", .value = "auto"},
        {.setting = ROT_SET_HINT, .key = "shelf.hint", .value = "true"},
        {.setting = ROT_SET_MOTION, .key = "interface.motion", .value = "true"},
        {.setting = ROT_SET_PLACE, .key = "shelf.place", .value = "bottom-right"},
        {.setting = ROT_SET_BORDER, .key = "overlay.enabled", .value = "true"},
        {.setting = ROT_SET_BORDER_WIDTH, .key = "overlay.width", .value = "4"},
        {.setting = ROT_SET_BORDER_COLOUR, .key = "overlay.color", .value = "#F6C177FF"},
        {.setting = ROT_SET_BUTTON, .key = "scroll.button", .value = "box"},
        {.setting = ROT_SET_ACTIONS, .key = "actions.enabled", .value = ""},
        {.setting = ROT_SET_COPY, .key = "capture.copy", .value = "auto"},
        {.setting = ROT_SET_LAYERS, .key = "capture.layers", .value = "include"},
        {.setting = ROT_SET_FOLDER, .key = "output.directory", .value = ""},
        {.setting = ROT_SET_LANGUAGES, .key = "text.languages", .value = ""},
        {.setting = ROT_SET_READER, .key = "text.provider", .value = ""},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        rot_settings_change(&st, cases[i].setting);
        assert(rot_settings_next(&st, &shown, &key, value, sizeof value));
        assert(!strcmp(key, cases[i].key) && !strcmp(value, cases[i].value));
        rot_settings_finish(&st, &shown, true, &file);
    }
}

static void skins(void) {
    rot_item *items = calloc(102, sizeof *items);
    assert(items);
    for (size_t i = 0; i < 102; i++) {
        items[i].record = json_pack("{s:i,s:i,s:s,s:b}", "width", i % 2 ? 320 : 640, "height", i % 2 ? 1800 : 360,
                                    "kind", i % 3 ? "scroll" : "snip", "scrollable", i % 4 != 1);
    }
    const rot_skin *skins[] = {&rot_spines, &rot_pills, &rot_bits, &rot_roll, &rot_liquid, &rot_water};
    for (size_t i = 0; i < sizeof skins / sizeof *skins; i++) {
        assert(rot_skin_find(skins[i]->name) == skins[i]);
        bounds(skins[i], items);
        clearing(skins[i], items);
        sizes(skins[i], items);
        card(skins[i], items);
        labels(skins[i], items);
        reach(skins[i], items);
        paths(skins[i]);
        places(skins[i], items);
        stopping(skins[i], items);
        assert(rot_skin_at(i) == skins[i]);
    }
    assert(!rot_skin_find("missing") && !rot_skin_at(6));
    for (size_t i = 0; i < 102; i++) {
        json_decref(items[i].record);
    }
    free(items);
}

/* The tip folds away at the side of the pile, so what is left of it ends where it always ended. */
static void folding(void) {
    char why[128];
    umber *core = umber_open(NULL, rot_spines.faces, rot_spines.fonts, why, sizeof why);
    assert(core);
    const char *corners[] = {"top-left", "bottom-right"};
    rot_shelf_model m = {.skin = &rot_spines, .count = 2, .expanded = true};
    rot_item items[2] = {{.record = json_object()}};
    items[1].record = items[0].record;
    m.items = items;
    for (int i = 0; i < 2 * 11; i++) {
        rot_shelf_layout l;
        rot_shelf_arrange(&l, &m, 1280, 720, corners[i % 2]);
        rot_canvas c = {.scale = i % 3 ? 1.25f : 2, .core = core, .l = &l, .m = &m, .number = "2"};
        float left = (float)l.hint.x * c.scale, right = (float)(l.hint.x + l.hint.w) * c.scale;
        float folded = (float)l.hint.w * (float)(i / 2) / 10 * c.scale;
        rot_spines.caption(&c, (float)(i / 2) / 10);
        assert(fabsf((float)c.clip[0] - (l.left ? left : left + folded)) <= 2);
        assert(fabsf((float)(c.clip[0] + c.clip[2]) - (l.left ? right - folded : right)) <= 2);
    }
    json_decref(items[0].record);
    umber_close(core);
}

/* Every movement arrives, rests without a wish to be called again, and turns around where it is. */
static void moving(const rot_skin *skin) {
    rot_item items[4] = {0};
    for (int i = 0; i < 4; i++) {
        snprintf(items[i].id, sizeof items[i].id, "%d", i);
        items[i].record = json_pack("{s:s}", "kind", "shot");
    }
    rot_config cfg = rot_config_default();
    rot_shelf_model m = {
        .skin = skin, .items = items + 1, .count = 3, .selected = ROT_SHELF_NO_ROW, .hover = ROT_SHELF_NONE};
    m.shown = &cfg;
    rot_shelf_moves v = {0};
    rot_shelf_layout l;
    int64_t now = 1000;
    enum { APPEAR, EXPAND, POINT, FOLD, UNFOLD, ARRIVE, CLOSE, STEPS };
    for (int step = 0; step < STEPS; step++) {
        m.expanded = step >= EXPAND;
        m.selected = step >= POINT ? 0 : ROT_SHELF_NO_ROW;
        m.hover = step == POINT ? ROT_SHELF_COPY : ROT_SHELF_NONE;
        v.folding = step == FOLD;
        v.leaving = step == CLOSE;
        if (step == ARRIVE) {
            m.items = items;
            m.count = 4;
        }
        rot_shelf_arrange(&l, &m, 1280, 720, "bottom-right");
        int64_t began = now;
        int drawn = 0;
        do {
            rot_shelf_move(&v, &l, &m, now);
            assert(!l.travel.w == !v.next);
            for (size_t i = 0; l.travel.w && i < l.rows; i++) {
                rot_shelf_box at = l.cards[i];
                at.y += (int)rot_shelf_card_drift(&v, &l, i);
                int bottom = at.y + at.h < l.surface_height ? at.y + at.h : l.surface_height;
                assert(at.y >= l.travel.y && bottom <= l.travel.y + l.travel.h);
            }
            drawn++;
            now = v.next ? v.next : now;
            /* The pointer comes back before the rows are on the pile. */
        } while (v.next && !(step == FOLD && drawn == 4));
        assert(now - began <= 640 && drawn > 2);
        if (step == FOLD) {
            assert(v.open > 0 && v.open < 1);
            continue;
        }
        assert(!v.last && v.whole == (float)(step != CLOSE) && v.land == 1 && v.open == (float)m.expanded);
        for (size_t i = 0; i < l.rows; i++) {
            assert(rot_shelf_card_drift(&v, &l, i) == 0 && v.cards[i].show == 1);
        }
        assert(v.glow[ROT_SHELF_COPY] == (float)(step == POINT) && rot_shelf_bar_drift(&v, &l) == 0);
        now += 5000;
    }
    /* Somebody who wants no movement sees the end of each at once. */
    v = (rot_shelf_moves){0};
    m.still = true;
    rot_shelf_move(&v, &l, &m, now);
    assert(!v.next && !l.travel.w && v.whole == 1 && v.open == 1 && v.land == 1);
    for (int i = 0; i < 4; i++) {
        json_decref(items[i].record);
    }
}

/* A pile that passes the middle of the screen begins as it was, and every part glides to the other side from there. */
static void sides(const rot_skin *skin) {
    rot_item items[3] = {0};
    rot_config cfg = rot_config_default();
    rot_shelf_settings st = {.carried = true};
    rot_shelf_model m = {.skin = skin, .items = items, .count = 3, .selected = ROT_SHELF_NO_ROW, .carried = &st};
    m.shown = &cfg;
    for (int i = 0; i < 3; i++) {
        snprintf(items[i].id, sizeof items[i].id, "%d", i);
    }
    rot_shelf_moves v = {.whole = 1, .land = 1, .newest = "0"};
    rot_shelf_layout l, was;
    int64_t now = 1000;
    rot_shelf_arrange(&was, &m, 1280, 720, "51% 51%");
    assert(!was.left && !was.top);
    rot_shelf_move(&v, &was, &m, now);
    assert(!v.turning);
    rot_shelf_arrange(&l, &m, 1280, 720, "49% 49%");
    assert(l.left && l.top);
    rot_shelf_move(&v, &l, &m, now + 1);
    assert(v.turning && v.turn[0] > .9f && v.turn[1] > .9f && v.next);
    v.turn[0] = v.turn[1] = 1;
    const rot_shelf_box here[] = {l.pile[0], l.pile[1], l.pile[2], l.badge};
    const rot_shelf_box there[] = {was.pile[0], was.pile[1], was.pile[2], was.badge};
    /* Both count from their own corner, so the middle of the pile is what they have in common. */
    int across = 2 * skin->center - l.width, down = 2 * skin->middle - l.height;
    for (int i = 0; i < 4; i++) {
        assert(!here[i].w || (here[i].x + (int)rot_shelf_turn(&v, &l, here[i], 0) == there[i].x + across &&
                              here[i].y + (int)rot_shelf_turn(&v, &l, here[i], 1) == there[i].y + down));
    }
    /* Half way back, it turns around where it is. */
    v.turn[0] = .75f;
    rot_shelf_arrange(&l, &m, 1280, 720, "51% 49%");
    rot_shelf_move(&v, &l, &m, now + 1);
    assert(v.turn[0] <= .25f && v.turn[0] > .2f && v.turn[1] > .9f);
    int64_t began = now;
    while (v.next) {
        now = v.next;
        rot_shelf_move(&v, &l, &m, now);
    }
    assert(!v.turning && v.turn[0] <= 0 && v.turn[1] <= 0 && now - began < 600);
    m.still = true;
    rot_shelf_arrange(&l, &m, 1280, 720, "49% 51%");
    rot_shelf_move(&v, &l, &m, now + 16);
    assert(!v.turning && !v.next);
}

/* The pictures follow a pile that is carried, each behind the one before it, also from one output to the next. */
static void trailing(const rot_skin *skin) {
    rot_item items[3] = {0};
    rot_config cfg = rot_config_default();
    rot_shelf_settings st = {.carried = true};
    rot_shelf_model m = {.skin = skin, .items = items, .count = 3, .selected = ROT_SHELF_NO_ROW, .carried = &st};
    m.shown = &cfg;
    for (int i = 0; i < 3; i++) {
        snprintf(items[i].id, sizeof items[i].id, "%d", i);
    }
    rot_shelf_moves v = {.whole = 1, .land = 1, .newest = "0"};
    rot_shelf_layout l;
    int64_t now = 1000;
    static const char *const places[] = {"50% 50%", "44% 50%", "38% 50%", "32% 50%"};
    for (int i = 0; i < 4; i++, now += 48) {
        rot_shelf_arrange(&l, &m, 1280, 720, places[i]);
        assert(l.surface_width == 1280 && l.surface_height == 720 && !l.rows);
        rot_shelf_move(&v, &l, &m, now);
        assert(v.trailing == (i > 0));
    }
    for (int i = 0; i < ROT_TRAIL; i++) {
        assert(v.trail[i][0] > (i ? v.trail[i - 1][0] : 0) && v.trail[i][1] == 0);
        assert(v.trail[i][0] < 220 && l.travel.x + l.travel.w <= 1280);
    }
    /* The same place on the screen, counted from another output. */
    int x = v.trail_x, y = v.trail_y;
    m.desk_x = 1280;
    rot_shelf_move(&v, &l, &m, now);
    assert(v.trail_x == x + 1280 && v.trail_y == y && v.trail[ROT_TRAIL - 1][0] < -200);
    int64_t began = now;
    while (v.next) {
        now = v.next;
        rot_shelf_move(&v, &l, &m, now);
    }
    assert(!v.trailing && now - began < 1200 && !l.travel.w);
    /* Nothing follows for somebody who wants no movement. */
    m.still = true;
    rot_shelf_arrange(&l, &m, 1280, 720, "0% 0%");
    rot_shelf_move(&v, &l, &m, now + 16);
    assert(!v.trailing && !v.next);
}

int main(void) {
    for (size_t i = 0; rot_skin_at(i); i++) {
        moving(rot_skin_at(i));
        trailing(rot_skin_at(i));
        sides(rot_skin_at(i));
    }
    folding();
    hint_clock();
    skins();
    ground();
    zones();
    picker();
    saving();
    turning();
    languages();
    extraction();
    palette();
    consent();
    following();
    results();
    buttons();
    fixed_button();
    mapping();
    layout();
    messages();
    states();
    savings();
    puts("shelf tests passed");
    return 0;
}
