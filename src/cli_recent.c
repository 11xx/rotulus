#define _GNU_SOURCE
#include "cli_recent.h"

#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

#include "cli_output.h"
#include "clipboard.h"

static bool outside_store(const rot_item *item, const char *path) {
    char parent[4096], resolved[4096], root[4096];
    memcpy(parent, path, strlen(path) + 1);
    char *slash = strrchr(parent, '/');
    if (slash) {
        slash[1] = 0;
    }
    if (!realpath(slash ? parent : ".", resolved) || !realpath(item->path, root)) {
        return false;
    }
    /* Strip the file and ID components from the canonical source path. */
    for (int i = 0; i < 2; i++) {
        slash = strrchr(root, '/');
        if (!slash) {
            return false;
        }
        *slash = 0;
    }
    size_t len = strlen(root);
    return strncmp(root, resolved, len) != 0 || (resolved[len] && resolved[len] != '/');
}

static bool save_image(const rot_config *cfg, const rot_item *item, const char *target, char *path) {
    rot_picture *picture = NULL;
    rot_row_source src = {0};
    if (rot_picture_open(item->path, &picture, &src) != ROT_OK) {
        return false;
    }
    rot_image_format fmt = rot_picture_format(target, target ? ROT_FMT_AUTO : cfg->format, &src);
    bool ok = false;
    if (!target) {
        if (rot_cli_reserve_output_path(cfg->output_dir, rot_item_string(item, "kind"),
                                        fmt == ROT_FMT_PNG ? "png" : "jxl", path, 4096) != ROT_OK) {
            goto done;
        }
    } else {
        int n = snprintf(path, 4096, "%s", target);
        if (n <= 0 || n >= 4096 || !strcmp(target, "-") || !rot_cli_ensure_parent_dir(path)) {
            goto done;
        }
    }
    ok = outside_store(item, path) && rot_picture_write(path, fmt, &src) == ROT_OK;
    if (!ok && !target) {
        unlink(path);
    }
done:
    rot_picture_close(picture);
    return ok;
}

bool rot_recent_save(const rot_config *cfg, rot_item *item, const char *target) {
    char path[4096], resolved[4096];
    if (!save_image(cfg, item, target, path) || !realpath(path, resolved)) {
        return false;
    }
    rot_store store = {0};
    if (!rot_store_open(&store, cfg)) {
        return false;
    }
    rot_item *current = rot_store_find(&store, item->id);
    bool ok = current && rot_store_update(&store, current, "saved_path", json_string(resolved));
    if (ok) {
        json_decref(item->record);
        item->record = json_incref(current->record);
    }
    rot_store_close(&store);
    return ok;
}

static bool list_items(rot_store *store, bool json, bool clear) {
    if (!clear && flock(store->lock, LOCK_UN) != 0) {
        return false;
    }
    bool first = true;
    if (json) {
        putchar('[');
    }
    for (size_t i = 0; i < store->count; i++) {
        rot_item *item = &store->items[i];
        if (item->hidden) {
            continue;
        }
        if (clear && !rot_store_remove(store, item)) {
            return false;
        }
        if (json) {
            if (!first) {
                putchar(',');
            }
            if (json_dumpf(item->record, stdout, JSON_COMPACT) != 0) {
                return false;
            }
            first = false;
        } else if (!clear) {
            printf("%s\t%s\t%s\n", item->id, rot_item_string(item, "kind"), item->path);
        }
    }
    if (json) {
        puts("]");
    }
    return true;
}

static bool action(rot_store *store, const rot_config *cfg, const rot_cli_opts *opts, rot_item *item) {
    const char *op = opts->positional;
    if (!strcmp(op, "protect")) {
        return rot_store_update(store, item, "keep_until", json_integer(store->now + ROT_KEEP_MS));
    }
    if (!strcmp(op, "remove")) {
        return rot_store_remove(store, item);
    }
    if (!strcmp(op, "path")) {
        return true;
    }
    if (strcmp(op, "copy") && strcmp(op, "save")) {
        return false;
    }
    if (flock(store->lock, LOCK_UN) != 0) {
        return false;
    }
    if (!strcmp(op, "copy")) {
        return rot_clipboard_copy(item, ROT_COPY_IMAGE, false);
    }
    return rot_recent_save(cfg, item, opts->output);
}

int rot_cmd_recent(const rot_cli_opts *opts, const rot_config *cfg) {
    const char *op = opts->positional;
    bool all = op && (!strcmp(op, "list") || !strcmp(op, "clear"));
    if (!op || all != (opts->argument == NULL) || (opts->output && strcmp(op, "save"))) {
        fprintf(stderr, "rotulus: expected recent list|clear or recent path|copy|save|remove|protect ID\n");
        return 2;
    }
    rot_store store = {0};
    if (!rot_store_open(&store, cfg)) {
        fprintf(stderr, "rotulus: cannot open recent store (requires a private, owned directory)\n");
        return 2;
    }
    bool ok = false;
    if (all) {
        ok = list_items(&store, opts->print_json, !strcmp(op, "clear"));
    } else {
        rot_item *item = rot_store_find(&store, opts->argument);
        if (item && action(&store, cfg, opts, item)) {
            ok = true;
            if (opts->print_json) {
                ok = json_dumpf(item->record, stdout, JSON_COMPACT) == 0;
                putchar('\n');
            } else if (!strcmp(op, "path")) {
                puts(item->path);
            } else if (!strcmp(op, "save")) {
                puts(rot_item_string(item, "saved_path"));
            }
        }
    }
    rot_store_close(&store);
    if (!ok) {
        fprintf(stderr, "rotulus: recent %s failed (check item and arguments)\n", op);
    }
    return ok && fflush(stdout) == 0 && !ferror(stdout) ? 0 : 2;
}
