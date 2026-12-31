#define _GNU_SOURCE
#include "shelf_settings.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/pidfd.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <umber-shell/plat.h>
#include <unistd.h>

#include "shelf_skin.h"

/* A row's choices are the words of the settings file. Looks, colours and folders have no fixed list. */
static const struct {
    const char *key, *error, *words[4];
} table[] = {
    [ROT_SET_SKIN] = {.key = "shelf.skin", .error = "Look not saved. The old one is back."},
    [ROT_SET_COLOUR] = {.key = "shelf.colour", .error = "Colour not saved. The old one is back."},
    [ROT_SET_SIZE] = {.key = "shelf.size",
                      .error = "Size not saved. The old one is back.",
                      .words = {"small", "medium", "large"}},
    [ROT_SET_HINT] = {.key = "shelf.hint",
                      .error = "Drag tip not saved. The old choice is back.",
                      .words = {"true", "false"}},
    [ROT_SET_PLACE] = {.key = "shelf.place", .error = "Place not saved. The old one is back."},
    [ROT_SET_MOTION] = {.key = "interface.motion",
                        .error = "Movement not saved. The old choice is back.",
                        .words = {"true", "false"}},
    [ROT_SET_ACTIONS] = {.key = "actions.enabled", .error = "Button not saved. The old choice is back."},
    [ROT_SET_COPY] = {.key = "capture.copy",
                      .error = "Copying not saved. The old choice is back.",
                      .words = {"auto", "image", "path", "none"}},
    [ROT_SET_LAYERS] = {.key = "capture.layers",
                        .error = "Bars and notices not saved. The old choice is back.",
                        .words = {"include", "exclude"}},
    [ROT_SET_FOLDER] = {.key = "output.directory", .error = "Folder not saved. The old one is back."},
    [ROT_SET_LANGUAGES] = {.key = "text.languages", .error = "Languages not saved. The old ones are back."},
    [ROT_SET_READER] = {.key = "text.provider", .error = "Reader not saved. The old one is back."},
    [ROT_SET_BORDER] = {.key = "overlay.enabled",
                        .error = "Border not saved. The old choice is back.",
                        .words = {"true", "false"}},
    [ROT_SET_BORDER_WIDTH] = {.key = "overlay.width",
                              .error = "Thickness not saved. The old one is back.",
                              .words = {"2", "4", "8"}},
    [ROT_SET_BORDER_COLOUR] = {.key = "overlay.color", .error = "Colour not saved. The old one is back."},
    [ROT_SET_BUTTON] = {.key = "scroll.button", .error = "Place not saved. The old one is back."},
};
static_assert(sizeof table / sizeof *table == ROT_SETTING_COUNT, "one row for each setting");

static const int borders[] = {0xF6C177, 0x9CCFD8, 0x3E8FB0, 0xC4A7E7, 0x8FD694, 0xFFFFFF};

int rot_settings_border(int index) {
    return index >= 0 && (size_t)index < sizeof borders / sizeof *borders ? borders[index] : -1;
}

/* The longest is a list of languages. */
typedef struct setting_text {
    char text[sizeof((rot_config *)0)->text_languages];
} setting_text;

static const struct {
    const char *tag, *name;
} languages[] = {
    {"en", "English"},  {"pt", "Portuguese"}, {"es", "Spanish"}, {"fr", "French"},  {"de", "German"}, {"it", "Italian"},
    {"ja", "Japanese"}, {"zh", "Chinese"},    {"ko", "Korean"},  {"ru", "Russian"}, {"el", "Greek"},  {"ar", "Arabic"},
};

const char *rot_settings_language(int index) {
    return index >= 0 && (size_t)index < sizeof languages / sizeof *languages ? languages[index].name : NULL;
}

const char *rot_settings_language_name(const char *tag) {
    for (size_t i = 0; i < sizeof languages / sizeof *languages; i++) {
        if (!strcasecmp(tag, languages[i].tag)) {
            return languages[i].name;
        }
    }
    return tag;
}

/* Copies the next tag of a list and returns what follows it, or NULL at the end. */
static const char *next_tag(const char *list, char *tag, size_t cap) {
    list += strspn(list, ", \t");
    size_t n = strcspn(list, ", \t");
    snprintf(tag, cap, "%.*s", (int)n, list);
    return n ? list + n : NULL;
}

bool rot_settings_reads(const rot_config *cfg, int index) {
    char tag[64];
    for (const char *list = cfg->text_languages; (list = next_tag(list, tag, sizeof tag));) {
        if (!strcasecmp(tag, languages[index].tag)) {
            return true;
        }
    }
    return false;
}

void rot_settings_other_languages(const rot_config *cfg, char *out, size_t cap) {
    char tag[64];
    size_t used = 0;
    *out = 0;
    for (const char *list = cfg->text_languages; (list = next_tag(list, tag, sizeof tag));) {
        size_t i = 0;
        while (i < sizeof languages / sizeof *languages && strcasecmp(tag, languages[i].tag)) {
            i++;
        }
        if (i == sizeof languages / sizeof *languages && used + strlen(tag) + 3 < cap) {
            used += (size_t)snprintf(out + used, cap - used, "%s%s", used ? ", " : "", tag);
        }
    }
}

/* Tags that the card does not offer stay, and so does the order. */
static setting_text toggle_language(const rot_config *cfg, int index) {
    setting_text out = {.text = ""};
    bool found = false;
    char tag[64];
    size_t used = 0;
    for (const char *list = cfg->text_languages; (list = next_tag(list, tag, sizeof tag));) {
        if (!strcasecmp(tag, languages[index].tag)) {
            found = true;
            continue;
        }
        used += (size_t)snprintf(out.text + used, sizeof out.text - used, "%s%s", used ? "," : "", tag);
    }
    if (!found && used + strlen(languages[index].tag) + 2 < sizeof out.text) {
        snprintf(out.text + used, sizeof out.text - used, "%s%s", used ? "," : "", languages[index].tag);
    }
    return out;
}

static const char *program_at(const rot_shelf_settings *st, int index) {
    void *at = json_object_iter(st->programs);
    while (at && index--) {
        at = json_object_iter_next(st->programs, at);
    }
    return at ? json_object_iter_key(at) : NULL;
}

/* Programs that are missing now stay in the list. One that is turned on comes last. */
static setting_text turn_program(const rot_config *cfg, const char *id, bool on) {
    setting_text out = {.text = ""};
    char other[ROT_ACTION_ID + 1];
    size_t used = 0;
    for (const char *list = cfg->actions_enabled; (list = next_tag(list, other, sizeof other));) {
        if (strcmp(other, id)) {
            used += (size_t)snprintf(out.text + used, sizeof out.text - used, "%s%s", used ? "," : "", other);
        }
    }
    if (on) {
        snprintf(out.text + used, sizeof out.text - used, "%s%s", used ? "," : "", id);
    }
    return out;
}

static setting_text describe(const rot_config *cfg, rot_setting setting) {
    setting_text out;
    const char *text = "";
    switch (setting) {
    case ROT_SET_SKIN:
        text = cfg->shelf_skin;
        break;
    case ROT_SET_COLOUR:
        if (cfg->shelf_colour_rgba) {
            snprintf(out.text, sizeof out.text, "#%06X", cfg->shelf_colour_rgba >> 8);
            return out;
        }
        text = "auto";
        break;
    case ROT_SET_SIZE:
        text = cfg->shelf_size;
        break;
    case ROT_SET_HINT:
        text = cfg->shelf_hint ? "true" : "false";
        break;
    case ROT_SET_PLACE:
        text = cfg->shelf_place;
        break;
    case ROT_SET_BORDER:
        text = cfg->overlay_enabled ? "true" : "false";
        break;
    case ROT_SET_BORDER_WIDTH:
        snprintf(out.text, sizeof out.text, "%u", cfg->overlay_width);
        return out;
    case ROT_SET_BORDER_COLOUR:
        snprintf(out.text, sizeof out.text, "#%08X", cfg->overlay_color_rgba);
        return out;
    case ROT_SET_BUTTON:
        text = cfg->scroll_button;
        break;
    case ROT_SET_TAB:
        break;
    case ROT_SET_MOTION:
        text = cfg->motion ? "true" : "false";
        break;
    case ROT_SET_ACTIONS:
        text = cfg->actions_enabled;
        break;
    case ROT_SET_COPY:
        text = cfg->capture_copy == ROT_COPY_IMAGE  ? "image"
               : cfg->capture_copy == ROT_COPY_PATH ? "path"
               : cfg->capture_copy == ROT_COPY_NONE ? "none"
                                                    : "auto";
        break;
    case ROT_SET_LAYERS:
        text = cfg->layers_excluded ? "exclude" : "include";
        break;
    case ROT_SET_FOLDER:
        text = cfg->output_dir;
        break;
    case ROT_SET_LANGUAGES:
        text = cfg->text_languages;
        break;
    case ROT_SET_READER:
        text = cfg->text_provider;
        break;
    }
    snprintf(out.text, sizeof out.text, "%s", text);
    return out;
}

static bool screenshots(const rot_shelf_settings *st, char *path, size_t cap) {
    int n = snprintf(path, cap, "%s/Pictures/Screenshots", st->home ? st->home : ".");
    return n > 0 && (size_t)n < cap;
}

int rot_setting_value(const rot_shelf_settings *st, const rot_config *cfg, rot_setting setting) {
    setting_text now = describe(cfg, setting), path;
    if (setting == ROT_SET_TAB) {
        return (int)st->tab;
    }
    if (setting == ROT_SET_BUTTON) {
        return strcmp(now.text, "box") != 0;
    }
    if (setting == ROT_SET_BORDER_COLOUR) {
        int i = 0;
        while (rot_settings_border(i) >= 0 && (uint32_t)rot_settings_border(i) != cfg->overlay_color_rgba >> 8) {
            i++;
        }
        return rot_settings_border(i) >= 0 ? i : -1;
    }
    if (setting == ROT_SET_COLOUR) {
        return cfg->shelf_colour_rgba != 0;
    }
    if (setting == ROT_SET_FOLDER) {
        bool usual = screenshots(st, path.text, sizeof path.text) && !strcmp(path.text, now.text);
        return !*now.text ? 0 : usual ? 1 : 2;
    }
    if (setting == ROT_SET_READER) {
        size_t i = 0;
        while (i < st->reader_count && strcmp(st->readers[i].pin, now.text)) {
            i++;
        }
        return !*now.text ? 0 : i < st->reader_count ? (int)i + 1 : -1;
    }
    for (int i = 0;; i++) {
        const rot_skin *skin = rot_skin_at((size_t)i);
        const char *word = setting == ROT_SET_SKIN ? skin ? skin->name : NULL : i < 4 ? table[setting].words[i] : NULL;
        if (!word || !strcmp(word, now.text)) {
            return word ? i : setting == ROT_SET_BORDER_WIDTH ? -1 : 0;
        }
    }
}

bool rot_settings_chose(const rot_shelf_settings *st, const rot_config *cfg, const rot_part *part) {
    if (part->setting == ROT_SET_LANGUAGES) {
        return rot_settings_reads(cfg, part->value);
    }
    if (part->setting == ROT_SET_ACTIONS) {
        const char *id = program_at(st, part->value / 2);
        return id && rot_actions_listed(cfg->actions_enabled, id) == (part->value % 2 != 0);
    }
    return rot_setting_value(st, cfg, part->setting) == part->value;
}

static void sync_hue(rot_shelf_settings *st, const rot_config *shown) {
    if (shown->shelf_colour_rgba) {
        st->hue = rot_to_hsv(shown->shelf_colour_rgba >> 8, st->hue);
    }
}

static bool dragging(const rot_shelf_settings *st) {
    return st->pressed.kind == ROT_PART_FIELD || st->pressed.kind == ROT_PART_HUE || st->pressed.kind == ROT_PART_MAP;
}

/* What the pointer is changing now, which is saved once it lets go. */
static rot_setting dragged(const rot_shelf_settings *st) {
    return st->pressed.kind == ROT_PART_MAP ? st->pressed.setting : ROT_SET_COLOUR;
}

void rot_settings_reload(rot_shelf_settings *st, rot_config *shown, const rot_config *file) {
    rot_config next = *file;
    for (int i = 0; i < ROT_SETTING_COUNT; i++) {
        rot_setting setting = (rot_setting)i;
        if (st->pending & 1U << i || (st->saving && st->sent == setting) || (dragging(st) && setting == dragged(st)) ||
            (st->carried && setting == ROT_SET_PLACE)) {
            setting_text text = describe(shown, setting);
            rot_config_apply(&next, table[setting].key, text.text);
        }
    }
    st->ask_readers |=
        strcmp(shown->text_languages, next.text_languages) || strcmp(shown->text_provider, next.text_provider);
    st->saved = *file;
    *shown = next;
    sync_hue(st, shown);
}

void rot_settings_change(rot_shelf_settings *st, rot_setting setting) {
    st->pending |= 1U << setting;
    st->error = NULL;
}

bool rot_settings_next(rot_shelf_settings *st, const rot_config *shown, const char **key, char *value, size_t cap) {
    if (st->saving || !st->pending) {
        return false;
    }
    st->sent = (rot_setting)__builtin_ctz(st->pending);
    st->pending &= st->pending - 1;
    st->saving = true;
    *key = table[st->sent].key;
    int n = snprintf(value, cap, "%s", describe(shown, st->sent).text);
    return n >= 0 && (size_t)n < cap;
}

void rot_settings_finish(rot_shelf_settings *st, rot_config *shown, bool success, const rot_config *file) {
    st->saving = false;
    if (!success || !file) {
        st->pending = 0;
        st->pressed = (rot_part){0};
        st->error = success ? "The settings file cannot be read." : table[st->sent].error;
    }
    rot_config last = st->saved;
    rot_settings_reload(st, shown, file ? file : &last);
}

static bool usable(const char *program) {
    const char *path = getenv("PATH");
    while (path && *path) {
        size_t n = strcspn(path, ":");
        char file[4096];
        int len = snprintf(file, sizeof file, "%.*s/%s", (int)n, path, program);
        if (n && len > 0 && (size_t)len < sizeof file && !access(file, X_OK)) {
            return true;
        }
        path += n + (path[n] == ':');
    }
    return false;
}

/* Asking the bus would start the portal, so its presence is read from the files that announce it. */
static bool chooser_present(void) {
    return usable("zenity") || (getenv("DBUS_SESSION_BUS_ADDRESS") &&
                                !access("/usr/share/dbus-1/services/org.freedesktop.portal.Desktop.service", R_OK));
}

void rot_settings_open(rot_shelf_settings *st, rot_config *shown) {
    st->open = true;
    st->held = false;
    st->scroll = 0;
    st->set = st->carried = false;
    st->error = NULL;
    st->hover = st->pressed = (rot_part){0};
    memset(st->marks, 0, sizeof st->marks);
    st->home = getenv("HOME");
    st->can_choose = chooser_present();
    if (!shown->shelf_colour_rgba && st->hue.value == 0) {
        st->hue = (rot_hsv){.hue = .562f, .saturation = .73f, .value = .68f};
    }
    sync_hue(st, shown);
}

static pid_t save(const char *key, const char *value, const char *config_path) {
    pid_t pid = vfork(); /* a fork would copy the page tables of all the pictures and fonts */
    if (pid == 0) {
        execl("/proc/self/exe", "rotulus", "config", "set", key, value, config_path ? "--config" : NULL, config_path,
              (char *)NULL);
        _exit(2);
    }
    return pid;
}

void rot_settings_save(rot_shelf_settings *st, rot_config *shown, const char *config_path) {
    const char *key;
    char value[sizeof((setting_text *)0)->text];
    if (!rot_settings_next(st, shown, &key, value, sizeof value)) {
        return;
    }
    st->child = save(key, value, config_path);
    st->child_fd = st->child > 0 ? pidfd_open(st->child, 0) : -1;
    if (st->child_fd < 0) {
        rot_settings_saved(st, shown, config_path);
    }
}

void rot_settings_saved(rot_shelf_settings *st, rot_config *shown, const char *config_path) {
    int code = 0;
    pid_t pid = -1;
    while (st->child > 0 && (pid = waitpid(st->child, &code, 0)) < 0 && errno == EINTR) {
    }
    if (st->child_fd >= 0) {
        close(st->child_fd);
    }
    st->child = 0;
    st->child_fd = -1;
    rot_config file;
    bool readable = rot_config_load(config_path, &file, NULL, 0) == ROT_OK;
    rot_settings_finish(st, shown, pid > 0 && WIFEXITED(code) && WEXITSTATUS(code) == 0, readable ? &file : NULL);
}

static _Noreturn void ask_folder(int fd) {
    setpgid(0, 0);
    if (dup3(fd, 3, O_CLOEXEC) < 0 && fd != 3) {
        _exit(2);
    }
    close_range(4, UINT_MAX, 0);
    int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (devnull < 0 || dup2(devnull, STDOUT_FILENO) < 0 || dup2(devnull, STDERR_FILENO) < 0) {
        _exit(2);
    }
    ush_portal *portal = NULL;
    ush_portal_config local = {.disable_settings = true};
    ush_file_dialog_request request = {
        .kind = USH_FILE_DIALOG_OPEN_FOLDER,
        .title = "Folder for scrolls and saved pictures",
        .allow_zenity_fallback = true,
    };
    if (ush_portal_open_with_config(&local, &portal) != USH_OK ||
        ush_portal_file_dialog_start(portal, &request) != USH_OK) {
        _exit(2);
    }
    ush_file_dialog_result result = {0};
    while (!ush_portal_file_dialog_poll(portal, &result)) {
        usleep(50000);
    }
    /* One byte means that the person chose nothing. */
    const char *path = result.cancelled ? "" : result.path_count ? result.paths[0] : NULL;
    if (!path || (result.status != USH_OK && !result.cancelled)) {
        _exit(2);
    }
    send(3, path, strlen(path) + 1, MSG_NOSIGNAL);
    _exit(0);
}

static void choose_folder(rot_shelf_settings *st) {
    int fds[2];
    if (st->chooser || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fds)) {
        return;
    }
    pid_t pid = fork();
    if (!pid) {
        ask_folder(fds[1]);
    }
    close(fds[1]);
    if (pid < 0) {
        close(fds[0]);
        return;
    }
    setpgid(pid, pid);
    st->chooser = pid;
    st->chooser_fd = fds[0];
    st->error = NULL;
}

void rot_settings_chosen(rot_shelf_settings *st, rot_config *shown) {
    char path[4096];
    ssize_t n = recv(st->chooser_fd, path, sizeof path, MSG_DONTWAIT | MSG_TRUNC);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
        return;
    }
    close(st->chooser_fd);
    while (waitpid(st->chooser, NULL, 0) < 0 && errno == EINTR) {
    }
    st->chooser = 0;
    st->chooser_fd = -1;
    if (n > (ssize_t)sizeof shown->output_dir) {
        st->error = "The name of that folder is too long.";
    } else if (n > 1) {
        memcpy(shown->output_dir, path, (size_t)n);
        rot_settings_change(st, ROT_SET_FOLDER);
    } else if (n <= 0) {
        st->error = "Could not open a window to choose a folder.";
    }
}

void rot_settings_place(rot_config *shown, rot_setting setting, rot_spot spot) {
    rot_print_spot(spot, setting == ROT_SET_BUTTON ? shown->scroll_button : shown->shelf_place);
}

static rot_spot placed(const rot_config *shown, rot_setting setting) {
    rot_spot spot;
    return rot_parse_spot(setting == ROT_SET_BUTTON ? shown->scroll_button : shown->shelf_place, &spot)
               ? spot
               : (rot_spot){.across = .5f, .down = 1};
}

static void align(rot_shelf_settings *st, rot_config *shown, rot_part part) {
    rot_spot spot = placed(shown, part.setting);
    *(part.value < 3 ? &spot.across : &spot.down) = (float)(part.value % 3) / 2;
    rot_settings_place(shown, part.setting, spot);
    rot_settings_change(st, part.setting);
}

static void choose(rot_shelf_settings *st, rot_config *shown, rot_part part) {
    if (part.setting == ROT_SET_TAB) {
        st->tab = (rot_tab)part.value;
        st->scroll = 0;
        return;
    }
    if (part.setting == ROT_SET_FOLDER && part.value == 2) {
        choose_folder(st);
        return;
    }
    bool reading = part.setting == ROT_SET_LANGUAGES || part.setting == ROT_SET_READER;
    if (reading && st->reader.state == ROT_TEXT_BUSY) {
        return; /* The installation would no longer be the one that was agreed to. */
    }
    if (part.setting != ROT_SET_LANGUAGES && rot_settings_chose(st, shown, &part)) {
        return;
    }
    st->ask_readers |= reading;
    setting_text next = {.text = ""};
    if (part.setting == ROT_SET_COLOUR) {
        shown->shelf_colour_rgba = part.value ? rot_from_hsv(st->hue) << 8 | 255 : 0;
        next = describe(shown, ROT_SET_COLOUR);
    } else if (part.setting == ROT_SET_BORDER_COLOUR) {
        snprintf(next.text, sizeof next.text, "#%06X", (unsigned)rot_settings_border(part.value));
    } else if (part.setting == ROT_SET_BUTTON) {
        snprintf(next.text, sizeof next.text, "%s", part.value ? "50% 100%" : "box");
    } else if (part.setting == ROT_SET_FOLDER) {
        if (part.value && !screenshots(st, next.text, sizeof next.text)) {
            return;
        }
    } else if (part.setting == ROT_SET_LANGUAGES) {
        next = toggle_language(shown, part.value);
    } else if (part.setting == ROT_SET_ACTIONS) {
        const char *id = program_at(st, part.value / 2);
        if (!id) {
            return;
        }
        next = turn_program(shown, id, part.value % 2);
    } else if (part.setting == ROT_SET_READER) {
        size_t i = (size_t)part.value;
        snprintf(next.text, sizeof next.text, "%s", i && i <= st->reader_count ? st->readers[i - 1].pin : "");
    } else {
        const char *word = part.setting == ROT_SET_SKIN ? rot_skin_at((size_t)part.value)->name
                                                        : table[part.setting].words[part.value];
        snprintf(next.text, sizeof next.text, "%s", word);
    }
    if (rot_config_apply(shown, table[part.setting].key, next.text)) {
        rot_settings_change(st, part.setting);
    }
}

void rot_settings_wheel(rot_shelf_settings *st, double value) {
    int most = st->reach - st->body.y - st->body.h;
    st->scroll += value > 0 ? 40 : value < 0 ? -40 : 0;
    st->scroll = st->scroll > most ? most : st->scroll;
    st->scroll = st->scroll < 0 ? 0 : st->scroll;
}

static rot_part part_at(const rot_shelf_settings *st, float x, float y) {
    for (size_t i = 0; i < st->count; i++) {
        rot_part part = st->parts[i];
        bool shown = i < ROT_HEADER_PARTS || rot_shelf_inside(st->body, (int)x, (int)y);
        rot_shelf_box b = part.kind == ROT_PART_HUE ? rot_expand(part.box, 4) : part.box;
        if (shown && part.kind >= ROT_PART_BACK && rot_shelf_inside(b, (int)x, (int)y)) {
            return part;
        }
    }
    return (rot_part){0};
}

static bool same_part(rot_part a, rot_part b) {
    return a.kind == b.kind && a.setting == b.setting && a.value == b.value;
}

static void pick(rot_shelf_settings *st, rot_config *shown, float x, float y) {
    if (st->pressed.kind == ROT_PART_MAP) {
        rot_shelf_box map = st->pressed.box;
        float one = (float)st->screen_w / (float)map.w;
        rot_spot spot = rot_spot_near(st->half, st->screen_w, st->screen_h, (x - (float)map.x) * one,
                                      (y - (float)map.y) * one, 4 * one, st->snapped);
        rot_settings_place(shown, st->pressed.setting, spot);
        return;
    }
    if (st->pressed.kind == ROT_PART_HUE) {
        rot_pick_hue(&st->hue, st->pressed.box, x);
    } else {
        rot_pick_field(&st->hue, st->pressed.box, x, y);
    }
    shown->shelf_colour_rgba = rot_from_hsv(st->hue) << 8 | 255;
}

rot_part_kind rot_settings_pointer(rot_shelf_settings *st, rot_config *shown, const rot_shelf_layout *l,
                                   rot_panel_event event, int px, int py) {
    float x = ((float)(px - l->panel.x) + .5f) / st->fit, y = ((float)(py - l->panel.y) + .5f) / st->fit;
    rot_part hit = part_at(st, x, y);
    st->held = rot_shelf_inside(l->panel, px, py) || dragging(st);
    if (event == ROT_PANEL_PRESS) {
        st->pressed = hit;
    }
    if (dragging(st)) {
        pick(st, shown, x, y);
        if (event == ROT_PANEL_RELEASE) {
            rot_settings_change(st, dragged(st));
            st->pressed = (rot_part){0};
        }
        return ROT_PART_NONE;
    }
    st->hover = hit;
    if (event != ROT_PANEL_RELEASE) {
        return ROT_PART_NONE;
    }
    bool clicked = same_part(hit, st->pressed);
    st->pressed = (rot_part){0};
    if (!clicked) {
        return ROT_PART_NONE;
    }
    if (hit.kind == ROT_PART_CHOICE) {
        choose(st, shown, hit);
    } else if (hit.kind == ROT_PART_ALIGN) {
        align(st, shown, hit);
    }
    return hit.kind;
}

void rot_settings_leave(rot_shelf_settings *st) {
    if (dragging(st)) {
        rot_settings_change(st, dragged(st));
    }
    st->pressed = st->hover = (rot_part){0};
    st->held = false;
}

void rot_settings_close(rot_shelf_settings *st, rot_config *shown, const char *config_path) {
    if (st->chooser) {
        kill(-st->chooser, SIGTERM);
        close(st->chooser_fd);
    }
    while (st->saving || st->pending) {
        if (st->saving) {
            rot_settings_saved(st, shown, config_path);
        }
        rot_settings_save(st, shown, config_path);
    }
}
