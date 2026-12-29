#define _GNU_SOURCE
#include "actions.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "provider_client.h"
#include "wire.h"

enum { MAX_FILE = 64 * 1024, MAX_NAME = 16, MAX_PROGRAM = 24 };

static bool valid_id(const char *id, size_t len) {
    return len && len <= ROT_ACTION_ID && strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789.-") >= len;
}

/* The next id of a list, or NULL at its end. */
static const char *next_id(const char **list, size_t *len) {
    const char *id = *list + strspn(*list, " \t,");
    *len = strcspn(id, " \t,");
    *list = id + *len;
    return *len ? id : NULL;
}

bool rot_actions_listed(const char *enabled, const char *id) {
    size_t len;
    for (const char *item; (item = next_id(&enabled, &len));) {
        if (len == strlen(id) && !memcmp(item, id, len)) {
            return true;
        }
    }
    return false;
}

bool rot_actions_valid_list(const char *enabled) {
    size_t len;
    for (const char *item; (item = next_id(&enabled, &len));) {
        if (!valid_id(item, len)) {
            return false;
        }
    }
    return true;
}

size_t rot_actions_shown(json_t *catalog, const char *enabled, json_t *shown[ROT_ACTIONS_SHOWN]) {
    size_t n = 0, len;
    for (const char *item; n < ROT_ACTIONS_SHOWN && (item = next_id(&enabled, &len));) {
        json_t *action = json_object_getn(catalog, item, len);
        if (action && !(n && shown[0] == action)) {
            shown[n++] = action;
        }
    }
    return n;
}

/* Text that a person reads on a button: LIMIT characters, none of them a control character. */
static bool words(const char *s, size_t limit) {
    size_t n = 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 32 || c == 127 || (c == 0xc2 && (unsigned char)s[1] < 0xa0)) {
            return false;
        }
        n += (c & 0xc0) != 0x80;
    }
    return n && n <= limit;
}

static const char *problem_of(json_t *m, const char *name) {
    const char *id = wire_string(m, "id");
    json_t *argv = json_object_get(m, "argv"), *icon = json_object_get(m, "icon");
    size_t len = strlen(id);
    return strcmp(wire_string(m, "schema"), "rotulus/action-1") ? "schema must be rotulus/action-1"
           : !valid_id(id, len) ? "id needs 1 to 64 lower-case letters, digits, dots or dashes"
           : strncmp(name, id, len) || strcmp(name + len, ".json") ? "the file must be named after its id"
           : !words(wire_string(m, "name"), MAX_NAME)              ? "name needs 1 to 16 characters"
           : !words(wire_string(m, "program"), MAX_PROGRAM)        ? "program needs 1 to 24 characters"
           : icon && !json_is_string(icon)                         ? "icon must be a string"
           : !wire_list(argv) || !json_array_size(argv) || json_array_size(argv) > ROT_ACTION_ARGS
               ? "argv needs 1 to 16 nonempty strings"
               : NULL;
}

static json_t *read_action(const char *path, const char *name, json_t *refused) {
    struct stat st;
    if (!provider_trusted(path, false, refused, path)) {
        return NULL;
    }
    json_error_t error;
    bool small = !stat(path, &st) && st.st_size <= MAX_FILE;
    json_t *m = small ? json_load_file(path, JSON_REJECT_DUPLICATES, &error) : NULL;
    const char *problem = !small ? "must be readable and at most 64 KiB"
                          : !m   ? "is not valid JSON"
                                 : problem_of(m, name);
    if (problem) {
        json_object_set_new(refused, path, json_string(problem));
    } else {
        const char *program = json_string_value(json_array_get(json_object_get(m, "argv"), 0));
        if (provider_trusted(program, false, refused, path)) {
            if (!access(program, X_OK)) {
                json_object_set_new(m, "file", json_string(path));
                return m;
            }
            json_object_set_new(refused, path, json_string("argv[0] is not executable"));
        }
    }
    json_decref(m);
    return NULL;
}

static void scan(json_t *catalog, json_t *refused, const char *data) {
    char dir[PATH_MAX], path[PATH_MAX];
    int n = snprintf(dir, sizeof dir, "%s/rotulus/actions", data);
    if (*data != '/' || n < 0 || (size_t)n >= sizeof dir || (access(dir, F_OK) && errno == ENOENT) ||
        !provider_trusted(dir, true, refused, dir)) {
        return;
    }
    struct dirent **entries = NULL;
    int count = scandir(dir, &entries, NULL, alphasort);
    if (count < 0) {
        json_object_set_new(refused, dir, json_string(strerror(errno)));
    }
    for (int i = 0; i < count; i++) {
        const char *name = entries[i]->d_name;
        size_t len = strlen(name);
        n = snprintf(path, sizeof path, "%s/%s", dir, name);
        if (*name != '.' && len > 5 && !strcmp(name + len - 5, ".json") && n > 0 && (size_t)n < sizeof path) {
            json_t *m = read_action(path, name, refused);
            if (m && json_object_get(catalog, wire_string(m, "id"))) {
                json_object_set_new(refused, path, json_string("an earlier folder has this id"));
            } else if (m) {
                json_object_set(catalog, wire_string(m, "id"), m);
            }
            json_decref(m);
        }
        free(entries[i]);
    }
    free(entries);
}

json_t *rot_actions_find(json_t *refused) {
    json_t *catalog = json_object(), *reasons = refused ? json_incref(refused) : json_object();
    const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME"), *dirs = getenv("XDG_DATA_DIRS");
    if (data && *data == '/') {
        scan(catalog, reasons, data);
    } else if (home) {
        char path[PATH_MAX];
        int n = snprintf(path, sizeof path, "%s/.local/share", home);
        if (n > 0 && (size_t)n < sizeof path) {
            scan(catalog, reasons, path);
        }
    }
    char *list = strdup(dirs && *dirs ? dirs : "/usr/local/share:/usr/share");
    char *cursor = list, *dir;
    while ((dir = strsep(&cursor, ":"))) {
        scan(catalog, reasons, dir);
    }
    free(list);
    json_decref(reasons);
    return catalog;
}
