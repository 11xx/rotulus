#define _GNU_SOURCE
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "shelf_colour.h"
#include "shelf_skin.h"
#include "shelf_draw.h"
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
    assert(l->actions == (rot_item_can_scroll(&m->items[m->selected]) ? 5 : 4));
    check_box(l, l->close, ROT_SHELF_CLOSE, 0);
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
    for (size_t i = 0; i < 4; i++) {
        for (size_t j = 0; j < sizeof outputs / sizeof *outputs; j++) {
            int w = outputs[j][0], h = outputs[j][1];
            for (m.count = 1; m.count <= 40; m.count++) {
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
}

static void clearing(const rot_skin *skin, rot_item *items) {
    rot_shelf_model m = {.skin = skin, .items = items, .count = 100, .expanded = true};
    rot_shelf_layout l;
    rot_shelf_arrange(&l, &m, 1280, 720, "bottom-right");
    rot_shelf_view v = {0};
    rot_shelf_bus bus = {.existing_scroll = {.x = l.hint.x + 50, .y = l.hint.y + 12, .width = 1, .height = 1}};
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
    bus.existing_scroll.x = l.bar.x - skin->margin;
    bus.existing_scroll.y = l.bar.y + 10;
    assert(rot_shelf_overlap(&bus, &v, &l));
    bus.existing_scroll.x--;
    assert(!rot_shelf_overlap(&bus, &v, &l));
}

static void labels(const rot_skin *skin, rot_item *items) {
    char why[128];
    umber *core = umber_open(NULL, skin->faces, skin->fonts, why, sizeof why);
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
                skin->button(&c, rot_area(10, 10, 92, 38));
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
                    assert(n == 5 && l.controls[l.wide].action == actions[j]);
                    assert(!strcmp(l.controls[l.wide].label, result.label));
                } else {
                    assert(n >= l.actions + 4);
                }
            }
        }
    }
    umber_close(core);
}

static void within(const rot_shelf_layout *l, const rot_canvas *c, umber_cpu *cpu) {
    int w = (int)((float)l->width * c->scale), h = (int)((float)l->height * c->scale);
    uint8_t *pixels = calloc((size_t)w * (size_t)h, 4);
    assert(pixels);
    umber_frame frame = {.commands = c->commands,
                         .count = c->count,
                         .clips = c->clip,
                         .clip_count = 1,
                         .materials = &c->material,
                         .material_count = 1,
                         .placements = &c->lens,
                         .placement_count = 1};
    assert(umber_cpu_draw(cpu, &frame, pixels, w, h));
    rot_shelf_box boxes[ROT_SHELF_BOXES];
    size_t n = rot_shelf_boxes(l, boxes);
    for (size_t i = 0; i < n; i++) {
        rot_shelf_box b = rot_expand(boxes[i], l->skin->margin);
        int left = (int)(fmaxf(0, (float)b.x) * c->scale), right = (int)((float)(b.x + b.w) * c->scale);
        for (int y = 0; y < h; y++) {
            if ((float)y >= (float)b.y * c->scale && (float)y < (float)(b.y + b.h) * c->scale && left < w) {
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
            inside |= p.x >= (float)b.x && p.y >= (float)b.y && p.x + p.width <= (float)(b.x + b.w) &&
                      p.y + p.height <= (float)(b.y + b.h);
        }
        assert(inside && p.material < 2 && p.width >= 2 * p.radii[0] && p.height >= 2 * p.radii[0]);
    }
}

/* Everything a frame shows, glass included, lies within the margin a capture clears. */
static void reach(const rot_skin *skin, rot_item *items) {
    char why[128];
    umber *core = umber_open(NULL, skin->faces, skin->fonts, why, sizeof why);
    umber_cpu *cpu = umber_cpu_open(skin->faces, skin->fonts, why, sizeof why);
    assert(core && cpu && umber_cpu_set_backdrop(cpu, &(umber_cpu_backdrop){0}));
    bool glass = skin == &rot_liquid || skin == &rot_water;
    rot_shelf_model m = {.skin = skin, .items = items, .count = 100, .text = "Copy text"};
    rot_shelf_images images = {0};
    rot_shelf_ground ground = {0};
    for (size_t i = 0; i < ROT_SHELF_ROWS + 4; i++) {
        snprintf(items[i].id, sizeof items[i].id, "%zu", i);
        memcpy(images.slots[i].id, items[i].id, sizeof items[i].id);
        assert(rot_image_alloc(60, 40, &images.slots[i].image) == ROT_OK);
        memset(images.slots[i].image.rgba, 200, images.slots[i].image.stride * 40);
    }
    for (int i = 0; i < 16; i++) {
        m.expanded = i > 1;
        m.selected = (size_t)i % 3;
        m.terms = i & 1 ? "39 MB, MIT" : NULL;
        m.departure = i == 2 || !glass ? 0 : (float)(i - 2) / 14;
        memset(ground.cells, i % 3 * 50, sizeof ground.cells);
        rot_shelf_layout l;
        rot_shelf_arrange(&l, &m, 1280, 720, i % 4 > 2 ? "top-left" : "bottom-right");
        rot_canvas c = {.scale = (float[]){2, 1.25f, 1, 1.5f}[i / 4],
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
        c.surface = c.scale;
        if (glass) {
            skin->draw(&c);
            if (l.hint.w) {
                skin->caption(&c, m.departure);
            }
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
        g->top = l.top;
        g->height = l.height;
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
        over.y += l.top ? 0 : 200;
        assert(rot_ground_under(g, &taller, over) == ROT_GROUND_DARK);
        over.y -= l.top ? 0 : 200;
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
        assert(!waiting.hint.w && !waiting.close.w && waiting.rows == l.rows && waiting.bar.w == l.bar.w);
        m.sampling = false;
        free(g);
    }
    json_decref(items[0].record);
}

static void zones(void) {
    rot_item item = {0};
    rot_shelf_motion motion = {0};
    rot_shelf_model m = {.items = &item, .count = 1, .expanded = true, .motion = &motion};
    const char *corners[] = {"top-left", "bottom-right"};
    for (size_t side = 0; side < 2; side++) {
        for (size_t n = 3; n <= 5; n++) {
            item.record = json_pack("{s:s}", "kind", n == 5 ? "snip" : "scroll");
            m.text = n > 3 ? "Copy text" : NULL;
            m.hover = ROT_SHELF_NONE;
            rot_shelf_layout l;
            rot_shelf_arrange(&l, &m, 500, 360, corners[side]);
            assert(l.actions == n && !l.wide && l.bar.w == 50 * (int)n);
            for (size_t j = 0; j < n; j++) {
                rot_shelf_box zone = l.controls[j].box;
                assert(zone.w == 50 && zone.h == 100);
                assert(zone.x == (l.left ? l.bar.x + 50 * (int)j : l.bar.x + l.bar.w - 50 * (int)(j + 1)));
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
                rot_shelf_arrange(&l, &m, 500, 360, corners[side]);
                assert(l.controls[l.wide].action == ROT_SHELF_TEXT);
                m.text_reporting = false;
            }
            json_decref(item.record);
        }
    }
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

static void skins(void) {
    rot_item *items = calloc(102, sizeof *items);
    assert(items);
    for (size_t i = 0; i < 102; i++) {
        items[i].record = json_pack("{s:i,s:i,s:s,s:b}", "width", i % 2 ? 320 : 640, "height", i % 2 ? 1800 : 360,
                                    "kind", i % 3 ? "scroll" : "snip", "scrollable", i % 4 != 1);
    }
    const rot_skin *skins[] = {&rot_spines, &rot_bits, &rot_roll, &rot_liquid, &rot_water};
    for (size_t i = 0; i < sizeof skins / sizeof *skins; i++) {
        assert(rot_skin_find(skins[i]->name) == skins[i]);
        bounds(skins[i], items);
        clearing(skins[i], items);
        if (skins[i]->fonts) {
            labels(skins[i], items);
        }
        reach(skins[i], items);
    }
    assert(!rot_skin_find("missing"));
    for (size_t i = 0; i < 102; i++) {
        json_decref(items[i].record);
    }
    free(items);
}

int main(void) {
    hint_clock();
    skins();
    ground();
    zones();
    extraction();
    palette();
    consent();
    following();
    results();
    buttons();
    layout();
    messages();
    states();
    puts("shelf tests passed");
    return 0;
}
