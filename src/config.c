#define _POSIX_C_SOURCE 200809L

#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "actions.h"
#include "provider_client.h"

rot_config rot_config_default(void) {
    return (rot_config){
        .overlay_enabled = true,
        .overlay_color_rgba = 0xF6C177FFU,
        .overlay_width = 4U,
        .output_dir = "",
        .format = ROT_FMT_AUTO,
        .copy = ROT_COPY_PATH,
        .notify = true,
        .marks = true,
        .snip_copy = ROT_COPY_IMAGE,
        .snip_notify = true,
        .capture_copy = ROT_COPY_AUTO,
        .capture_notify = true,
        .motion = true,
        .shelf_enabled = true,
        .shelf_hint = true,
        .shelf_skin = "spines",
        .shelf_size = "medium",
        .shelf_place = "bottom-right",
        .scroll_button = "box",
        .scroll_escape = true,
        .scroll_tray = true,
        .text_ask_download = true,
        .max_age_hours = 24,
        .max_mb = 500,
    };
}

bool rot_parse_hex_rgba(const char *hex, uint32_t *out_rgba) {
    if (hex == NULL || out_rgba == NULL) {
        return false;
    }
    if (hex[0] == '#') {
        hex += 1;
    }
    size_t len = strlen(hex);
    if (len != 6U && len != 8U) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        if (!isxdigit((unsigned char)hex[i])) {
            return false;
        }
    }
    errno = 0;
    char *end = NULL;
    unsigned long val = strtoul(hex, &end, 16);
    if (errno != 0 || end == NULL || *end != '\0') {
        return false;
    }
    *out_rgba = (len == 6U) ? (((uint32_t)val << 8U) | 0xFFU) : (uint32_t)val;
    return true;
}

bool rot_parse_overlay_width(const char *s, uint32_t *out_width) {
    if (s == NULL || out_width == NULL || s[0] == '\0' || !isdigit((unsigned char)s[0])) {
        return false;
    }
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < 1 || v > 64) {
        return false;
    }
    *out_width = (uint32_t)v;
    return true;
}

void rot_default_config_path(char *buf, size_t cap) {
    bool explicit_path = false;
    if (!rot_config_path(NULL, buf, cap, &explicit_path) && cap) {
        buf[0] = '\0';
    }
}

static char *trim_ws(char *s) {
    while (*s != '\0' && isspace((unsigned char)*s)) {
        s += 1;
    }
    size_t len = strlen(s);
    while (len > 0U && isspace((unsigned char)s[len - 1U])) {
        s[len - 1U] = '\0';
        len -= 1U;
    }
    return s;
}

static bool parse_bool_val(const char *v, bool *out) {
    if (strcmp(v, "true") == 0) {
        *out = true;
        return true;
    }
    if (strcmp(v, "false") == 0) {
        *out = false;
        return true;
    }
    return false;
}

static bool unquote_value(char *s) {
    size_t len = strlen(s);
    if (len == 0U || (s[0] != '"' && s[0] != '\'')) {
        return true;
    }
    char q = s[0];
    if (len < 2U || s[len - 1U] != q) {
        return false;
    }
    if (q == '\'') {
        for (size_t i = 1U; i + 1U < len; ++i) {
            if (s[i] == '\'') {
                return false;
            }
        }
        memmove(s, s + 1, len - 2U);
        s[len - 2U] = '\0';
        return true;
    }
    size_t w = 0U;
    for (size_t i = 1U; i + 1U < len; ++i) {
        char c = s[i];
        if (c == '"') {
            return false;
        }
        if (c == '\\') {
            i += 1U;
            if (i + 1U >= len) {
                return false;
            }
            if (s[i] == '"' || s[i] == '\\') {
                c = s[i];
            } else if (s[i] == 'n') {
                c = '\n';
            } else if (s[i] == 't') {
                c = '\t';
            } else if (s[i] == 'r') {
                c = '\r';
            } else {
                return false;
            }
        }
        s[w++] = c;
    }
    s[w] = '\0';
    return true;
}

static void set_err(char *err_buf, size_t err_cap, const char *prefix, const char *arg) {
    if (err_buf != NULL && err_cap > 0U) {
        snprintf(err_buf, err_cap, "%s: %s", prefix, arg);
    }
}

static bool apply_capture_kv(rot_config *cfg, const char *key, const char *val, char *err_buf, size_t err_cap) {
    if (!strcmp(key, "copy")) {
        if (!rot_parse_copy(val, &cfg->capture_copy)) {
            set_err(err_buf, err_cap, "invalid capture.copy (auto, image, path or none)", val);
            return false;
        }
        return true;
    }
    if (!strcmp(key, "notify")) {
        if (!parse_bool_val(val, &cfg->capture_notify)) {
            set_err(err_buf, err_cap, "invalid capture.notify (true or false)", val);
            return false;
        }
        return true;
    }
    if (!strcmp(key, "layers")) {
        if (!rot_parse_layers(val, &cfg->layers_excluded)) {
            set_err(err_buf, err_cap, "invalid capture.layers (include or exclude)", val);
            return false;
        }
        return true;
    }
    if (strcmp(key, "fps") == 0) {
        errno = 0;
        char *end = NULL;
        double v = strtod(val, &end);
        if (errno != 0 || end == val || *end != '\0' || !isfinite(v) || v < 0.0) {
            set_err(err_buf, err_cap, "invalid capture.fps", val);
            return false;
        }
        cfg->fps = v;
        return true;
    }
    if (strcmp(key, "marks") == 0) {
        if (!parse_bool_val(val, &cfg->marks)) {
            set_err(err_buf, err_cap, "invalid capture.marks", val);
            return false;
        }
        return true;
    }
    if (!strcmp(key, "confidence") || !strcmp(key, "min_shift") || !strcmp(key, "mask_cursor") ||
        !strcmp(key, "polarity") || !strcmp(key, "storage") || !strcmp(key, "memory_limit_mib")) {
        return true;
    }
    fprintf(stderr, "rotulus: warning: unknown configuration key capture.%s\n", key);
    return true;
}

static bool apply_overlay_kv(rot_config *cfg, const char *key, const char *val, char *err_buf, size_t err_cap) {
    if (strcmp(key, "enabled") == 0) {
        if (!parse_bool_val(val, &cfg->overlay_enabled)) {
            set_err(err_buf, err_cap, "invalid overlay.enabled", val);
            return false;
        }
        return true;
    }
    if (strcmp(key, "color") == 0 || strcmp(key, "colour") == 0) {
        if (!rot_parse_hex_rgba(val, &cfg->overlay_color_rgba)) {
            set_err(err_buf, err_cap, "invalid overlay.color", val);
            return false;
        }
        return true;
    }
    if (strcmp(key, "width") == 0) {
        if (!rot_parse_overlay_width(val, &cfg->overlay_width)) {
            set_err(err_buf, err_cap, "invalid overlay.width", val);
            return false;
        }
        return true;
    }
    fprintf(stderr, "rotulus: warning: unknown configuration key overlay.%s\n", key);
    return true;
}

bool rot_parse_layers(const char *value, bool *excluded) {
    *excluded = !strcmp(value, "exclude");
    return *excluded || !strcmp(value, "include");
}

static const char *const corners[] = {"top-left", "top-right", "bottom-left", "bottom-right"};

/* Reads a share of at most one decimal. */
static bool parse_share(const char **at, float *out) {
    char *end = NULL;
    if (!isdigit((unsigned char)**at)) {
        return false;
    }
    errno = 0;
    float v = strtof(*at, &end);
    if (errno || end != *at + strspn(*at, "0123456789.") || *end != '%' || v > 100) {
        return false;
    }
    *out = roundf(v * 10) / 1000;
    *at = end + 1;
    return true;
}

bool rot_parse_spot(const char *value, rot_spot *out) {
    for (int i = 0; i < 4; i++) {
        if (!strcmp(value, corners[i])) {
            *out = (rot_spot){.across = (float)(i % 2), .down = (float)(i / 2)};
            return true;
        }
    }
    rot_spot place;
    if (!parse_share(&value, &place.across) || *value != ' ') {
        return false;
    }
    value += strspn(value, " ");
    if (!parse_share(&value, &place.down) || *value) {
        return false;
    }
    *out = place;
    return true;
}

void rot_print_spot(rot_spot place, char out[ROT_SPOT_TEXT]) {
    unsigned across = (unsigned)lroundf(fminf(1, fmaxf(0, place.across)) * 1000);
    unsigned down = (unsigned)lroundf(fminf(1, fmaxf(0, place.down)) * 1000);
    if (across % 1000 == 0 && down % 1000 == 0) {
        snprintf(out, ROT_SPOT_TEXT, "%s", corners[across / 1000 + 2 * (down / 1000)]);
    } else {
        snprintf(out, ROT_SPOT_TEXT, "%u.%u%% %u.%u%%", across / 10 % 1000, across % 10, down / 10 % 1000, down % 10);
    }
}

bool rot_parse_copy(const char *value, rot_copy_mode *out) {
    if (!strcmp(value, "auto")) {
        *out = ROT_COPY_AUTO;
    } else if (strcmp(value, "image") == 0) {
        *out = ROT_COPY_IMAGE;
    } else if (strcmp(value, "path") == 0) {
        *out = ROT_COPY_PATH;
    } else if (strcmp(value, "none") == 0) {
        *out = ROT_COPY_NONE;
    } else {
        return false;
    }
    return true;
}

static bool parse_limit(const char *val, uint32_t *out) {
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(val, &end, 10);
    if (!isdigit((unsigned char)*val) || errno || *end || v == 0 || v > UINT32_MAX) {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static bool apply_output_kv(rot_config *cfg, const char *key, const char *val, char *err_buf, size_t err_cap) {
    if (strcmp(key, "directory") == 0) {
        int n = snprintf(cfg->output_dir, sizeof cfg->output_dir, "%s", val);
        if (n < 0 || (size_t)n >= sizeof cfg->output_dir) {
            set_err(err_buf, err_cap, "output.directory too long", val);
            return false;
        }
        return true;
    }
    if (strcmp(key, "format") == 0) {
        if (strcmp(val, "auto") == 0) {
            cfg->format = ROT_FMT_AUTO;
        } else if (strcmp(val, "png") == 0) {
            cfg->format = ROT_FMT_PNG;
        } else if (strcmp(val, "jxl") == 0) {
            cfg->format = ROT_FMT_JXL;
        } else {
            set_err(err_buf, err_cap, "unknown output.format", val);
            return false;
        }
        return true;
    }
    if (strcmp(key, "copy") == 0) {
        if (!rot_parse_copy(val, &cfg->copy)) {
            set_err(err_buf, err_cap, "unknown output.copy", val);
            return false;
        }
        return true;
    }
    if (strcmp(key, "notify") == 0) {
        if (!parse_bool_val(val, &cfg->notify)) {
            set_err(err_buf, err_cap, "invalid output.notify", val);
            return false;
        }
        return true;
    }
    if (strcmp(key, "marks") == 0) {
        if (!parse_bool_val(val, &cfg->marks)) {
            set_err(err_buf, err_cap, "invalid output.marks", val);
            return false;
        }
        return true;
    }
    fprintf(stderr, "rotulus: warning: unknown configuration key output.%s\n", key);
    return true;
}

static bool apply_kv(rot_config *cfg, const char *section, const char *key, char *val, char *err_buf, size_t err_cap) {
    if (!unquote_value(val)) {
        set_err(err_buf, err_cap, "malformed quoted value", key);
        return false;
    }
    if (strcmp(section, "capture") == 0) {
        return apply_capture_kv(cfg, key, val, err_buf, err_cap);
    }
    if (strcmp(section, "overlay") == 0) {
        return apply_overlay_kv(cfg, key, val, err_buf, err_cap);
    }
    if (strcmp(section, "output") == 0) {
        return apply_output_kv(cfg, key, val, err_buf, err_cap);
    }
    if (!strcmp(section, "interface") && !strcmp(key, "motion")) {
        if (!parse_bool_val(val, &cfg->motion)) {
            set_err(err_buf, err_cap, "invalid interface.motion (true or false)", val);
            return false;
        }
        return true;
    }
    if (!strcmp(section, "shelf")) {
        if (!strcmp(key, "enabled")) {
            if (!parse_bool_val(val, &cfg->shelf_enabled)) {
                set_err(err_buf, err_cap, "invalid shelf.enabled (true or false)", val);
                return false;
            }
            return true;
        }
        if (!strcmp(key, "hint")) {
            if (!parse_bool_val(val, &cfg->shelf_hint)) {
                set_err(err_buf, err_cap, "invalid shelf.hint (true or false)", val);
                return false;
            }
            return true;
        }
        if (!strcmp(key, "colour") || !strcmp(key, "color")) {
            if (!strcmp(val, "auto")) {
                cfg->shelf_colour_rgba = 0;
            } else if (*val != '#' || strlen(val) != 7 || !rot_parse_hex_rgba(val, &cfg->shelf_colour_rgba)) {
                set_err(err_buf, err_cap, "invalid shelf.colour (auto or #RRGGBB)", val);
                return false;
            }
            return true;
        }
        if (!strcmp(key, "skin")) {
            if (strcmp(val, "spines") && strcmp(val, "pills") && strcmp(val, "one-bit") && strcmp(val, "roll") &&
                strcmp(val, "liquid-glass") && strcmp(val, "water")) {
                set_err(err_buf, err_cap, "invalid shelf.skin", val);
                return false;
            }
            memcpy(cfg->shelf_skin, val, strlen(val) + 1);
            return true;
        }
        if (!strcmp(key, "size")) {
            if (strcmp(val, "small") && strcmp(val, "medium") && strcmp(val, "large")) {
                set_err(err_buf, err_cap, "invalid shelf.size (small, medium or large)", val);
                return false;
            }
            memcpy(cfg->shelf_size, val, strlen(val) + 1);
            return true;
        }
        if (!strcmp(key, "place") || !strcmp(key, "corner")) {
            rot_spot spot;
            if (!rot_parse_spot(val, &spot)) {
                set_err(err_buf, err_cap, "invalid shelf.place (a corner or a place such as 62% 100%)", val);
                return false;
            }
            rot_print_spot(spot, cfg->shelf_place);
            return true;
        }
    }
    if (!strcmp(section, "scroll") && (!strcmp(key, "escape") || !strcmp(key, "tray"))) {
        bool escape = !strcmp(key, "escape");
        if (!parse_bool_val(val, escape ? &cfg->scroll_escape : &cfg->scroll_tray)) {
            set_err(err_buf, err_cap,
                    escape ? "invalid scroll.escape (true or false)" : "invalid scroll.tray (true or false)", val);
            return false;
        }
        return true;
    }
    if (!strcmp(section, "scroll") && !strcmp(key, "button")) {
        rot_spot place;
        if (!strcmp(val, "box")) {
            memcpy(cfg->scroll_button, val, sizeof "box");
        } else if (rot_parse_spot(val, &place)) {
            rot_print_spot(place, cfg->scroll_button);
        } else {
            set_err(err_buf, err_cap, "invalid scroll.button (box, a corner or a place such as 50% 90%)", val);
            return false;
        }
        return true;
    }
    if (!strcmp(section, "text")) {
        if (!strcmp(key, "languages")) {
            json_t *tags = provider_languages(val);
            if (!tags || strlen(val) >= sizeof cfg->text_languages) {
                json_decref(tags);
                set_err(err_buf, err_cap, "invalid text.languages (comma-separated tags)", val);
                return false;
            }
            json_decref(tags);
            memcpy(cfg->text_languages, val, strlen(val) + 1);
            return true;
        }
        if (!strcmp(key, "provider")) {
            if (strlen(val) >= sizeof cfg->text_provider || !provider_valid_pin(val)) {
                set_err(err_buf, err_cap, "invalid text.provider (ID/VARIANT)", val);
                return false;
            }
            memcpy(cfg->text_provider, val, strlen(val) + 1);
            return true;
        }
        if (!strcmp(key, "ask_download")) {
            if (!parse_bool_val(val, &cfg->text_ask_download)) {
                set_err(err_buf, err_cap, "invalid text.ask_download (true or false)", val);
                return false;
            }
            return true;
        }
    }
    if (!strcmp(section, "actions") && !strcmp(key, "enabled")) {
        if (strlen(val) >= sizeof cfg->actions_enabled || !rot_actions_valid_list(val)) {
            set_err(err_buf, err_cap, "invalid actions.enabled (comma-separated ids)", val);
            return false;
        }
        memcpy(cfg->actions_enabled, val, strlen(val) + 1);
        return true;
    }
    if (!strcmp(section, "select") && !strcmp(key, "tool")) {
        if (strcmp(val, "own") && strcmp(val, "slurp")) {
            set_err(err_buf, err_cap, "invalid select.tool (own or slurp)", val);
            return false;
        }
        cfg->select_slurp = !strcmp(val, "slurp");
        return true;
    }
    if (strcmp(section, "snip") == 0) {
        if (strcmp(key, "copy") == 0 && !rot_parse_copy(val, &cfg->snip_copy)) {
            set_err(err_buf, err_cap, "invalid snip.copy (auto, image, path or none)", val);
            return false;
        }
        if (strcmp(key, "notify") == 0 && !parse_bool_val(val, &cfg->snip_notify)) {
            set_err(err_buf, err_cap, "invalid snip.notify (true or false)", val);
            return false;
        }
        if (!strcmp(key, "copy") || !strcmp(key, "notify")) {
            return true;
        }
    }
    if (strcmp(section, "recent") == 0) {
        if (strcmp(key, "max_age_hours") == 0 && !parse_limit(val, &cfg->max_age_hours)) {
            set_err(err_buf, err_cap, "invalid recent.max_age_hours (positive integer)", val);
            return false;
        }
        if (strcmp(key, "max_mb") == 0 && !parse_limit(val, &cfg->max_mb)) {
            set_err(err_buf, err_cap, "invalid recent.max_mb (positive integer)", val);
            return false;
        }
        if (!strcmp(key, "max_mb") || !strcmp(key, "max_age_hours")) {
            return true;
        }
    }
    fprintf(stderr, "rotulus: warning: unknown configuration key %s.%s\n", section, key);
    return true;
}

bool rot_config_apply(rot_config *cfg, const char *name, char *value) {
    char section[16];
    size_t n = strcspn(name, ".");
    if (!name[n] || n >= sizeof section) {
        return false;
    }
    memcpy(section, name, n);
    section[n] = 0;
    return apply_kv(cfg, section, name + n + 1, value, NULL, 0);
}

void rot_config_strip_comment(char *line) {
    char quote = '\0';
    bool escape = false;
    for (char *p = line; *p != '\0'; ++p) {
        if (quote == '"') {
            if (escape) {
                escape = false;
            } else if (*p == '\\') {
                escape = true;
            } else if (*p == '"') {
                quote = '\0';
            }
        } else if (quote == '\'') {
            if (*p == '\'') {
                quote = '\0';
            }
        } else if (*p == '"' || *p == '\'') {
            quote = *p;
        } else if (*p == '#') {
            *p = '\0';
            return;
        }
    }
}

bool rot_config_path(const char *path_override, char *path, size_t cap, bool *out_explicit) {
    if (path_override != NULL) {
        int n = snprintf(path, cap, "%s", path_override);
        *out_explicit = true;
        return n > 0 && (size_t)n < cap;
    }
    const char *env_cfg = getenv("ROTULUS_CONFIG");
    if (env_cfg != NULL && env_cfg[0] != '\0') {
        int n = snprintf(path, cap, "%s", env_cfg);
        *out_explicit = true;
        return n > 0 && (size_t)n < cap;
    }
    *out_explicit = false;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    int n = xdg && *xdg ? snprintf(path, cap, "%s/rotulus/config.toml", xdg)
                        : snprintf(path, cap, "%s/.config/rotulus/config.toml", home ? home : ".");
    return n > 0 && (size_t)n < cap;
}

FILE *rot_config_open(const char *path) {
    /* Opening a named pipe in the usual way waits for a writer. */
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        return NULL;
    }
    struct stat st = {0};
    FILE *fp = NULL;
    if (fstat(fd, &st) == 0) {
        errno = EINVAL;
        fp = S_ISREG(st.st_mode) ? fdopen(fd, "r") : NULL;
    }
    if (fp == NULL) {
        int err = errno;
        close(fd);
        errno = err;
    }
    return fp;
}

rot_status rot_config_load(const char *path_override, rot_config *out, char *err_buf, size_t err_cap) {
    if (out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_config cfg = rot_config_default();
    char path[4096];
    bool explicit_path = false;
    if (!rot_config_path(path_override, path, sizeof path, &explicit_path)) {
        set_err(err_buf, err_cap, "invalid config path",
                path_override != NULL && *path_override ? path_override : "empty");
        return ROT_ERR_INVALID_ARG;
    }
    FILE *fp = rot_config_open(path);
    if (fp == NULL) {
        if (errno == ENOENT && !explicit_path) {
            *out = cfg;
            return ROT_OK;
        }
        set_err(err_buf, err_cap, errno == EINVAL ? "config path is not a regular file" : "could not open", path);
        return ROT_ERR_IO;
    }

    char section[64] = "";
    char line[1024];
    bool first_line = true;
    bool copy_set = false, notify_set = false;
    while (fgets(line, (int)sizeof line, fp) != NULL) {
        size_t raw_len = strlen(line);
        if (raw_len == sizeof line - 1U && line[raw_len - 1U] != '\n') {
            int next = fgetc(fp);
            if (next != EOF) {
                fclose(fp);
                set_err(err_buf, err_cap, "config line too long", path);
                return ROT_ERR_INVALID_ARG;
            }
        }
        char *cursor = line;
        if (first_line && raw_len >= 3U && (unsigned char)cursor[0] == 0xEFU && (unsigned char)cursor[1] == 0xBBU &&
            (unsigned char)cursor[2] == 0xBFU) {
            cursor += 3;
        }
        first_line = false;
        rot_config_strip_comment(cursor);
        char *trimmed = trim_ws(cursor);
        if (trimmed[0] == '\0') {
            continue;
        }
        size_t len = strlen(trimmed);
        if (trimmed[0] == '[' && trimmed[len - 1U] == ']') {
            trimmed[len - 1U] = '\0';
            int sn = snprintf(section, sizeof section, "%s", trim_ws(trimmed + 1));
            if (sn <= 0 || (size_t)sn >= sizeof section) {
                fclose(fp);
                set_err(err_buf, err_cap, "configuration section too long", trimmed + 1);
                return ROT_ERR_INVALID_ARG;
            }
            continue;
        }
        char *eq = strchr(trimmed, '=');
        if (eq == NULL) {
            fclose(fp);
            set_err(err_buf, err_cap, "malformed config line", trimmed);
            return ROT_ERR_INVALID_ARG;
        }
        *eq = '\0';
        char *key = trim_ws(trimmed);
        char *val = trim_ws(eq + 1);
        if (!apply_kv(&cfg, section, key, val, err_buf, err_cap)) {
            fclose(fp);
            return ROT_ERR_INVALID_ARG;
        }
        if (!strcmp(section, "capture")) {
            copy_set |= !strcmp(key, "copy");
            notify_set |= !strcmp(key, "notify");
        } else if (!strcmp(section, "snip")) {
            if (!copy_set && !strcmp(key, "copy")) {
                cfg.capture_copy = cfg.snip_copy;
            }
            if (!notify_set && !strcmp(key, "notify")) {
                cfg.capture_notify = cfg.snip_notify;
            }
        }
    }
    if (ferror(fp) != 0) {
        fclose(fp);
        set_err(err_buf, err_cap, "failed reading", path);
        return ROT_ERR_IO;
    }
    fclose(fp);
    *out = cfg;
    return ROT_OK;
}
