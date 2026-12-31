#define _POSIX_C_SOURCE 200809L

#include "cli_opts.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cli_signals.h"
#include "provider_client.h"

enum {
    CMD_SHOT = 1U << 0,
    CMD_SCROLL = 1U << 1,
    CMD_FINISH = 1U << 2,
    CMD_CANCEL = 1U << 3,
    CMD_STATUS = 1U << 4,
    CMD_UNMARK = 1U << 5,
    CMD_DOCTOR = 1U << 6,
    CMD_SNIP = 1U << 7,
    CMD_RECENT = 1U << 8,
    CMD_CONFIG = 1U << 9,
    CMD_TEXT = 1U << 10,
    CMD_SHELF = 1U << 11,
    CMD_SETTINGS = 1U << 12,
    CMD_ACTIONS = 1U << 13,
};

#define CMD_CAPTURE (CMD_SHOT | CMD_SCROLL)
#define CMD_PICTURE (CMD_SNIP | CMD_SHOT)
#define CMD_ALL                                                                                                        \
    (CMD_SHOT | CMD_SCROLL | CMD_FINISH | CMD_CANCEL | CMD_STATUS | CMD_UNMARK | CMD_DOCTOR | CMD_SNIP | CMD_RECENT |  \
     CMD_CONFIG | CMD_TEXT | CMD_SHELF | CMD_SETTINGS | CMD_ACTIONS)

typedef enum opt_id {
    OPT_CONFIG = 0,
    OPT_GEOMETRY,
    OPT_OUTPUT,
    OPT_FORMAT,
    OPT_STRIPS_DIR,
    OPT_STRIP_MAX_HEIGHT,
    OPT_RESULT_JSON,
    OPT_READY_FILE,
    OPT_DURATION,
    OPT_FPS,
    OPT_OVERLAY_COLOR,
    OPT_OVERLAY_WIDTH,
    OPT_LEGACY_VAL,
    OPT_FOREGROUND,
    OPT_NO_SESSION,
    OPT_JSON,
    OPT_NOTIFY,
    OPT_NO_NOTIFY,
    OPT_OVERLAY,
    OPT_NO_OVERLAY,
    OPT_MARKS,
    OPT_NO_MARKS,
    OPT_LEGACY_BOOL,
    OPT_SCREEN,
    OPT_MONITOR,
    OPT_BOXES,
    OPT_SAVE,
    OPT_COPY,
    OPT_LAYERS,
    OPT_TEXT,
    OPT_LANG,
    OPT_PROVIDER,
    OPT_PROVIDERS,
    OPT_ENABLE,
    OPT_REPLACES,
    OPT_HIDE,
    OPT_SHOW,
    OPT_TOGGLE,
} opt_id;

typedef struct opt_spec {
    const char *name;
    opt_id id;
    bool takes_value;
    uint32_t cmds;
} opt_spec;

static const opt_spec OPT_TABLE[] = {
    {.name = "--hide", .id = OPT_HIDE, .cmds = CMD_SHELF},
    {.name = "--show", .id = OPT_SHOW, .cmds = CMD_SHELF},
    {.name = "--toggle", .id = OPT_TOGGLE, .cmds = CMD_SHELF},
    {.name = "--monitor", .id = OPT_MONITOR, .takes_value = true, .cmds = CMD_PICTURE},
    {.name = "--screen", .id = OPT_SCREEN, .cmds = CMD_PICTURE},
    {.name = "--boxes", .id = OPT_BOXES, .takes_value = true, .cmds = CMD_PICTURE},
    {.name = "--save", .id = OPT_SAVE, .cmds = CMD_PICTURE},
    {.name = "--replaces", .id = OPT_REPLACES, .takes_value = true, .cmds = CMD_SCROLL},
    {.name = "--config", .id = OPT_CONFIG, .takes_value = true, .cmds = CMD_ALL},
    {.name = "--geometry", .id = OPT_GEOMETRY, .takes_value = true, .cmds = CMD_CAPTURE | CMD_SNIP},
    {.name = "-o", .id = OPT_OUTPUT, .takes_value = true, .cmds = CMD_CAPTURE | CMD_UNMARK | CMD_RECENT},
    {.name = "--output", .id = OPT_OUTPUT, .takes_value = true, .cmds = CMD_CAPTURE | CMD_UNMARK | CMD_RECENT},
    {.name = "--format", .id = OPT_FORMAT, .takes_value = true, .cmds = CMD_CAPTURE | CMD_UNMARK},
    {.name = "--strips-dir", .id = OPT_STRIPS_DIR, .takes_value = true, .cmds = CMD_CAPTURE},
    {.name = "--strip-max-height", .id = OPT_STRIP_MAX_HEIGHT, .takes_value = true, .cmds = CMD_CAPTURE},
    {.name = "--result-json", .id = OPT_RESULT_JSON, .takes_value = true, .cmds = CMD_CAPTURE},
    {.name = "--ready-file", .id = OPT_READY_FILE, .takes_value = true, .cmds = CMD_SCROLL},
    {.name = "--duration", .id = OPT_DURATION, .takes_value = true, .cmds = CMD_SCROLL},
    {.name = "--fps", .id = OPT_FPS, .takes_value = true, .cmds = CMD_SCROLL},
    {.name = "--overlay-color", .id = OPT_OVERLAY_COLOR, .takes_value = true, .cmds = CMD_SCROLL},
    {.name = "--overlay-colour", .id = OPT_OVERLAY_COLOR, .takes_value = true, .cmds = CMD_SCROLL},
    {.name = "--overlay-width", .id = OPT_OVERLAY_WIDTH, .takes_value = true, .cmds = CMD_SCROLL},
    {.name = "--layers", .id = OPT_LAYERS, .takes_value = true, .cmds = CMD_CAPTURE | CMD_SNIP},
    {.name = "--copy", .id = OPT_COPY, .takes_value = true, .cmds = CMD_CAPTURE | CMD_SNIP | CMD_TEXT},
    {.name = "--text", .id = OPT_TEXT, .cmds = CMD_PICTURE},
    {.name = "--lang", .id = OPT_LANG, .takes_value = true, .cmds = CMD_PICTURE | CMD_TEXT},
    {.name = "--provider", .id = OPT_PROVIDER, .takes_value = true, .cmds = CMD_PICTURE | CMD_TEXT},
    {.name = "--providers", .id = OPT_PROVIDERS, .cmds = CMD_TEXT},
    {.name = "--enable", .id = OPT_ENABLE, .cmds = CMD_TEXT},
    {.name = "--storage", .id = OPT_LEGACY_VAL, .takes_value = true, .cmds = CMD_CAPTURE},
    {.name = "--memory-limit-mib", .id = OPT_LEGACY_VAL, .takes_value = true, .cmds = CMD_CAPTURE},
    {.name = "--polarity", .id = OPT_LEGACY_VAL, .takes_value = true, .cmds = CMD_CAPTURE},
    {.name = "--confidence", .id = OPT_LEGACY_VAL, .takes_value = true, .cmds = CMD_CAPTURE},
    {.name = "--min-shift", .id = OPT_LEGACY_VAL, .takes_value = true, .cmds = CMD_CAPTURE},
    {.name = "--foreground", .id = OPT_FOREGROUND, .takes_value = false, .cmds = CMD_SCROLL},
    {.name = "--no-session", .id = OPT_NO_SESSION, .takes_value = false, .cmds = CMD_SCROLL},
    {.name = "--json",
     .id = OPT_JSON,
     .takes_value = false,
     .cmds = CMD_CAPTURE | CMD_SNIP | CMD_RECENT | CMD_TEXT | CMD_ACTIONS},
    {.name = "--notify", .id = OPT_NOTIFY, .takes_value = false, .cmds = CMD_CAPTURE | CMD_SNIP},
    {.name = "--no-notify", .id = OPT_NO_NOTIFY, .takes_value = false, .cmds = CMD_CAPTURE | CMD_SNIP},
    {.name = "--overlay", .id = OPT_OVERLAY, .takes_value = false, .cmds = CMD_SCROLL},
    {.name = "--no-overlay", .id = OPT_NO_OVERLAY, .takes_value = false, .cmds = CMD_SCROLL},
    {.name = "--marks", .id = OPT_MARKS, .takes_value = false, .cmds = CMD_SCROLL},
    {.name = "--no-marks", .id = OPT_NO_MARKS, .takes_value = false, .cmds = CMD_SCROLL},
    {.name = "--mask-cursor", .id = OPT_LEGACY_BOOL, .takes_value = false, .cmds = CMD_CAPTURE},
    {.name = "--no-mask-cursor", .id = OPT_LEGACY_BOOL, .takes_value = false, .cmds = CMD_CAPTURE},
};

void rot_cli_print_usage(void) {
    puts("usage: rotulus [COMMAND] [options]\n"
         "\n"
         "  rotulus                      take a picture, or finish a running scroll\n"
         "  rotulus scroll               start a scroll capture or finish the active one\n"
         "  rotulus shot                 take a picture without offering Scroll or finishing a scroll\n"
         "  rotulus text [ID|FILE]       read text from a recent picture or PNG (default last)\n"
         "  rotulus shelf                reopen the corner pile of recent pictures\n"
         "  rotulus settings             open the settings card\n"
         "  rotulus actions              list the buttons that other programs offer\n"
         "  rotulus recent list          list temporary pictures, newest first\n"
         "  rotulus finish               finish the active scroll capture and save the picture\n"
         "  rotulus cancel               discard the active scroll capture\n"
         "  rotulus status               show the active scroll capture as JSON\n"
         "  rotulus config get KEY       show a setting, or use config set KEY VALUE to change it\n"
         "  rotulus unmark IMAGE -o OUT  remove verified break bars from a lossless capture\n"
         "  rotulus doctor               check Wayland support, configuration and cache access\n"
         "  rotulus --version            print the release version\n"
         "  rotulus -h | --help          show this help\n"
         "  --config PATH                configuration file path\n"
         "\n"
         "selecting a region:\n"
         "  Drag to select. Hold Space to move the box. Escape or right-click cancels.\n"
         "  The built-in selector (select.tool=own) falls back to slurp if unavailable.\n"
         "  --geometry \"X,Y WxH\"         use a region in logical pixels instead of drawing one\n"
         "\n"
         "rotulus and rotulus shot:\n"
         "  To take a picture even during a scroll, use --geometry, --monitor NAME, --screen or --boxes FILE|-.\n"
         "    --boxes reads X,Y WxH [label] lines. Click to pick a box.\n"
         "    --copy auto|image|path|none   auto leaves the clipboard alone with the pile on, copies otherwise\n"
         "    --layers include|exclude   exclude leaves out bars and other overlays where a window lies beneath\n"
         "    --save keeps a permanent copy too. --json prints the temporary item. --no-notify silences alerts.\n"
         "\n"
         "scroll only:\n"
         "  --marks / --no-marks         include or omit break bars between parts (default on)\n"
         "  --replaces ID                reuse a region and replace the picture on an exact match\n"
         "  --foreground                 run synchronously (SIGUSR1 to finish, SIGTERM to cancel)\n"
         "  --duration SEC               capture for a fixed duration\n"
         "  --ready-file FILE            create FILE on first frame (--foreground or --duration)\n"
         "  --fps N                      maximum frames per second (default 0: every refresh of the screen)\n"
         "  --no-session                 skip global session tracking (--foreground or --duration)\n"
         "  --overlay / --no-overlay     show or hide the capture border\n"
         "  --overlay-color HEX          border colour (#RRGGBB or #RRGGBBAA)\n"
         "  --overlay-width PX           border width in pixels (1..64)\n");
    puts("scroll, shot and unmark:\n"
         "  -o, --output PATH            file, or '-' for PNG stdout outside background mode\n"
         "  --format auto|png|jxl        file format (default auto)\n"
         "\n"
         "scroll and shot:\n"
         "  With shot, use -o, --strips-dir, --result-json or --format alone to skip the pile and clipboard.\n"
         "  With shot --save, --format sets the format of the permanent copy.\n"
         "  --json                       print capture JSON for file output or synchronous scroll\n"
         "  --strips-dir DIR             write PNG pages, overlapping where needed\n"
         "  --strip-max-height PX        maximum page height (>= 64, default 2400)\n"
         "  --result-json FILE           write rotulus/capture-1 JSON atomically\n"
         "\n"
         "text recognition:\n"
         "  rotulus text [ID|FILE] [--copy] [--json] [--lang ja,zh,ko] [--provider ID/VARIANT]\n"
         "    rotulus --text accepts the same recognition options. Recognition is local by default.\n"
         "    --copy copies text. --json prints the provider result.\n"
         "  rotulus text --providers [--json]   list providers, readiness and refused manifests\n"
         "  rotulus text --enable [ID/VARIANT]  enable a provider, downloading models if offered\n"
         "\n"
         "shelf and recent pictures:\n"
         "  rotulus shelf [--hide | --show]  hide or show an open pile\n"
         "  rotulus shelf --toggle       close the pile, or reopen it if none is open\n"
         "    Drag the pile for all PNGs. Hover to drag one, copy text or a picture, save or remove.\n"
         "    Drag with the right button to put the pile somewhere else.\n"
         "    Closing the pile keeps the pictures. If text reading needs a download, point at\n"
         "    Enable text to see its size. text --providers lists the licences.\n"
         "    Scroll starts a fresh capture of the same region. The button appears beside the region\n"
         "    for up to five seconds if there is room.\n"
         "    Set shelf.skin to spines (default), pills, one-bit, roll, liquid-glass or water.\n"
         "    In spines, shelf.colour is auto or the #RRGGBB the other colours derive from.\n"
         "    shelf.size is small, medium (default) or large.\n"
         "    Set shelf.hint to false to hide the drag tip, and interface.motion to false to stop all movement.\n"
         "    The Settings button on the open pile changes all of this, and what is copied and kept.\n"
         "    shelf.enabled defaults to true. shelf.place is a corner (default bottom-right) or a place\n"
         "    such as 62% 100%, across and down.\n"
         "    scroll.button is box, beside the region, or a fixed place such as top-right or 50% 90%.\n"
         "    A running scroll also ends with Escape (Hyprland) or its tray icon, unless scroll.escape or\n"
         "    scroll.tray is false.\n"
         "  rotulus recent list|clear [--json]\n"
         "  rotulus recent path|save|copy|remove|protect ID [--json]\n"
         "    Use last for the newest picture. Save to a file with recent save ID -o PATH.\n"
         "    recent protect ID keeps a dropped file available for five minutes.\n"
         "  rotulus actions [--json]      list what other programs offer for a picture, and refused files\n"
         "  rotulus actions run ID [PICTURE]  start one with a recent picture (default the newest)\n"
         "    actions.enabled lists the ids shown on the pile, at most two. None are by default.\n"
         "  Pictures are temporary PNGs by default. Use -o or output.directory\n"
         "  for permanent scrolls.\n"
         "  The recent store defaults to 24 hours and 500 MB (recent.max_age_hours, recent.max_mb).");
}

static bool parse_i32_prefix(const char **p, int32_t *out) {
    const char *s = *p;
    if (*s == '+' || *s == '-') {
        if (!isdigit((unsigned char)s[1])) {
            return false;
        }
    } else if (!isdigit((unsigned char)*s)) {
        return false;
    }
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || v < (long)INT32_MIN || v > (long)INT32_MAX) {
        return false;
    }
    *out = (int32_t)v;
    *p = end;
    return true;
}

static bool parse_u32_pos_prefix(const char **p, uint32_t *out) {
    const char *s = *p;
    if (!isdigit((unsigned char)*s)) {
        return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || end == s || v == 0UL || v > (unsigned long)UINT32_MAX) {
        return false;
    }
    *out = (uint32_t)v;
    *p = end;
    return true;
}

bool rot_cli_parse_geometry(const char *s, rot_rect *out) {
    if (s == NULL || out == NULL) {
        return false;
    }
    const char *p = s;
    while (*p == ' ' || *p == '\t') {
        p += 1;
    }
    int32_t x = 0;
    int32_t y = 0;
    uint32_t w = 0U;
    uint32_t h = 0U;
    if (!parse_i32_prefix(&p, &x) || *p != ',') {
        return false;
    }
    p += 1;
    if (!parse_i32_prefix(&p, &y) || (*p != ' ' && *p != '\t')) {
        return false;
    }
    while (*p == ' ' || *p == '\t') {
        p += 1;
    }
    if (!parse_u32_pos_prefix(&p, &w) || *p != 'x') {
        return false;
    }
    p += 1;
    if (!parse_u32_pos_prefix(&p, &h)) {
        return false;
    }
    while (*p == ' ' || *p == '\t') {
        p += 1;
    }
    if (*p != '\0') {
        return false;
    }
    *out = (rot_rect){.x = x, .y = y, .width = w, .height = h};
    return true;
}

bool rot_cli_parse_format(const char *s, rot_image_format *out) {
    if (s == NULL || out == NULL) {
        return false;
    }
    if (strcmp(s, "auto") == 0) {
        *out = ROT_FMT_AUTO;
        return true;
    }
    if (strcmp(s, "png") == 0) {
        *out = ROT_FMT_PNG;
        return true;
    }
    if (strcmp(s, "jxl") == 0) {
        *out = ROT_FMT_JXL;
        return true;
    }
    return false;
}

static bool parse_double_strict(const char *s, double *out) {
    if (s == NULL || s[0] == '\0') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    double v = strtod(s, &end);
    if (errno != 0 || end == s || *end != '\0' || !isfinite(v)) {
        return false;
    }
    *out = v;
    return true;
}

static bool parse_u32_min(const char *s, uint32_t min_val, uint32_t *out) {
    if (s == NULL || !isdigit((unsigned char)s[0])) {
        return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < (unsigned long)min_val || v > (unsigned long)UINT32_MAX) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static uint32_t command_bit(const char *cmd) {
    if (!strcmp(cmd, "text")) {
        return CMD_TEXT;
    }
    if (!strcmp(cmd, "shelf")) {
        return CMD_SHELF;
    }
    if (!strcmp(cmd, "settings")) {
        return CMD_SETTINGS;
    }
    if (!strcmp(cmd, "actions")) {
        return CMD_ACTIONS;
    }
    if (!strcmp(cmd, "snip")) {
        return CMD_SNIP;
    }
    if (!strcmp(cmd, "recent")) {
        return CMD_RECENT;
    }
    if (!strcmp(cmd, "config")) {
        return CMD_CONFIG;
    }
    if (strcmp(cmd, "shot") == 0) {
        return CMD_SHOT;
    }
    if (strcmp(cmd, "scroll") == 0) {
        return CMD_SCROLL;
    }
    if (strcmp(cmd, "finish") == 0) {
        return CMD_FINISH;
    }
    if (strcmp(cmd, "cancel") == 0) {
        return CMD_CANCEL;
    }
    if (strcmp(cmd, "status") == 0) {
        return CMD_STATUS;
    }
    if (strcmp(cmd, "unmark") == 0) {
        return CMD_UNMARK;
    }
    if (strcmp(cmd, "doctor") == 0) {
        return CMD_DOCTOR;
    }
    return 0U;
}

static const opt_spec *find_opt_spec(const char *arg) {
    for (size_t i = 0U; i < sizeof OPT_TABLE / sizeof *OPT_TABLE; ++i) {
        if (strcmp(arg, OPT_TABLE[i].name) == 0) {
            return &OPT_TABLE[i];
        }
    }
    return NULL;
}

static int apply_format(const char *val, rot_cli_opts *opts) {
    rot_image_format check = ROT_FMT_AUTO;
    if (!rot_cli_parse_format(val, &check)) {
        fprintf(stderr, "rotulus: invalid --format: %s (expected auto, png, or jxl)\n", val);
        return 2;
    }
    opts->format_str = val;
    return 0;
}

static int apply_rate(const opt_spec *spec, const char *val, rot_cli_opts *opts) {
    bool duration = spec->id == OPT_DURATION;
    double v;
    if (!parse_double_strict(val, &v) || v < 0 || (duration && v == 0)) {
        fprintf(stderr, "rotulus: invalid %s: %s\n", spec->name, val);
        return 2;
    }
    if (duration) {
        opts->duration = v;
        opts->has_duration = true;
    } else {
        opts->fps = v;
        opts->fps_set = true;
    }
    return 0;
}

static int apply_option(const opt_spec *spec, const char *val, rot_cli_opts *opts) {
    switch (spec->id) {
    case OPT_MONITOR:
        opts->monitor = val;
        return 0;
    case OPT_SHOW:
        opts->show = true;
        return 0;
    case OPT_HIDE:
        opts->hide = true;
        return 0;
    case OPT_TOGGLE:
        opts->toggle = true;
        return 0;
    case OPT_SCREEN:
        opts->screen = true;
        return 0;
    case OPT_BOXES:
        opts->boxes = val;
        return 0;
    case OPT_TEXT:
        opts->text = true;
        return 0;
    case OPT_PROVIDER:
        opts->provider = val;
        return 0;
    case OPT_LANG:
        opts->languages = val;
        return 0;
    case OPT_PROVIDERS:
        opts->providers = true;
        return 0;
    case OPT_ENABLE:
        opts->enable = true;
        return 0;
    case OPT_LAYERS:
        opts->layers = val;
        return rot_parse_layers(val, &(bool){false}) ? 0 : 2;
    case OPT_COPY:
        opts->copy = val;
        return 0;
    case OPT_SAVE:
        opts->save = true;
        return 0;
    case OPT_REPLACES:
        opts->replaces = val;
        return 0;
    case OPT_CONFIG:
        opts->config_path = val;
        return 0;
    case OPT_GEOMETRY:
        opts->geometry = val;
        return 0;
    case OPT_OUTPUT:
        opts->output = val;
        return 0;
    case OPT_FORMAT:
        return apply_format(val, opts);
    case OPT_STRIPS_DIR:
        opts->strips_dir = val;
        return 0;
    case OPT_STRIP_MAX_HEIGHT:
        if (!parse_u32_min(val, 64U, &opts->strip_max_height)) {
            fprintf(stderr, "rotulus: --strip-max-height must be at least 64 pixels\n");
            return 2;
        }
        return 0;
    case OPT_RESULT_JSON:
        opts->result_json = val;
        return 0;
    case OPT_READY_FILE:
        opts->ready_file = val;
        return 0;
    case OPT_DURATION:
    case OPT_FPS:
        return apply_rate(spec, val, opts);
    case OPT_OVERLAY_COLOR:
        opts->overlay_color_str = val;
        return 0;
    case OPT_OVERLAY_WIDTH:
        opts->overlay_width_str = val;
        return 0;
    case OPT_FOREGROUND:
        opts->foreground = true;
        return 0;
    case OPT_NO_SESSION:
        opts->no_session = true;
        return 0;
    case OPT_JSON:
        opts->print_json = true;
        return 0;
    case OPT_NOTIFY:
    case OPT_NO_NOTIFY:
        opts->notify_set = true;
        opts->notify = spec->id == OPT_NOTIFY;
        return 0;
    case OPT_OVERLAY:
    case OPT_NO_OVERLAY:
        opts->overlay_set = true;
        opts->overlay = spec->id == OPT_OVERLAY;
        return 0;
    case OPT_MARKS:
    case OPT_NO_MARKS:
        opts->marks_set = true;
        opts->marks = spec->id == OPT_MARKS;
        return 0;
    case OPT_LEGACY_VAL:
    case OPT_LEGACY_BOOL:
        return 0;
    }
    return 2;
}

static bool valid_text_options(const rot_cli_opts *opts, uint32_t cmd_bit) {
    if ((cmd_bit != CMD_TEXT && !opts->text && (opts->provider || opts->languages || opts->copy_text)) ||
        (opts->text && opts->copy) ||
        (opts->providers && (opts->enable || opts->copy_text || opts->languages || opts->positional)) ||
        (opts->enable && (opts->copy_text || opts->print_json || (opts->positional && opts->provider)))) {
        return false;
    }
    const char *pin = opts->enable && opts->positional ? opts->positional : opts->provider;
    if (pin && (!*pin || !provider_valid_pin(pin))) {
        return false;
    }
    if (opts->languages) {
        json_t *tags = provider_languages(opts->languages);
        if (!tags) {
            return false;
        }
        json_decref(tags);
    }
    return true;
}

static bool resolve_picture(rot_cli_opts *opts, uint32_t cmd_bit, bool implicit) {
    int regions = (opts->geometry != NULL) + (opts->monitor != NULL) + (opts->boxes != NULL) + opts->screen;
    if (regions > 1) {
        fprintf(stderr, "rotulus: choose only one region\n");
        return false;
    }
    opts->finish_if_active = implicit && regions == 0;
    bool files = opts->output || opts->strips_dir || opts->result_json || (opts->format_str && !opts->save);
    opts->recent_capture = cmd_bit == CMD_SNIP || !files;
    if (!opts->recent_capture && (opts->save || opts->text)) {
        fprintf(stderr, "rotulus: --save and --text require a temporary picture\n");
        return false;
    }
    return true;
}

int rot_cli_parse_args(int argc, char **argv, rot_cli_opts *out) {
    if (out == NULL) {
        return 2;
    }
    rot_cli_opts opts = {.strip_max_height = 2400U};
    bool implicit = argc < 2 || argv[1][0] == '-';
    opts.cmd = implicit ? "snip" : argv[1];
    uint32_t cmd_bit = command_bit(opts.cmd);
    if (cmd_bit == 0U) {
        fprintf(stderr, "rotulus: unknown subcommand %s\n", opts.cmd);
        return 2;
    }

    bool picture = (cmd_bit & CMD_PICTURE) != 0;
    bool end_of_opts = false;
    for (int i = implicit ? 1 : 2; i < argc; ++i) {
        const char *a = argv[i];
        if (!end_of_opts && strcmp(a, "--") == 0) {
            end_of_opts = true;
            continue;
        }
        if (!end_of_opts && (!strcmp(a, "-h") || !strcmp(a, "--help") || !strcmp(a, "--version"))) {
            opts.version = !strcmp(a, "--version");
            opts.help = !opts.version;
            *out = opts;
            return 0;
        }
        if (!end_of_opts && a[0] == '-' && a[1] != '\0') {
            const opt_spec *spec = find_opt_spec(a);
            if (spec == NULL) {
                fprintf(stderr, "rotulus: unknown argument: %s\n", a);
                return 2;
            }
            if ((spec->cmds & cmd_bit) == 0U) {
                fprintf(stderr, "rotulus: %s is not valid for %s\n", a, implicit ? "rotulus" : opts.cmd);
                return 2;
            }
            const char *val = NULL;
            bool bare_copy =
                spec->id == OPT_COPY && (cmd_bit == CMD_TEXT || (picture && (i + 1 == argc || argv[i + 1][0] == '-')));
            if (bare_copy) {
                opts.copy_text = true;
                continue;
            }
            if (spec->takes_value) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "rotulus: %s requires an argument\n", a);
                    return 2;
                }
                val = argv[++i];
            }
            if (apply_option(spec, val, &opts) != 0) {
                return 2;
            }
            continue;
        }
        if (opts.positional == NULL) {
            opts.positional = a;
            continue;
        }
        if ((cmd_bit & (CMD_RECENT | CMD_CONFIG | CMD_ACTIONS)) && !opts.argument) {
            opts.argument = a;
            continue;
        }
        if ((cmd_bit & (CMD_CONFIG | CMD_ACTIONS)) && !opts.value) {
            opts.value = a;
            continue;
        }
        fprintf(stderr, "rotulus: unexpected argument: %s\n", a);
        return 2;
    }

    if (picture && !resolve_picture(&opts, cmd_bit, implicit)) {
        return 2;
    }
    if ((picture || cmd_bit == CMD_TEXT) && !valid_text_options(&opts, cmd_bit)) {
        fprintf(stderr, "rotulus: invalid text options (see --help)\n");
        return 2;
    }
    if (opts.hide + opts.show + opts.toggle > 1) {
        fprintf(stderr, "rotulus: choose one of --hide, --show and --toggle\n");
        return 2;
    }
    if (opts.foreground && opts.has_duration) {
        fprintf(stderr, "rotulus: --foreground and --duration cannot be used together\n");
        return 2;
    }
    if (opts.output != NULL && strcmp(opts.output, "-") == 0 && opts.print_json) {
        fprintf(stderr, "rotulus: --json cannot share standard output with the image\n");
        return 2;
    }
    *out = opts;
    return 0;
}

static bool read_slurp_pipe(int fd, char *buf, size_t cap, size_t *out_total, bool *out_interrupted,
                            bool *out_overflow) {
    size_t total = 0U;
    int sig_fd = rot_sig_fd();
    for (;;) {
        if (rot_sig_cancel_requested() || rot_sig_finish_requested()) {
            *out_interrupted = true;
            return false;
        }
        if (total + 1U >= cap) {
            *out_overflow = true;
            return false;
        }
        struct pollfd pfds[2] = {0};
        nfds_t nfds = 0U;
        pfds[nfds++] = (struct pollfd){.fd = fd, .events = POLLIN};
        nfds_t sig_idx = (nfds_t)-1;
        if (sig_fd >= 0) {
            sig_idx = nfds;
            pfds[nfds++] = (struct pollfd){.fd = sig_fd, .events = POLLIN};
        }
        int pr = poll(pfds, nfds, -1);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (sig_idx != (nfds_t)-1 && (pfds[sig_idx].revents & POLLIN) != 0) {
            rot_sig_drain();
            if (rot_sig_cancel_requested() || rot_sig_finish_requested()) {
                *out_interrupted = true;
                return false;
            }
        }
        if ((pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            ssize_t n = read(fd, buf + total, cap - 1U - total);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return false;
            }
            if (n == 0) {
                *out_total = total;
                return true;
            }
            total += (size_t)n;
        }
    }
}

rot_slurp_status rot_cli_resolve_slurp(bool snip, const char *boxes, char *buf, size_t cap, rot_rect *out) {
    if (buf == NULL || cap < 2U || out == NULL) {
        return ROT_SLURP_ERROR;
    }
    int pipe_fds[2] = {-1, -1};
    if (pipe(pipe_fds) != 0) {
        return ROT_SLURP_ERROR;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return ROT_SLURP_ERROR;
    }
    if (pid == 0) {
        close(pipe_fds[0]);
        if (dup2(pipe_fds[1], STDOUT_FILENO) < 0) {
            _exit(126);
        }
        close(pipe_fds[1]);
        /* Without boxes slurp still reads its input to the end, which a launcher may never close. */
        int input = !boxes ? open("/dev/null", O_RDONLY) : !strcmp(boxes, "-") ? STDIN_FILENO : open(boxes, O_RDONLY);
        if (input < 0 || dup2(input, STDIN_FILENO) < 0) {
            _exit(126);
        }
        if (input != STDIN_FILENO) {
            close(input);
        }
        if (boxes) {
            execlp("slurp", "slurp", "-r", "-w", "0", "-s", "#00000000", "-f", "%x,%y %wx%h", (char *)NULL);
        } else if (snip) {
            execlp("slurp", "slurp", "-w", "0", "-s", "#00000000", "-f", "%x,%y %wx%h", (char *)NULL);
        } else {
            execlp("slurp", "slurp", "-f", "%x,%y %wx%h", (char *)NULL);
        }
        _exit(errno == ENOENT ? 127 : 126);
    }
    close(pipe_fds[1]);

    size_t total = 0U;
    bool interrupted = false;
    bool overflow = false;
    bool read_ok = read_slurp_pipe(pipe_fds[0], buf, cap, &total, &interrupted, &overflow);
    close(pipe_fds[0]);
    if (interrupted || overflow) {
        (void)kill(pid, SIGTERM);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (interrupted) {
        buf[0] = '\0';
        return ROT_SLURP_CANCELLED;
    }
    if (overflow || !read_ok) {
        buf[0] = '\0';
        return ROT_SLURP_ERROR;
    }
    if (!WIFEXITED(status)) {
        buf[0] = '\0';
        return ROT_SLURP_CANCELLED;
    }
    int code = WEXITSTATUS(status);
    if (code == 127) {
        buf[0] = '\0';
        return ROT_SLURP_NOT_FOUND;
    }
    if (code == 126) {
        buf[0] = '\0';
        return ROT_SLURP_ERROR;
    }
    if (code != 0) {
        buf[0] = '\0';
        return ROT_SLURP_CANCELLED;
    }
    buf[total] = '\0';
    while (total > 0U && (buf[total - 1U] == '\n' || buf[total - 1U] == '\r')) {
        buf[--total] = '\0';
    }
    return rot_cli_parse_geometry(buf, out) ? ROT_SLURP_OK : ROT_SLURP_ERROR;
}

bool rot_cli_mkdir_p(const char *dir) {
    if (dir == NULL || dir[0] == '\0') {
        return false;
    }
    char tmp[4096];
    int n = snprintf(tmp, sizeof tmp, "%s", dir);
    if (n <= 0 || (size_t)n >= sizeof tmp) {
        return false;
    }
    for (char *p = tmp + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                return false;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        return false;
    }
    struct stat st = {0};
    return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
}

bool rot_cli_ensure_parent_dir(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return false;
    }
    char copy[4096];
    int n = snprintf(copy, sizeof copy, "%s", path);
    if (n <= 0 || (size_t)n >= sizeof copy) {
        return false;
    }
    char *slash = strrchr(copy, '/');
    if (slash == NULL || slash == copy) {
        return true;
    }
    *slash = '\0';
    return rot_cli_mkdir_p(copy);
}

bool rot_cli_resolve_cache_dir(char *buf, size_t cap) {
    if (buf == NULL || cap == 0U) {
        return false;
    }
    const char *xdg = getenv("XDG_CACHE_HOME");
    int n = 0;
    if (xdg != NULL && xdg[0] == '/') {
        n = snprintf(buf, cap, "%s/rotulus", xdg);
    } else {
        const char *home = getenv("HOME");
        if (home == NULL || home[0] == '\0') {
            return false;
        }
        n = snprintf(buf, cap, "%s/.cache/rotulus", home);
    }
    return n > 0 && (size_t)n < cap;
}
