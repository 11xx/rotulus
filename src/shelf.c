#define _GNU_SOURCE
#include "shelf.h"
#include "hyprland.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <malloc.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/pidfd.h>
#include <sys/wait.h>
#include <unistd.h>

#include <linux/input-event-codes.h>

#include "cli_signals.h"
#include "session.h"
#include "shelf_button.h"
#include "shelf_colour.h"
#include "shelf_drag.h"
#include "shelf_draw.h"
#include "shelf_settings.h"
#include "shelf_skin.h"
#include "shelf_stage.h"
#include "shelf_text.h"

/* How long a closed pile keeps the buffers it opens with. After that it holds nothing and never wakes. */
enum { ROT_WARM_MS = 10000 };
/* How long it stays open without the pointer, which may only have slipped off. */
enum { ROT_LINGER_MS = 500 };
/* How long it stays folded once it was carried somewhere, for the pointer to go. */
enum { ROT_REST_MS = 700 };
/* How long a compositor may take to show a surface where it was put. */
enum { ROT_GLIDE_MS = 1500 };

typedef struct shelf {
    rot_config cfg;
    const char *config_path;
    rot_shelf_bus bus;
    rot_shelf_layer layer;
    rot_shelf_view pile;
    rot_shelf_button button;
    rot_shelf_text text;
    rot_shelf_images images;
    rot_shelf_layout layout;
    rot_shelf_model model;
    rot_shelf_result result;
    rot_shelf_hint hint;
    rot_shelf_motion motion;
    rot_shelf_moves moves;
    rot_shelf_ground ground;
    rot_shelf_settings settings;
    rot_item *items;
    rot_shelf_action hover, pressed;
    int press_x, press_y, pointer_x, pointer_y;
    int hold_x, hold_y; /* where on the screen the button went down */
    int64_t collapse, expiry, removed, release;
    uint32_t serial;
    bool early; /* a frame is due as soon as the compositor has used the last one */
    bool heir; /* the open picture is gone, and the one in its place is selected */
    bool moves_on; /* a new picture was taken, and the pile goes to the output that shows it */
    bool aim, dirty, dragging, done, on_card;
    pid_t child;
    json_t *programs; /* What other programs offer for a picture. */
    rot_shelf_result asked; /* The program being started, whose child has a place of its own. */
    bool refused; /* It did not start, which is still to be shown. */
    int child_fd, scroll_fd, program_fd;
    pid_t program;
    int shown_fd; /* Told once when the card is on the screen, for a command that waits. */
    bool alone; /* Only the settings card, for as long as nothing asks for the pile. */
    bool unseen; /* Closed, and only here until a scroll ends, a reader is installed or a text is copied. */
    bool inside; /* the pointer */
    int64_t awaited; /* Until then a scroll is expected to begin or its picture to come. */
    char place[64]; /* The output for the card alone, empty for any. */
    char hung[ROT_SPOT_TEXT]; /* where the pile stands, as in the settings */
    float grip_x, grip_y; /* from the pointer to the middle of a pile that is carried */
    uint32_t grip; /* the button that carries it */
    bool lifted; /* The right button is down on the pile and has not moved yet. */
    rot_shelf_box placed; /* the surface on its output */
    int64_t gliding; /* Until then it may still be on the way there. */
    rot_shelf_stages stages; /* the other outputs, while the pile may go there */
    char stand[64]; /* the output the pile was carried to, or empty */
    bool put_down; /* The button that carries the pile is up. */
    bool behind; /* The pointer has moved since the pile followed it. */
    int64_t adrift; /* Until then the pointer may still be counted from where the surface was. */
    int64_t quiet; /* When the compositor may animate the surface again, or 0. */
    int64_t rest; /* Until then a pile that was put down stays folded beneath the pointer. */
} shelf;

static void free_items(shelf *s) {
    for (size_t i = 0; i < s->model.count; i++) {
        json_decref(s->items[i].record);
    }
    free(s->items);
    s->items = NULL;
    s->model = (rot_shelf_model){0};
}

/* Layouts borrow the names, so an unchanged list stays. */
static void find_programs(shelf *s) {
    json_t *found = rot_actions_find(NULL);
    if (json_equal(found, s->programs)) {
        json_decref(found);
        return;
    }
    json_decref(s->programs);
    s->programs = found;
    s->pressed = ROT_SHELF_NONE;
    s->settings.pressed = s->settings.hover = (rot_part){0};
    s->dirty = true;
}

static bool refresh(shelf *s) {
    rot_config cfg;
    if (s->layer.skin && rot_config_load(s->config_path, &cfg, NULL, 0) == ROT_OK) {
        rot_settings_reload(&s->settings, &s->cfg, &cfg);
    }
    s->layer.skin = rot_skin_find(s->cfg.shelf_skin);
    find_programs(s);
    rot_store store = {0};
    if (!rot_store_open(&store, &s->cfg)) {
        return false;
    }
    rot_item *items = calloc(store.count, sizeof *items);
    if (store.count && !items) {
        rot_store_close(&store);
        return false;
    }
    size_t n = 0;
    int64_t age = (int64_t)s->cfg.max_age_hours * 3600000;
    s->expiry = INT64_MAX;
    for (size_t i = 0; i < store.count; i++) {
        rot_item item = store.items[i];
        if (item.hidden) {
            continue;
        }
        items[n++] = item;
        json_incref(item.record);
        int64_t created = json_integer_value(json_object_get(item.record, "created_at"));
        if (created < INT64_MAX - age && created + age < s->expiry) {
            s->expiry = created + age;
        }
    }
    rot_store_close(&store);
    rot_shelf_model model = s->model;
    const char *open = model.selected < model.count ? model.items[model.selected].id : NULL;
    rot_shelf_follow(&model, items, n);
    if (open && model.selected != ROT_SHELF_NO_ROW) {
        const rot_item *next = &items[model.selected];
        s->heir |= strcmp(next->id, open) && strcmp(rot_item_string(next, "replaces"), open);
    }
    s->moves.leaving &= !s->bus.pile;
    s->moves_on |= s->bus.snip;
    s->alone &= !s->bus.pile || !n;
    s->unseen &= s->alone;
    s->bus.pile = false;
    free_items(s);
    s->items = items;
    s->model = (rot_shelf_model){.skin = s->layer.skin,
                                 .items = items,
                                 .count = n,
                                 .expanded = model.expanded,
                                 .selected = model.selected,
                                 .first = model.first,
                                 .standing = model.standing,
                                 .stop = model.stop,
                                 .stopping = model.stopping};
    s->aim = model.expanded;
    s->pressed = ROT_SHELF_NONE;
    s->dirty = true;
    s->bus.refresh = false;
    if (s->bus.arrival.image.rgba) {
        rot_shelf_images_add(&s->images, s->bus.arrival.id, s->bus.arrival.image);
        s->bus.arrival = (rot_shelf_arrival){0};
    }
    rot_shelf_button_update(&s->button, n ? items : NULL, s->bus.snip);
    s->bus.snip = false;
    return true;
}

/* An open pile stays where it is, whichever picture is the newest one left. */
static bool find_output(const shelf *s, const char *name, ush_layer_output_info *out) {
    for (size_t i = 0; i < ush_layer_output_count(s->layer.host); i++) {
        if (ush_layer_output_info_at(s->layer.host, i, out) && !strcmp(out->name, name)) {
            return true;
        }
    }
    return false;
}

static bool keep_output(const shelf *s, ush_layer_output_info *out) {
    return s->pile.target.surface && !s->moves_on && find_output(s, s->pile.output.name, out);
}

static bool choose_output(shelf *s, ush_layer_output_info *out) {
    if (*s->stand) {
        if (find_output(s, s->stand, out)) {
            s->moves_on = false;
            return true;
        }
        *s->stand = 0;
    }
    if (keep_output(s, out)) {
        return true;
    }
    if (s->alone) {
        if (find_output(s, s->place, out)) {
            return true;
        }
    }
    rot_rect region = {0};
    if (!s->alone) {
        rot_cli_parse_geometry(rot_item_string(s->items, "geometry"), &region);
    }
    bool found = rot_shelf_output_of(s->layer.host, region, s->alone ? "" : rot_item_string(s->items, "outputs"), out);
    s->moves_on &= !found;
    return found;
}

static bool same_output(const ush_layer_output_info *a, const ush_layer_output_info *b) {
    return !strcmp(a->name, b->name) && a->logical_x == b->logical_x && a->logical_y == b->logical_y &&
           a->logical_w == b->logical_w && a->logical_h == b->logical_h;
}

/* Rows can move beneath a resting pointer. Pictures stay closed beside an open settings card. */
static void aim(shelf *s, int left, int top) {
    if (!s->collapse && !s->moves.folding && !s->dragging && !s->settings.open) {
        s->model.selected = s->layout.selected;
        s->hover = rot_shelf_hit(&s->layout, s->pointer_x - left, s->pointer_y - top, &s->model.selected);
        if (s->heir && (s->hover == ROT_SHELF_NONE || s->hover == ROT_SHELF_PILE || s->hover == ROT_SHELF_CLOSE ||
                        s->hover == ROT_SHELF_SETTINGS)) {
            s->model.selected = ROT_SHELF_NO_ROW;
        }
    } else if (s->heir) {
        s->model.selected = ROT_SHELF_NO_ROW;
    }
}

/* A capture may be running where a movement would pass. Then everything is in its place at once. */
static void move(shelf *s) {
    rot_shelf_moves *v = &s->moves;
    s->model.moves = v;
    s->model.still = !s->cfg.motion;
    if (!s->pile.drawn) {
        v->last = 0;
    }
    rot_shelf_move(v, &s->layout, &s->model, s->model.now);
    if (s->pile.target.surface && rot_shelf_passes(&s->bus, &s->pile, &s->layout)) {
        s->model.still = true;
        rot_shelf_move(v, &s->layout, &s->model, s->model.now);
    }
}

static bool arrange(shelf *s) {
    ush_layer_output_info output = {0};
    if (!choose_output(s, &output)) {
        return false;
    }
    rot_shelf_view *v = &s->pile;
    s->layer.skin = s->model.skin = rot_skin_find(s->cfg.shelf_skin);
    bool moved =
        v->target.surface && (!same_output(&v->output, &output) || ush_layer_surface_is_closed(v->target.surface));
    if (moved || (v->target.surface && v->skin != s->layer.skin)) {
        if (moved && !ush_layer_surface_is_closed(v->target.surface)) {
            rot_shelf_clear(&s->layer, &v, 1, &s->bus);
        }
        s->model.expanded &= same_output(&v->output, &output);
        rot_ground_reset(&s->ground);
        s->settings.open &= same_output(&v->output, &output);
        s->settings.carried = false;
        rot_shelf_images_forget(&s->images);
        if (moved) {
            rot_shelf_view_close(v);
        } else if (!rot_shelf_view_dress(&s->layer, v)) {
            return false;
        }
        s->dirty = true;
    }
    if (!s->dirty && v->target.surface) {
        return true;
    }
    bool turned = strcmp(s->hung, s->cfg.shelf_place) != 0;
    memcpy(s->hung, s->cfg.shelf_place, sizeof s->hung);
    if (!s->model.expanded || !s->layer.skin->samples || turned) {
        rot_ground_reset(&s->ground);
    }
    s->model.sampling = s->layer.skin->samples && !s->ground.answered;
    s->model.colour_rgba = s->cfg.shelf_colour_rgba;
    s->model.motion = &s->motion;
    s->model.now = rot_shelf_now();
    s->model.text_reporting = s->text.notice.state >= ROT_TEXT_BUSY;
    s->model.pressed = s->pressed;
    s->model.departure = !s->cfg.shelf_hint ? 1 : s->cfg.motion || s->hint.departure <= 0 ? s->hint.departure : 1;
    s->model.reading = s->text.notice.state == ROT_TEXT_BUSY && *s->text.reading ? s->text.reading : NULL;
    s->model.reading_since = s->text.since;
    s->model.result = &s->result;
    s->model.text = rot_shelf_text_label(&s->text);
    s->model.size = s->cfg.shelf_size;
    s->model.shown = &s->cfg;
    s->model.programs = s->settings.programs = s->programs;
    s->model.settings = s->settings.open ? &s->settings : NULL;
    s->model.carried = s->settings.carried || s->moves.trailing || s->moves.turning ? &s->settings : NULL;
    s->model.desk_x = output.logical_x;
    s->model.desk_y = output.logical_y;
    s->model.alone = s->settings.alone = s->alone;
    s->settings.reader = s->text.notice;
    s->settings.readers = s->text.readers;
    s->settings.reader_count = s->text.reader_count;
    int w = 0, h = 0, left = 0, top = 0;
    for (int pass = s->aim && v->target.surface ? 0 : 1; pass < 2; pass++) {
        s->model.hover = s->hover;
        s->model.terms = rot_shelf_text_terms(&s->text.notice, s->hover);
        rot_shelf_arrange(&s->layout, &s->model, (int)output.logical_w, (int)output.logical_h, s->cfg.shelf_place);
        w = s->layout.surface_width;
        h = s->layout.surface_height;
        left = s->layout.screen_x;
        top = s->layout.screen_y;
        if (!pass) {
            aim(s, left, top);
        }
    }
    s->aim = s->heir = false;
    s->model.selected = s->layout.selected;
    s->model.first = s->layout.first;
    s->model.standing = s->layout.rows && !s->settings.open ? s->layout.height : 0;
    rot_shelf_box placed = {.x = left, .y = top, .w = w, .h = h};
    if (!v->target.surface || memcmp(&placed, &s->placed, sizeof placed)) {
        s->placed = placed;
        s->gliding = rot_shelf_now() + ROT_GLIDE_MS;
    }
    if (!v->target.surface) {
        move(s);
        ush_layer_rect bounds = {.x = left, .y = top, .width = w, .height = h};
        return rot_shelf_view_open(&s->layer, v, &output, bounds, "rotulus-shelf");
    }
    v->left = left;
    v->top = top;
    move(s);
    return ush_layer_surface_request_geometry(v->target.surface, left, top, (uint32_t)w, (uint32_t)h) == USH_OK;
}

static void drag_event(void *data, ush_layer_drag_event event) {
    shelf *s = data;
    if (event == USH_LAYER_DRAG_FINISHED || event == USH_LAYER_DRAG_CANCELLED) {
        s->dragging = false;
        s->collapse = rot_shelf_now() + 250;
    }
}

static void reload(shelf *s) {
    rot_config file;
    if (rot_config_load(s->config_path, &file, NULL, 0) == ROT_OK) {
        rot_settings_reload(&s->settings, &s->cfg, &file);
    }
    s->dirty = true;
}

static bool is_reading(const shelf *s) {
    return s->text.notice.state == ROT_TEXT_BUSY || *s->text.pending || s->text.install;
}

/* What the text button was asked for goes on, and shows again when the card is opened meanwhile. */
static void leave(shelf *s) {
    s->done = !is_reading(s) && !s->model.stop;
    s->alone = s->unseen = !s->done;
    s->settings.open = s->settings.carried = s->text.survey = s->model.expanded = false;
    s->lifted = false;
    rot_shelf_stages_close(&s->stages);
    s->model.selected = ROT_SHELF_NO_ROW;
    s->collapse = 0;
    s->moves = (rot_shelf_moves){0};
    s->dirty = true;
}

static void close_settings(shelf *s) {
    s->settings.open = s->text.survey = false;
    if (!s->cfg.text_ask_download) {
        rot_shelf_text_reset(&s->text); /* Only the card offers an installation then. */
    }
    s->aim = true;
    if (s->alone) {
        leave(s);
    }
}

static void collapse(shelf *s) {
    s->model.expanded = false;
    s->model.selected = ROT_SHELF_NO_ROW;
    s->model.first = 0;
    rot_shelf_images_rest(&s->images);
    if (s->text.fd < 0 && !*s->text.pending) {
        s->text.notice = (rot_shelf_text_notice){0};
    }
    s->release = rot_shelf_now() + ROT_WARM_MS;
}

/* What goes away does so once it cannot be seen. */
static bool faded(const shelf *s, float value) {
    return value <= 0 || !s->cfg.motion || !s->pile.drawn;
}

static void settle(shelf *s) {
    rot_shelf_moves *v = &s->moves;
    if (v->folding && faded(s, v->open)) {
        v->folding = false;
        collapse(s);
        s->dirty = true;
    }
    if (v->closing && faded(s, v->panel)) {
        v->closing = false;
        close_settings(s);
        s->dirty = true;
    }
    if (v->leaving && faded(s, v->whole)) {
        leave(s);
    }
}

static void toggle_settings(shelf *s) {
    s->dirty = true;
    if (s->settings.open) {
        s->moves.closing = !s->moves.closing;
        return;
    }
    reload(s);
    find_programs(s);
    s->text.survey = true;
    rot_shelf_text_reset(&s->text);
    rot_settings_open(&s->settings, &s->cfg);
}

/* A scroll folds the pile into a label that ends it. */
static void follow_scroll(shelf *s) {
    if (s->scroll_fd >= 0) {
        /* Once the capture has connected, the connection tells of its end. */
        rot_shelf_run run = s->bus.existing;
        s->bus.existing = (rot_shelf_run){0};
        if (rot_shelf_running(&s->bus).on) {
            close(s->scroll_fd);
            s->scroll_fd = -1;
        } else {
            s->bus.existing = run;
        }
    }
    rot_shelf_run run = rot_shelf_running(&s->bus);
    rot_shelf_button_follow(&s->button, run, s->cfg.overlay_color_rgba);
    if (run.on == (s->model.stop != NULL)) {
        return;
    }
    s->model.stopping = false;
    s->model.stop = run.on ? "Stop scroll" : NULL;
    s->dirty = true;
    if (run.on) {
        s->awaited = 0;
        s->pressed = s->hover = ROT_SHELF_NONE;
        s->moves.folding = false;
        s->collapse = 0;
        if (s->model.expanded && !s->settings.open) {
            collapse(s);
            s->moves.next = rot_shelf_now(); /* The open pile may have to clear the region, and the folded one not. */
        }
    } else if (s->unseen) {
        s->awaited = rot_shelf_now() + 1500;
    }
}

static void stop_scroll(shelf *s) {
    if (s->model.stopping ||
        !(rot_shelf_end_scroll(&s->bus) || (s->scroll_fd >= 0 && !pidfd_send_signal(s->scroll_fd, SIGUSR1, NULL, 0)))) {
        return;
    }
    s->model.stopping = true;
    s->model.stop = "Saving";
    s->button.role = ROT_BUTTON_SAVING;
    s->button.changed = s->dirty = true;
}

static void start_program(shelf *s, rot_shelf_action action, const rot_item *item) {
    json_t *shown[ROT_ACTIONS_SHOWN];
    size_t which = (size_t)(action - ROT_SHELF_PROGRAM);
    if (s->program || which >= rot_actions_shown(s->programs, s->cfg.actions_enabled, shown)) {
        return;
    }
    const char *id = json_string_value(json_object_get(shown[which], "id"));
    s->asked = (rot_shelf_result){.action = action};
    memcpy(s->asked.id, item->id, sizeof item->id);
    pid_t pid = vfork(); /* a fork would copy the page tables of all the pictures and fonts */
    if (pid == 0) {
        execl("/proc/self/exe", "rotulus", "actions", "run", id, item->id, s->config_path ? "--config" : NULL,
              s->config_path, (char *)NULL);
        _exit(2);
    }
    s->program_fd = pid > 0 ? pidfd_open(pid, 0) : -1;
    s->program = s->program_fd >= 0 ? pid : 0; /* Without a descriptor nothing would tell of its end. */
    s->refused = pid < 0;
}

static void run_action(shelf *s, rot_shelf_action action, size_t selected) {
    if (action == ROT_SHELF_CLOSE) {
        s->moves.leaving = s->dirty = true;
        return;
    }
    if (action == ROT_SHELF_STOP) {
        stop_scroll(s);
        return;
    }
    if (action == ROT_SHELF_SETTINGS) {
        toggle_settings(s);
        return;
    }
    if (rot_shelf_is_program(action)) {
        if (selected < s->model.count) {
            start_program(s, action, &s->items[selected]);
        }
        return;
    }
    /* The second press of a double click must not reach the picture that has just moved into place. */
    bool again = action == ROT_SHELF_REMOVE && rot_shelf_now() < s->removed + 400;
    if (s->child || again || selected >= s->model.count) {
        return;
    }
    const rot_item *item = &s->items[selected];
    if (action == ROT_SHELF_TEXT && s->text.fd < 0) {
        memcpy(s->text.pending, item->id, sizeof item->id);
        s->dirty = true;
        return;
    }
    const char *op = action == ROT_SHELF_COPY     ? "copy"
                     : action == ROT_SHELF_SAVE   ? "save"
                     : action == ROT_SHELF_REMOVE ? "remove"
                                                  : NULL;
    bool scroll = action == ROT_SHELF_START_SCROLL;
    const char *geometry = rot_item_string(item, "geometry");
    if (!op && !scroll) {
        return;
    }
    s->result = (rot_shelf_result){.action = action};
    memcpy(s->result.id, item->id, sizeof item->id);
    s->dirty = true;
    pid_t pid = vfork(); /* a fork would copy the page tables of all the pictures and fonts */
    if (pid == 0) {
        if (scroll) {
            execl("/proc/self/exe", "rotulus", "scroll", "--geometry", geometry, "--replaces", item->id,
                  s->config_path ? "--config" : NULL, s->config_path, (char *)NULL);
            _exit(2);
        }
        execl("/proc/self/exe", "rotulus", "recent", op, item->id, s->config_path ? "--config" : NULL, s->config_path,
              (char *)NULL);
        _exit(2);
    }
    if (pid > 0) {
        s->child = pid;
        s->child_fd = pidfd_open(pid, 0);
    } else {
        rot_shelf_finish(&s->result, false, rot_shelf_now());
    }
}

/* Hyprland moves a surface to a new place in a glide and counts the pointer from where it is on the way. The surface
 * may just have grown, so the pointer is asked for on the screen itself. */
static void find_pointer(shelf *s) {
    size_t len;
    char *answer = rot_hyprland_ask("cursorpos", &len);
    int x, y;
    if (answer && sscanf(answer, "%d, %d", &x, &y) == 2) {
        s->pointer_x = x - s->pile.output.logical_x;
        s->pointer_y = y - s->pile.output.logical_y;
    }
    free(answer);
}

/* The compositor's own animation would let the pile come in late on the next output. */
static void keep_quiet(bool on) {
    size_t len;
    free(rot_hyprland_ask(on ? "eval rotulus_quiet = rotulus_quiet or hl.layer_rule({match = {namespace = "
                               "'rotulus-shelf'}, no_anim = true}) rotulus_quiet:set_enabled(true)"
                             : "eval if rotulus_quiet then rotulus_quiet:set_enabled(false) end",
                          &len));
}

/* The pile may be carried from here on. */
static void prepare(shelf *s) {
    if (!s->quiet) {
        keep_quiet(true);
    }
    s->quiet = INT64_MAX;
    rot_shelf_stages_open(&s->stages, &s->layer, &s->pile);
}

/* It is not carried any more, or was not at all. */
static void dismiss(shelf *s) {
    rot_shelf_stages_close(&s->stages);
    s->quiet = rot_shelf_now() + 2 * ROT_REST_MS;
}

/* The pile goes to the output under the pointer. */
static void cross_over(shelf *s) {
    ush_layer_output_info from = s->pile.output, to = {0};
    int x = from.logical_x + s->pointer_x, y = from.logical_y + s->pointer_y;
    bool found = false;
    for (size_t i = 0; !found && i < ush_layer_output_count(s->layer.host); i++) {
        found = ush_layer_output_info_at(s->layer.host, i, &to) && x >= to.logical_x && y >= to.logical_y &&
                x < to.logical_x + (int)to.logical_w && y < to.logical_y + (int)to.logical_h;
    }
    if (!found || !strcmp(from.name, to.name)) {
        return;
    }
    if (!rot_shelf_stages_enter(&s->stages, &s->layer, &s->pile, &s->images, &to)) {
        return;
    }
    memcpy(s->stand, to.name, sizeof s->stand);
    s->pointer_x = x - to.logical_x;
    s->pointer_y = y - to.logical_y;
    rot_ground_reset(&s->ground);
    if (s->model.expanded && !s->settings.open) {
        s->moves.folding = false;
        collapse(s);
    }
}

/* The pile follows the pointer until the button is up. */
static void carry(shelf *s, bool pressed) {
    rot_shelf_settings *st = &s->settings;
    find_pointer(s);
    cross_over(s);
    s->behind = false;
    rot_spot spot = rot_shelf_spot(&s->layout, (int)s->pile.output.logical_w, (int)s->pile.output.logical_h,
                                   (float)s->pointer_x + s->grip_x, (float)s->pointer_y + s->grip_y, 14, st->snapped);
    rot_settings_place(&s->cfg, ROT_SET_PLACE, spot);
    if (!pressed) {
        st->carried = false;
        dismiss(s);
        s->pressed = ROT_SHELF_NONE;
        s->rest = rot_shelf_now() + ROT_REST_MS;
        rot_settings_change(st, ROT_SET_PLACE);
        ush_layer_set_cursor_shape(s->layer.host, s->serial, USH_LAYER_CURSOR_GRAB);
    }
    s->dirty = true;
}

/* The left button does this while the settings for the place are open, and the right one always. */
static void pick_up(shelf *s, uint32_t button) {
    rot_shelf_settings *st = &s->settings;
    const rot_shelf_layout *l = &s->layout;
    st->carried = true;
    st->half[0] = (float)l->skin->center * l->size;
    st->half[1] = (float)l->skin->middle * l->size;
    s->grip = button;
    prepare(s);
    s->stages.grabbed = s->pile.target.surface;
    s->lifted = false;
    s->grip_x = (float)(l->screen_x + l->corner_x - s->hold_x) + (l->left ? st->half[0] : -st->half[0]);
    s->grip_y = (float)(l->screen_y + l->corner_y - s->hold_y) + (l->top ? st->half[1] : -st->half[1]);
    if (!st->open) { /* The surface grows to the whole output, and the pile folds on the way. */
        s->adrift = rot_shelf_now() + 100;
        s->moves.folding = s->model.expanded;
        s->model.selected = ROT_SHELF_NO_ROW;
        s->hover = ROT_SHELF_NONE;
    }
    ush_layer_set_cursor_shape(s->layer.host, s->serial, USH_LAYER_CURSOR_GRABBING);
    s->put_down = false;
    s->behind = s->dirty = true;
}

/* True if the card took the event. */
static bool on_card(shelf *s, const ush_layer_pointer_event *ev, int x, int y) {
    rot_shelf_settings *st = &s->settings;
    bool over = st->open && !s->moves.closing && !s->pressed && rot_shelf_inside(s->layout.panel, x, y);
    if (over != s->on_card) {
        s->on_card = over;
        s->dirty = true;
        st->held = over;
        st->hover = (rot_part){0};
        ush_layer_set_cursor_shape(s->layer.host, s->serial, over ? USH_LAYER_CURSOR_POINTER : USH_LAYER_CURSOR_GRAB);
    }
    if (!over && !st->pressed.kind) {
        return false;
    }
    if (ev->kind == USH_LAYER_POINTER_AXIS) {
        rot_settings_wheel(st, ev->axis_value);
        s->dirty = true;
        return true;
    }
    bool button = ev->kind == USH_LAYER_POINTER_BUTTON && ev->button == BTN_LEFT;
    rot_part before = st->hover;
    rot_part_kind kind = rot_settings_pointer(st, &s->cfg, &s->layout,
                                              !button       ? ROT_PANEL_MOVE
                                              : ev->pressed ? ROT_PANEL_PRESS
                                                            : ROT_PANEL_RELEASE,
                                              x, y);
    s->hover = ROT_SHELF_NONE;
    if (memcmp(&before.box, &st->hover.box, sizeof before.box)) {
        s->moves.near = 0;
        s->dirty = true;
    }
    s->dirty |= button || st->pressed.kind;
    if (kind == ROT_PART_BACK) {
        toggle_settings(s);
    } else if (kind == ROT_PART_READER) {
        if (s->text.notice.state == ROT_TEXT_OFFER) {
            s->text.install = true;
        } else {
            rot_shelf_text_reset(&s->text);
        }
    }
    return true;
}

/* What the pointer does on VIEW while the pile is carried. */
static void follow(shelf *s, const rot_shelf_view *view, const ush_layer_pointer_event *ev) {
    bool moved = ev->kind == USH_LAYER_POINTER_ENTER || ev->kind == USH_LAYER_POINTER_MOTION;
    if (moved && rot_shelf_now() >= s->adrift) {
        s->pointer_x = view->output.logical_x + view->left + (int)floor(ev->x) - s->pile.output.logical_x;
        s->pointer_y = view->output.logical_y + view->top + (int)floor(ev->y) - s->pile.output.logical_y;
    }
    s->behind = s->dirty = true;
    /* Another press means that the end of the drag was not heard. */
    if (ev->kind == USH_LAYER_POINTER_LEAVE ||
        (ev->kind == USH_LAYER_POINTER_BUTTON && (ev->pressed || ev->button == s->grip))) {
        s->put_down = true;
    }
}

static void press(shelf *s) {
    s->press_x = s->pointer_x;
    s->press_y = s->pointer_y;
    if (rot_shelf_now() < s->gliding) {
        find_pointer(s);
    }
    s->hold_x = s->pointer_x;
    s->hold_y = s->pointer_y;
    s->pointer_x = s->press_x;
    s->pointer_y = s->press_y;
}

static bool pulled(const shelf *s) {
    return abs(s->pointer_x - s->press_x) >= 5 || abs(s->pointer_y - s->press_y) >= 5;
}

static void pointer(void *data, const ush_layer_pointer_event *ev) {
    shelf *s = data;
    if (s->button.view.drawn && ev->surface == s->button.view.target.surface) {
        if (ev->kind == USH_LAYER_POINTER_ENTER) {
            s->button.over = true;
            ush_layer_set_cursor_shape(s->layer.host, ev->serial, USH_LAYER_CURSOR_POINTER);
        } else if (ev->kind == USH_LAYER_POINTER_LEAVE) {
            s->button.over = false;
        } else if (ev->kind == USH_LAYER_POINTER_BUTTON && ev->button == BTN_LEFT) {
            rot_shelf_box b = rot_button_box(s->button.view.skin);
            if (!ev->pressed && s->button.pressed && rot_shelf_inside(b, (int)floor(ev->x), (int)floor(ev->y))) {
                run_action(s, s->button.role ? ROT_SHELF_STOP : ROT_SHELF_START_SCROLL, 0);
            }
            s->button.pressed = ev->pressed;
        }
        return;
    }
    const rot_shelf_view *held = rot_shelf_stages_held(&s->stages);
    if (held) {
        if (ev->surface == held->target.surface && s->settings.carried) {
            follow(s, held, ev);
        }
        return;
    }
    /* The pointer also leaves a pile that is hidden for a moment. */
    bool seen = s->pile.drawn || ev->kind == USH_LAYER_POINTER_LEAVE;
    if (!seen || ev->surface != s->pile.target.surface || s->dragging || (!s->model.count && !s->alone)) {
        return;
    }
    if (ev->kind == USH_LAYER_POINTER_LEAVE) {
        s->inside = s->lifted = false;
        s->put_down = s->settings.carried;
        s->collapse = s->settings.open || s->model.stop ? 0 : rot_shelf_now() + ROT_LINGER_MS;
        if (s->settings.open) {
            rot_settings_leave(&s->settings);
        }
        s->on_card = false;
        s->hover = ROT_SHELF_NONE;
        s->pressed = ROT_SHELF_NONE;
        s->dirty = true;
        return;
    }
    if (s->moves.leaving) {
        return;
    }
    s->collapse = 0;
    bool moved = ev->kind == USH_LAYER_POINTER_ENTER || ev->kind == USH_LAYER_POINTER_MOTION;
    bool released = ev->kind == USH_LAYER_POINTER_BUTTON && !ev->pressed;
    if (s->settings.carried) {
        follow(s, &s->pile, ev);
        return;
    }
    if (s->lifted && released && ev->button == BTN_RIGHT) {
        /* A busy compositor leaves out the movement of a quick pull. */
        find_pointer(s);
        s->lifted = false;
        if (abs(s->pointer_x - s->hold_x) >= 5 || abs(s->pointer_y - s->hold_y) >= 5) {
            pick_up(s, BTN_RIGHT);
            s->put_down = true;
        }
        return;
    }
    if (s->moves.folding && rot_shelf_now() >= s->rest) {
        s->moves.folding = false;
        s->dirty = true;
    }
    if (ev->kind == USH_LAYER_POINTER_ENTER) {
        s->serial = ev->serial;
        s->on_card = false;
        s->inside = true;
        ush_layer_set_cursor_shape(s->layer.host, ev->serial,
                                   s->model.stop ? USH_LAYER_CURSOR_POINTER : USH_LAYER_CURSOR_GRAB);
    }
    /* After a scroll the pointer may still rest on the pile, which opens as soon as it moves. */
    if (!s->model.expanded && !s->model.stop && s->inside && rot_shelf_now() >= s->rest) {
        ush_layer_set_cursor_shape(s->layer.host, s->serial, USH_LAYER_CURSOR_GRAB);
        s->aim = true;
        s->model.expanded = true;
        s->dirty = true;
    }
    /* A button carries the last motion coordinates, even if expansion moved the surface. */
    if (moved) {
        s->pointer_x = s->pile.left + (int)floor(ev->x);
        s->pointer_y = s->pile.top + (int)floor(ev->y);
    }
    int x = s->pointer_x - s->pile.left, y = s->pointer_y - s->pile.top;
    if (on_card(s, ev, x, y)) {
        return;
    }
    size_t idx = s->layout.selected;
    rot_shelf_action hit = rot_shelf_hit(&s->layout, x, y, &idx);
    if (s->settings.open && hit == ROT_SHELF_CARD) {
        hit = ROT_SHELF_NONE;
        idx = ROT_SHELF_NO_ROW;
    }
    if (ev->kind == USH_LAYER_POINTER_AXIS) {
        if (ev->axis_value > 0 && s->model.first + s->layout.rows < s->model.count) {
            s->model.first++;
        } else if (ev->axis_value < 0 && s->model.first) {
            s->model.first--;
        }
        s->aim = true;
        s->dirty = true;
        return;
    }
    if (ev->kind == USH_LAYER_POINTER_BUTTON && ev->button == BTN_RIGHT && ev->pressed && !s->pressed) {
        s->lifted = !s->alone && !s->model.stop;
        press(s);
        if (s->lifted) {
            prepare(s);
        }
    }
    if (s->lifted) {
        if (pulled(s)) {
            pick_up(s, BTN_RIGHT);
        }
        return;
    }
    if (ev->kind == USH_LAYER_POINTER_BUTTON && ev->button == BTN_LEFT) {
        s->dirty = true;
        if (ev->pressed) {
            s->model.selected = idx;
            s->pressed = hit;
            press(s);
        } else {
            if (hit == s->pressed) {
                run_action(s, hit, s->layout.selected);
            }
            s->pressed = ROT_SHELF_NONE;
        }
    }
    if (s->pressed == ROT_SHELF_PILE || s->pressed == ROT_SHELF_CARD) {
        if (ev->kind == USH_LAYER_POINTER_MOTION && pulled(s)) {
            bool all = s->pressed == ROT_SHELF_PILE;
            if (s->settings.open && s->settings.tab == ROT_TAB_PLACE && all) {
                pick_up(s, BTN_LEFT);
                return;
            }
            uint32_t scale = ush_layer_surface_scale_num(ev->surface);
            s->dragging =
                rot_shelf_drag(s->layer.host, scale, &s->images, &s->cfg, all ? s->items : &s->items[s->model.selected],
                               all ? s->model.count : 1, drag_event, s);
            s->pressed = ROT_SHELF_NONE;
        }
        return;
    }
    if (s->hover != hit || s->model.selected != idx) {
        s->hover = hit;
        s->model.selected = idx;
        s->dirty = true;
    }
}

static bool button_ready(shelf *s) {
    rot_shelf_button *b = &s->button;
    rot_shelf_view *v = &b->view;
    if (s->layer.skin->samples && !v->drawn && !b->ground.opened) {
        rot_shelf_box box = rot_button_box(v->skin);
        ush_layer_rect screen = {.x = v->left + box.x, .y = v->top + box.y, .width = box.w, .height = box.h};
        b->ground.opened = true;
        rot_ground_sample(&b->ground, v->host, v->output.name, screen, box, &rot_button_alone);
    }
    if (rot_ground_pending(&b->ground)) {
        return false;
    }
    if (b->colour || !s->layer.skin->dyed) {
        return true;
    }
    uint32_t rgb = s->cfg.shelf_colour_rgba >> 8;
    if (!s->cfg.shelf_colour_rgba) {
        const rot_shelf_images *images = &s->images;
        for (size_t i = 0; i < sizeof images->slots / sizeof *images->slots; i++) {
            if (!strcmp(images->slots[i].id, b->id)) {
                rgb = images->slots[i].colour;
                break;
            }
        }
        /* Decoding the thumbnail usually takes less than 100 ms. The colour never changes once shown. */
        if (!rgb && rot_shelf_now() < b->expires - 4800) {
            b->colour_due = b->expires - 4800;
            return false;
        }
        rgb = rgb ? rgb : ROT_SLATE;
    }
    b->colour_due = 0;
    b->colour = rgb << 8 | 255;
    b->view.drawn = false;
    return true;
}

/* Hyprland lets go of the pile when another surface is cleared in the drag. A button whose time is over has faded, and
 * only a capture cannot wait for the rest. */
static bool waits(const shelf *s) {
    const rot_shelf_view *v = &s->button.view;
    rot_rect area = {.x = v->output.logical_x + v->left,
                     .y = v->output.logical_y + v->top,
                     .width = (uint32_t)rot_button_alone.width,
                     .height = (uint32_t)rot_button_alone.height};
    return s->settings.carried && v->drawn && !s->button.expires && !rot_shelf_covered(&s->bus, area);
}

static bool render(shelf *s) {
    rot_shelf_view *v = &s->pile;
    /* A drag can outlive the last picture. */
    bool covered =
        s->unseen || (!s->model.count && !s->alone) || (v->drawn && rot_shelf_overlap(&s->bus, v, &s->layout));
    s->early = v->drawn && !covered && s->dirty && rot_shelf_wait(v);
    if (!covered && !s->early && !arrange(s)) {
        return false;
    }
    covered = covered || rot_shelf_overlap(&s->bus, v, &s->layout);
    if (!covered && !s->early && (s->dirty || rot_shelf_stale(v))) {
        if (s->layout.rows && s->layer.skin->samples) {
            rot_ground_follow(&s->ground, v->host, v->output.name, v->left, v->top, &s->layout, s->model.count);
            s->dirty = true;
            if (s->model.sampling && s->ground.answered && !arrange(s)) {
                return false;
            }
        }
        s->dirty = false;
        if (!rot_shelf_draw(v, &s->layout, &s->model, &s->images, s->hover, &s->ground)) {
            return false;
        }
        rot_ground_cover(&s->ground, &s->layout);
        if (s->layout.rows && s->layer.skin->samples) {
            rot_ground_follow(&s->ground, v->host, v->output.name, v->left, v->top, &s->layout, s->model.count);
        }
    }
    bool button = rot_shelf_button_show(&s->button, &s->layer, &s->bus, s->cfg.scroll_button);
    /* The button is there for a few seconds or to end a scroll, so it lies over the pile where the two meet. */
    if (button && !covered && !s->settings.carried && s->button.view.order < v->order &&
        rot_shelf_obstructs(v, &s->layout, &s->button.view)) {
        rot_shelf_view_close(&s->button.view);
        button = rot_shelf_button_show(&s->button, &s->layer, &s->bus, s->cfg.scroll_button);
    }
    if (!button) {
        s->button.colour_due = 0;
    } else {
        button = button_ready(s);
    }
    rot_shelf_view *clear[2] = {0};
    size_t n = 0;
    if (covered) {
        clear[n++] = v;
    }
    if (!button && s->button.view.target.surface && !waits(s)) {
        clear[n++] = &s->button.view;
    }
    bool ok = rot_shelf_clear(&s->layer, clear, n, &s->bus);
    if (covered) {
        s->moves.whole = 0;
        if (s->layout.travel.w) { /* It may be clear of the capture once it is in its place. */
            s->layout.travel = (rot_shelf_box){0};
            s->moves.next = rot_shelf_now();
        }
    }
    if (s->unseen) {
        rot_shelf_view_close(v);
    }
    if (button) {
        rot_shelf_button_move(&s->button, !s->cfg.motion, rot_shelf_now());
        if (!rot_shelf_button_draw(&s->button)) {
            return false;
        }
    }
    rot_shelf_reply(&s->bus, ok);
    return true;
}

static int deadline(int timeout, int64_t remaining) {
    int ms = remaining < 0 ? 0 : remaining > INT_MAX ? INT_MAX : (int)remaining;
    return timeout < 0 || ms < timeout ? ms : timeout;
}

static int timeout_ms(const shelf *s) {
    int ms = -1;
    if (s->early) {
        ms = rot_shelf_wait(&s->pile);
    } else if (s->motion.next || s->hint.next) {
        int64_t next =
            s->motion.next && (!s->hint.next || s->motion.next < s->hint.next) ? s->motion.next : s->hint.next;
        ms = deadline(ms, next - rot_shelf_now());
    }
    if (!s->early && s->moves.next) {
        ms = deadline(ms, s->moves.next - rot_shelf_now());
    }
    if (s->button.view.drawn && s->button.next) {
        ms = deadline(ms, s->button.next - rot_shelf_now());
    }
    if (s->button.colour_due) {
        ms = deadline(ms, s->button.colour_due - rot_shelf_now());
    }
    if (s->ground.capture) {
        ms = deadline(ms, ush_layer_capture_timeout_ms(s->ground.capture, 0));
    }
    if (s->button.ground.capture) {
        ms = deadline(ms, ush_layer_capture_timeout_ms(s->button.ground.capture, 0));
    }
    if (s->button.expires) {
        ms = deadline(ms, s->button.expires - rot_shelf_now());
    }
    if (s->result.expires) {
        ms = deadline(ms, s->result.expires - rot_shelf_now());
    }
    if (s->collapse) {
        ms = deadline(ms, s->collapse - rot_shelf_now());
    }
    if (s->quiet && !s->model.carried) {
        ms = deadline(ms, s->quiet - rot_shelf_now());
    }
    if (s->awaited) {
        ms = deadline(ms, s->awaited - rot_shelf_now());
    }
    if (s->release) {
        ms = deadline(ms, s->release - rot_shelf_now());
    }
    if (s->stages.due) {
        ms = 0;
    }
    if (s->bus.refresh) {
        ms = s->early ? ms : 0;
    } else if (s->model.count) {
        ms = deadline(ms, s->expiry - rot_session_now_ms());
    }
    return ms;
}

static bool ended_well(pid_t child) {
    int code;
    pid_t pid;
    do {
        pid = waitpid(child, &code, 0);
    } while (pid < 0 && errno == EINTR);
    return pid > 0 && WIFEXITED(code) && WEXITSTATUS(code) == 0;
}

static bool wait_events(shelf *s) {
    ush_layer *host = s->layer.host;
    ush_status status = ush_layer_prepare_read(host);
    if (status == USH_ERR_BUSY) {
        return ush_layer_dispatch(host) == USH_OK;
    }
    if (status != USH_OK) {
        return false;
    }
    status = ush_layer_flush(host);
    enum { DISPLAY, DRAG, IMAGE, CHILD, PROGRAM, EXISTING, TEXT, SAVE, FOLDER, BUS };
    struct pollfd fds[BUS + 1 + ROT_SHELF_CLIENTS] = {
        [DISPLAY] = {.fd = ush_layer_display_fd(host), .events = POLLIN | (status == USH_ERR_BUSY ? POLLOUT : 0)},
        [DRAG] = {.fd = ush_layer_drag_fd(host), .events = POLLIN},
        [TEXT] = {.fd = s->text.fd, .events = POLLIN},
        [IMAGE] = {.fd = s->images.ready, .events = POLLIN},
        [EXISTING] = {.fd = s->scroll_fd, .events = POLLIN},
        [CHILD] = {.fd = s->child_fd, .events = POLLIN},
        [PROGRAM] = {.fd = s->program_fd, .events = POLLIN},
        [SAVE] = {.fd = s->settings.child_fd, .events = POLLIN},
        [FOLDER] = {.fd = s->settings.chooser_fd, .events = POLLIN},
    };
    rot_shelf_prepare(&s->bus, fds + BUS);
    int n = status == USH_ERR_IO ? -1 : poll(fds, sizeof fds / sizeof *fds, timeout_ms(s));
    if (n < 0 || fds[DISPLAY].revents & (POLLHUP | POLLERR | POLLNVAL)) {
        bool retry = n < 0 && status != USH_ERR_IO && errno == EINTR;
        ush_layer_cancel_read(host);
        return retry;
    }
    if (fds[DISPLAY].revents & POLLIN) {
        if (ush_layer_read_events(host) != USH_OK) {
            return false;
        }
    } else {
        ush_layer_cancel_read(host);
    }
    if (fds[TEXT].revents) {
        rot_shelf_text_receive(&s->text);
        if (s->text.fd < 0 && s->text.survey && s->text.asked) {
            s->text.asked = false;
            s->text.notice.state = s->text.notice.state == ROT_TEXT_FAILED ? ROT_TEXT_FAILED : ROT_TEXT_UNKNOWN;
        }
        s->aim = s->model.expanded;
        s->dirty = true;
    }
    if (fds[SAVE].revents) {
        rot_settings_saved(&s->settings, &s->cfg, s->config_path);
        s->dirty = true;
    }
    if (fds[FOLDER].revents) {
        rot_settings_chosen(&s->settings, &s->cfg);
        s->dirty = true;
    }
    if (fds[IMAGE].revents) {
        rot_shelf_images_finish(&s->images);
        s->dirty = true;
    }
    if (fds[EXISTING].revents) {
        close(s->scroll_fd);
        s->scroll_fd = -1;
        s->bus.existing = (rot_shelf_run){0};
        s->bus.refresh = true;
    }
    if (fds[CHILD].revents) {
        bool done = ended_well(s->child);
        if (done && s->result.action == ROT_SHELF_REMOVE) {
            s->removed = rot_shelf_now();
        }
        rot_shelf_finish(&s->result, done, rot_shelf_now());
        s->dirty = true;
        close(s->child_fd);
        s->child_fd = -1;
        s->child = 0;
    }
    if (fds[PROGRAM].revents) {
        s->refused = !ended_well(s->program);
        close(s->program_fd);
        s->program_fd = -1;
        s->program = 0;
    }
    rot_shelf_dispatch(&s->bus, fds + BUS);
    return ush_layer_dispatch(host) == USH_OK;
}

static void toggle(shelf *s) {
    if (s->bus.hidden || s->alone || s->moves.leaving) {
        s->bus.hidden = false;
        s->bus.pile = s->bus.refresh = true;
    } else {
        run_action(s, ROT_SHELF_CLOSE, 0);
    }
}

/* The rows on the screen name pictures by their place, so the pictures change only when the rows can follow. */
static bool follow_store(shelf *s) {
    s->bus.refresh |= s->model.count && rot_session_now_ms() >= s->expiry;
    if (!s->bus.refresh) {
        return true;
    }
    if (s->layout.rows && s->pile.drawn && rot_shelf_wait(&s->pile)) {
        s->dirty = true;
        return true;
    }
    return refresh(s);
}

static int loop(shelf *s) {
    ush_layer_set_pointer_callback(s->layer.host, pointer, s);
    while (!s->done) {
        bool used = rot_shelf_used(&s->pile);
        ush_layer_geometry shown;
        if (used && s->settings.carried && ush_layer_surface_applied_geometry(s->pile.target.surface, &shown) &&
            shown.width == s->pile.output.logical_w) {
            s->adrift = 0;
        }
        if (s->motion.next && (used || rot_shelf_now() >= s->motion.next)) {
            s->motion.next = 0;
            s->dirty = true;
        }
        if (s->moves.next && ((used && !s->moves.paced) || rot_shelf_now() >= s->moves.next)) {
            s->moves.next = 0;
            s->dirty = true;
        }
        s->dirty |= rot_ground_finish(&s->ground);
        rot_ground_finish(&s->button.ground);
        if (s->refused && !s->child) {
            s->refused = false;
            s->result = s->asked;
            rot_shelf_finish(&s->result, false, rot_shelf_now());
            s->dirty = true;
        }
        if (s->result.expires && rot_shelf_now() >= s->result.expires) {
            s->result = (rot_shelf_result){0};
            s->dirty = true;
        }
        if (s->collapse && rot_shelf_now() >= s->collapse) {
            s->collapse = 0;
            s->moves.folding = s->model.expanded;
            s->dirty = true;
        }
        if (s->bus.toggle) {
            s->bus.toggle = false;
            toggle(s);
        }
        settle(s);
        if (s->done) {
            break;
        }
        if (s->release && rot_shelf_now() >= s->release) {
            s->release = 0;
            if (!s->model.expanded) {
                ush_layer_cpu_target_resize(s->pile.target.cpu, 0);
                malloc_trim(0);
            }
        }
        if (s->model.carried && !s->settings.carried && !s->moves.trailing && !s->moves.turning) { /* All are there. */
            s->model.carried = NULL;
            s->dirty = true;
        }
        if (s->quiet == INT64_MAX && !s->lifted && !s->settings.carried) {
            dismiss(s);
        }
        if (s->quiet && !s->model.carried && rot_shelf_now() >= s->quiet) {
            s->quiet = 0;
            keep_quiet(false);
        }
        if (s->settings.carried && (s->put_down || (s->behind && !rot_shelf_wait(&s->pile)))) {
            carry(s, !s->put_down);
        }
        if (!follow_store(s)) {
            return 2;
        }
        follow_scroll(s);
        bool over =
            s->hover == ROT_SHELF_PILE && rot_shelf_inside(rot_shelf_outer(&s->layout, s->layout.hint),
                                                           s->pointer_x - s->pile.left, s->pointer_y - s->pile.top);
        float departure = s->hint.departure;
        rot_shelf_tick(&s->hint, s->model.expanded && s->cfg.shelf_hint, over || s->dragging, rot_shelf_now());
        s->dirty |= departure != s->hint.departure;
        if (s->settings.ask_readers) {
            s->settings.ask_readers = false;
            rot_shelf_text_reset(&s->text);
        }
        if (s->images.ready < 0 && (s->model.expanded || *s->text.pending || s->text.install)) {
            rot_shelf_text_start(&s->text, &s->cfg);
        }
        if (s->bus.configure) {
            s->bus.configure = s->unseen = false;
            s->collapse = 0;
            s->moves.folding = s->moves.closing = s->moves.leaving = false;
            s->model.expanded = true;
            if (s->settings.open) {
                reload(s);
            } else {
                toggle_settings(s);
            }
        }
        s->awaited = rot_shelf_now() < s->awaited ? s->awaited : 0;
        bool kept = s->model.stop || s->awaited;
        bool idle = !kept && (s->unseen ? !is_reading(s) : !s->model.count && !s->alone);
        if (idle && !ush_layer_drag_pending(s->layer.host)) {
            break;
        }
        if (!render(s)) {
            return 2;
        }
        rot_shelf_stages_step(&s->stages, &s->layer, &s->model, &s->images, &s->ground);
        if (s->shown_fd >= 0 && s->pile.drawn) {
            (void)!write(s->shown_fd, "", 1);
            close(s->shown_fd);
            s->shown_fd = -1;
        }
        rot_settings_save(&s->settings, &s->cfg, s->config_path);
        if (!wait_events(s)) {
            return 2;
        }
    }
    return 0;
}

typedef enum purpose {
    FOR_PILE,
    FOR_CARD, /* The settings card opens alone, and a byte at SHOWN_FD says that it can be seen. */
    FOR_SCROLL, /* Only the button that ends a scroll. A byte there says that the scroll can connect. */
} purpose;

static int serve(const rot_cli_opts *opts, const rot_config *cfg, const char *id, rot_image preview, purpose what,
                 int shown_fd) {
    bool alone = what == FOR_CARD;
    shelf s = {.cfg = *cfg,
               .config_path = opts->config_path,
               .child_fd = -1,
               .scroll_fd = -1,
               .program_fd = -1,
               .shown_fd = alone ? shown_fd : -1,
               .alone = what != FOR_PILE,
               .unseen = what == FOR_SCROLL,
               .awaited = what == FOR_SCROLL ? rot_shelf_now() + 5000 : 0,
               .text.fd = -1,
               .settings = {.saved = *cfg, .child_fd = -1, .chooser_fd = -1},
               .model.selected = ROT_SHELF_NO_ROW};
    if (!rot_shelf_listen(&s.bus)) {
        if (what == FOR_SCROLL) {
            return 0;
        }
        bool told = id      ? rot_shelf_announce(id, preview)
                    : alone ? rot_shelf_notify(ROT_SHELF_CONFIGURE)
                            : rot_shelf_notify(ROT_SHELF_SHOW);
        return told ? 0 : 2;
    }
    if (what == FOR_SCROLL) {
        (void)!write(shown_fd, "", 1);
        close(shown_fd);
    }
    s.bus.configure = alone;
    /* A scroll can predate this listener, so its process is the only live end of that capture. */
    rot_session_info info = {0};
    if (what != FOR_SCROLL && rot_session_read_at(NULL, &info) == ROT_SESSION_OK &&
        (s.scroll_fd = pidfd_open(info.pid, 0)) >= 0) {
        rot_shelf_run *run = &s.bus.existing;
        run->on = true;
        run->beneath = !strcmp(info.layers, "excluded");
        if (!info.has_geometry || !rot_cli_parse_geometry(info.geometry, &run->region)) {
            run->region = (rot_rect){.x = INT_MIN, .y = INT_MIN, .width = UINT32_MAX, .height = UINT32_MAX};
        }
    }
    s.bus.snip = id != NULL;
    rot_shelf_images_init(&s.images);
    if (id && preview.rgba) {
        rot_shelf_images_add(&s.images, id, preview);
    }
    bool open = rot_shelf_layer_open(&s.layer);
    if (open && alone && ush_layer_output_count(s.layer.host) > 1) {
        s.layer.skin = rot_skin_find(cfg->shelf_skin);
        rot_shelf_layer_focus(&s.layer, s.place, sizeof s.place);
    }
    int rc = open ? loop(&s) : 2;
    if (s.button.view.drawn && !ush_layer_surface_is_closed(s.button.view.target.surface)) {
        s.button.view.drawn = false;
        s.button.view.target.captured = true;
        rot_layer_clear_presented(s.layer.host, s.layer.presentation, &s.button.view.target, 1, -1);
    }
    rot_shelf_view_close(&s.button.view);
    if (s.pile.drawn && !ush_layer_surface_is_closed(s.pile.target.surface)) {
        s.pile.drawn = false;
        s.pile.target.captured = true;
        rot_layer_clear_presented(s.layer.host, s.layer.presentation, &s.pile.target, 1, -1);
    }
    rot_ground_reset(&s.ground);
    rot_ground_reset(&s.button.ground);
    rot_shelf_text_close(&s.text);
    rot_shelf_disconnect(&s.bus);
    rot_shelf_release(s.child_fd);
    rot_shelf_release(s.program_fd);
    json_decref(s.programs);
    rot_shelf_release(s.scroll_fd);
    rot_shelf_images_close(&s.images);
    free_items(&s);
    rot_shelf_view_close(&s.pile);
    rot_shelf_stages_close(&s.stages);
    if (s.quiet) {
        keep_quiet(false);
    }
    rot_shelf_layer_close(&s.layer);
    rot_settings_close(&s.settings, &s.cfg, s.config_path);
    return rc;
}

static void detach(void) {
    setsid();
    int fd = open("/dev/null", O_RDWR);
    if (fd < 0 || dup2(fd, STDIN_FILENO) < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) {
        _exit(2);
    }
}

void rot_shelf_publish(const rot_cli_opts *opts, const rot_config *cfg, const char *id, rot_image preview) {
    if (rot_shelf_announce(id, preview) || fork() != 0) {
        return;
    }
    detach();
    close_range(3, UINT_MAX, 0);
    _exit(serve(opts, cfg, id, preview, FOR_PILE, -1));
}

/* Starts a process of the shelf that writes a byte to its descriptor. True once that has come. */
static bool start_shelf(const rot_cli_opts *opts, const rot_config *cfg, purpose what, pid_t *child) {
    int fds[2];
    pid_t pid = pipe2(fds, O_CLOEXEC) ? -1 : fork();
    if (pid == 0) {
        rot_sig_close(); /* The capture that waits has its own signals. */
        detach();
        if (dup3(fds[1], 3, O_CLOEXEC) < 0 && fds[1] != 3) {
            _exit(2);
        }
        close_range(4, UINT_MAX, 0);
        _exit(serve(opts, cfg, NULL, (rot_image){0}, what, 3));
    }
    *child = pid;
    if (pid < 0) {
        return false;
    }
    close(fds[1]);
    char byte;
    ssize_t n;
    while ((n = read(fds[0], &byte, 1)) < 0 && errno == EINTR) {
    }
    close(fds[0]);
    return n == 1;
}

void rot_shelf_attend(const rot_cli_opts *opts, const rot_config *cfg) {
    pid_t child;
    if (!rot_shelf_listening()) {
        start_shelf(opts, cfg, FOR_SCROLL, &child);
    }
}

int rot_cmd_settings(const rot_cli_opts *opts, const rot_config *cfg) {
    if (rot_shelf_notify(ROT_SHELF_CONFIGURE)) {
        return 0;
    }
    pid_t pid;
    int code = 0;
    /* Without a byte it has ended, perhaps because a pile that started meanwhile shows the card. */
    bool shown = start_shelf(opts, cfg, FOR_CARD, &pid) ||
                 (pid > 0 && waitpid(pid, &code, 0) == pid && WIFEXITED(code) && !WEXITSTATUS(code));
    if (!shown) {
        fprintf(stderr, "rotulus: cannot show the settings (see rotulus doctor)\n");
    }
    return shown ? 0 : 2;
}

int rot_cmd_shelf(const rot_cli_opts *opts, const rot_config *cfg) {
    if (opts->hide || opts->show) {
        return rot_shelf_notify(opts->hide ? ROT_SHELF_HIDE : ROT_SHELF_SHOW) ? 0 : 2;
    }
    if (opts->toggle && rot_shelf_notify(ROT_SHELF_TOGGLE)) {
        return 0;
    }
    return serve(opts, cfg, NULL, (rot_image){0}, FOR_PILE, -1);
}
