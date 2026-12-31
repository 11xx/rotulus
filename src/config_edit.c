#define _GNU_SOURCE
#include "config_edit.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cli_opts.h"

typedef struct setting {
    const char *key;
    bool quoted;
} setting;

static const setting settings[] = {
    {.key = "capture.fps"},
    {.key = "capture.copy", .quoted = true},
    {.key = "capture.notify"},
    {.key = "capture.layers", .quoted = true},
    {.key = "overlay.enabled"},
    {.key = "overlay.width"},
    {.key = "overlay.color", .quoted = true},
    {.key = "output.directory", .quoted = true},
    {.key = "output.format", .quoted = true},
    {.key = "output.marks"},
    {.key = "select.tool", .quoted = true},
    {.key = "snip.copy", .quoted = true},
    {.key = "snip.notify"},
    {.key = "interface.motion"},
    {.key = "shelf.enabled"},
    {.key = "shelf.hint"},
    {.key = "shelf.colour", .quoted = true},
    {.key = "shelf.skin", .quoted = true},
    {.key = "shelf.size", .quoted = true},
    {.key = "shelf.place", .quoted = true},
    {.key = "scroll.button", .quoted = true},
    {.key = "scroll.escape"},
    {.key = "scroll.tray"},
    {.key = "text.languages", .quoted = true},
    {.key = "text.provider", .quoted = true},
    {.key = "text.ask_download"},
    {.key = "actions.enabled", .quoted = true},
    {.key = "recent.max_age_hours"},
    {.key = "recent.max_mb"},
};

static const setting *lookup(const char *key) {
    if (!strcmp(key, "shelf.color")) {
        key = "shelf.colour";
    }
    if (!strcmp(key, "shelf.corner")) {
        key = "shelf.place";
    }
    if (strcmp(key, "overlay.colour") == 0) {
        key = "overlay.color";
    }
    if (strcmp(key, "capture.marks") == 0) {
        key = "output.marks";
    }
    for (size_t i = 0; i < sizeof settings / sizeof *settings; i++) {
        if (strcmp(settings[i].key, key) == 0) {
            return &settings[i];
        }
    }
    return NULL;
}

bool rot_config_print(const rot_config *cfg, const char *key) {
    const setting *field = lookup(key);
    if (!field) {
        return false;
    }
    key = field->key;
    if (!strcmp(key, "capture.fps")) {
        printf("%.17g\n", cfg->fps);
    } else if (!strcmp(key, "overlay.enabled")) {
        puts(cfg->overlay_enabled ? "true" : "false");
    } else if (!strcmp(key, "overlay.color")) {
        printf("#%08X\n", cfg->overlay_color_rgba);
    } else if (!strcmp(key, "overlay.width")) {
        printf("%u\n", cfg->overlay_width);
    } else if (!strcmp(key, "output.directory")) {
        puts(cfg->output_dir);
    } else if (!strcmp(key, "output.format")) {
        puts(cfg->format == ROT_FMT_AUTO ? "auto" : cfg->format == ROT_FMT_PNG ? "png" : "jxl");
    } else if (!strcmp(key, "output.marks")) {
        puts(cfg->marks ? "true" : "false");
    } else if (!strcmp(key, "select.tool")) {
        puts(cfg->select_slurp ? "slurp" : "own");
    } else if (!strcmp(key, "capture.copy") || !strcmp(key, "snip.copy")) {
        rot_copy_mode copy = cfg->capture_copy;
        puts(copy == ROT_COPY_AUTO    ? "auto"
             : copy == ROT_COPY_IMAGE ? "image"
             : copy == ROT_COPY_PATH  ? "path"
                                      : "none");
    } else if (!strcmp(key, "interface.motion")) {
        puts(cfg->motion ? "true" : "false");
    } else if (!strcmp(key, "shelf.enabled")) {
        puts(cfg->shelf_enabled ? "true" : "false");
    } else if (!strcmp(key, "shelf.hint")) {
        puts(cfg->shelf_hint ? "true" : "false");
    } else if (!strcmp(key, "shelf.colour")) {
        if (cfg->shelf_colour_rgba) {
            printf("#%06X\n", cfg->shelf_colour_rgba >> 8);
        } else {
            puts("auto");
        }
    } else if (!strcmp(key, "shelf.skin")) {
        puts(cfg->shelf_skin);
    } else if (!strcmp(key, "shelf.size")) {
        puts(cfg->shelf_size);
    } else if (!strcmp(key, "shelf.place")) {
        puts(cfg->shelf_place);
    } else if (!strcmp(key, "scroll.button")) {
        puts(cfg->scroll_button);
    } else if (!strcmp(key, "scroll.escape")) {
        puts(cfg->scroll_escape ? "true" : "false");
    } else if (!strcmp(key, "scroll.tray")) {
        puts(cfg->scroll_tray ? "true" : "false");
    } else if (!strcmp(key, "capture.notify") || !strcmp(key, "snip.notify")) {
        puts(cfg->capture_notify ? "true" : "false");
    } else if (!strcmp(key, "capture.layers")) {
        puts(cfg->layers_excluded ? "exclude" : "include");
    } else if (!strcmp(key, "text.languages")) {
        puts(cfg->text_languages);
    } else if (!strcmp(key, "text.provider")) {
        puts(cfg->text_provider);
    } else if (!strcmp(key, "text.ask_download")) {
        puts(cfg->text_ask_download ? "true" : "false");
    } else if (!strcmp(key, "actions.enabled")) {
        puts(cfg->actions_enabled);
    } else if (!strcmp(key, "recent.max_age_hours")) {
        printf("%u\n", cfg->max_age_hours);
    } else if (!strcmp(key, "recent.max_mb")) {
        printf("%u\n", cfg->max_mb);
    } else {
        return false;
    }
    return true;
}

static void emit_value(FILE *fp, const setting *field, const char *value) {
    if (field->quoted) {
        fputc('"', fp);
    }
    for (; *value; value++) {
        if (*value == '"' || *value == '\\') {
            fputc('\\', fp);
        }
        fputc(*value, fp);
    }
    if (field->quoted) {
        fputc('"', fp);
    }
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) {
        s++;
    }
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) {
        s[--n] = 0;
    }
    return s;
}

static bool rewrite(FILE *in, FILE *out, const setting *field, const char *value) {
    const char *dot = strchr(field->key, '.');
    int section_len = (int)(dot - field->key);
    char section[64] = "";
    bool found = false, inserted = false;
    long section_end = -1;
    char line[1024];
    while (in && fgets(line, sizeof line, in)) {
        char copy[sizeof line];
        memcpy(copy, line, strlen(line) + 1);
        char *start = copy;
        if (!strncmp(copy, "\xef\xbb\xbf", 3)) {
            start += 3;
        }
        rot_config_strip_comment(start);
        char *s = trim(start);
        size_t len = strlen(s);
        if (*s == '[' && s[len - 1] == ']') {
            s[len - 1] = 0;
            if (strlen(trim(s + 1)) >= sizeof section) {
                return false;
            }
            snprintf(section, sizeof section, "%s", trim(s + 1));
        } else {
            char *eq = strchr(s, '=');
            if (eq) {
                *eq = 0;
                char full[1100];
                int n = snprintf(full, sizeof full, "%s.%s", section, trim(s));
                if (n < 0 || (size_t)n >= sizeof full) {
                    return false;
                }
                if (lookup(full) == field) {
                    char *v = trim(eq + 1);
                    fwrite(line, 1, (size_t)(v - copy), out);
                    emit_value(out, field, value);
                    fputs(line + (v - copy) + strlen(v), out);
                    found = true;
                    continue;
                }
            }
        }
        fputs(line, out);
        if (strlen(section) == (size_t)section_len && !strncmp(field->key, section, (size_t)section_len)) {
            section_end = ftell(in);
        }
    }
    if (in && ferror(in)) {
        return false;
    }
    if (!found) {
        if (section_end >= 0) {
            if (fseek(in, section_end, SEEK_SET) || fseek(out, section_end, SEEK_SET)) {
                return false;
            }
            inserted = true;
        } else {
            if (in) {
                fputc('\n', out);
            }
            fprintf(out, "[%.*s]\n", section_len, field->key);
        }
        if (inserted) {
            fputc('\n', out);
        }
        fprintf(out, "%s = ", dot + 1);
        emit_value(out, field, value);
        fputc('\n', out);
        while (inserted && fgets(line, sizeof line, in)) {
            fputs(line, out);
        }
    }
    return (!in || !ferror(in)) && !ferror(out);
}

static bool replace_file(const char *path, const setting *field, const char *value, rot_config *updated) {
    char tmp[4096];
    int n = snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    if (n < 0 || (size_t)n >= sizeof tmp) {
        return false;
    }
    struct stat st = {0};
    FILE *in = rot_config_open(path);
    if (!in && errno != ENOENT) {
        return false;
    }
    bool ok = false;
    int fd = mkostemp(tmp, O_CLOEXEC);
    if (fd < 0) {
        goto done;
    }
    FILE *out = fdopen(fd, "w");
    if (!out) {
        close(fd);
        goto fail;
    }
    ok = (!in || (fstat(fileno(in), &st) == 0 && fchmod(fd, st.st_mode & 0777) == 0)) &&
         rewrite(in, out, field, value) && fflush(out) == 0 && fsync(fd) == 0;
    if (fclose(out) != 0) {
        ok = false;
    }
    rot_config check = {0};
    char error[256] = "";
    if (ok && rot_config_load(tmp, &check, error, sizeof error) != ROT_OK) {
        fprintf(stderr, "rotulus: %s\n", error);
        ok = false;
    }
    if (ok && rename(tmp, path) == 0) {
        *updated = check;
        goto done;
    }
    ok = false;
fail:
    unlink(tmp);
done:
    if (in) {
        fclose(in);
    }
    return ok;
}

bool rot_config_set(const char *override, const char *key, const char *value, rot_config *updated) {
    const setting *field = lookup(key);
    if (!field || strpbrk(value, "\r\n") || (!field->quoted && strpbrk(value, "#\"'\\"))) {
        return false;
    }
    char path[4096];
    bool explicit_path = false;
    if (!rot_config_path(override, path, sizeof path, &explicit_path)) {
        return false;
    }
    char resolved[4096];
    if (!realpath(path, resolved)) {
        struct stat st = {0};
        if (errno != ENOENT || lstat(path, &st) == 0 || errno != ENOENT || !rot_cli_ensure_parent_dir(path)) {
            return false;
        }
        memcpy(resolved, path, strlen(path) + 1);
    }
    char *slash = strrchr(resolved, '/');
    if (slash) {
        *slash = 0;
    }
    int dir = open(slash ? (*resolved ? resolved : "/") : ".", O_DIRECTORY | O_CLOEXEC);
    if (slash) {
        *slash = '/';
    }
    if (dir < 0) {
        return false;
    }
    bool ok = flock(dir, LOCK_EX) == 0 && replace_file(resolved, field, value, updated);
    close(dir);
    return ok;
}
