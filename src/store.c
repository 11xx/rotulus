#define _GNU_SOURCE
#include "store.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <openssl/evp.h>
#include "cli_opts.h"
#include "cli_signals.h"
#include "session.h"

static bool join(char path[4096], const char *dir, const char *name) {
    int n = snprintf(path, 4096, "%s/%s", dir, name);
    return n > 0 && n < 4096;
}

static bool store_root(char root[4096]) {
    char parent[4096];
    return rot_cli_resolve_cache_dir(parent, sizeof parent) && parent[0] == '/' && join(root, parent, "recent");
}

static bool directory_ok(const char *path, bool private) {
    struct stat st = {0};
    return lstat(path, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid() &&
           (private ? (st.st_mode & 0777) == 0700 : (st.st_mode & 0022) == 0);
}

static int lock_root(char root[4096]) {
    char parent[4096];
    if (!store_root(root) || !rot_cli_resolve_cache_dir(parent, sizeof parent) || !rot_cli_mkdir_p(parent) ||
        !directory_ok(parent, false) || (mkdir(root, 0700) != 0 && errno != EEXIST) || !directory_ok(root, true)) {
        return -1;
    }
    int fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd >= 0 && flock(fd, LOCK_EX) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool walk(const char *path, uint64_t *size) {
    struct stat st = {0};
    if (lstat(path, &st) != 0) {
        return false;
    }
    if (!S_ISDIR(st.st_mode)) {
        if (!size) {
            return unlink(path) == 0;
        }
        if (st.st_size < 0 || (uint64_t)st.st_size > UINT64_MAX - *size) {
            return false;
        }
        *size += (uint64_t)st.st_size;
        return true;
    }
    DIR *dir = opendir(path);
    if (!dir) {
        return false;
    }
    bool ok = true;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            ok = errno == 0;
            break;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) {
            continue;
        }
        char child[4096];
        if (!join(child, path, entry->d_name) || !walk(child, size)) {
            ok = false;
            break;
        }
    }
    closedir(dir);
    return ok && (size || rmdir(path) == 0);
}

static bool valid_id(const char *name) {
    return strlen(name) == ROT_ID_LEN && strspn(name, "0123456789") == ROT_ID_LEN;
}

const char *rot_item_string(const rot_item *item, const char *key) {
    json_object *val = json_object_object_get(item->record, key);
    return json_object_is_type(val, json_type_string) ? json_object_get_string(val) : "";
}

static int64_t number(const rot_item *item, const char *key) {
    return json_object_get_int64(json_object_object_get(item->record, key));
}

static bool read_item(const char *dir, const char *id, rot_item *item) {
    char path[4096];
    if (!directory_ok(dir, true) || !join(path, dir, "item.json")) {
        return false;
    }
    struct stat st = {0};
    if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 65536) {
        return false;
    }
    item->record = json_object_from_file(path);
    if (!item->record) {
        return false;
    }
    const char *file = rot_item_string(item, "file");
    if (strcmp(rot_item_string(item, "schema"), "rotulus/item-1") || strcmp(rot_item_string(item, "id"), id) ||
        strncmp(file, "rotulus-", 8) || strchr(file, '/') || !join(item->path, dir, file) ||
        lstat(item->path, &st) != 0 || !S_ISREG(st.st_mode) || !walk(dir, &item->size)) {
        json_object_put(item->record);
        return false;
    }
    memcpy(item->id, id, sizeof item->id);
    return true;
}

static bool write_record(const char *dir, json_object *record) {
    char path[4096], tmp[4096];
    if (!join(path, dir, "item.json") || !join(tmp, dir, ".item-XXXXXX")) {
        return false;
    }
    int fd = mkstemp(tmp);
    if (fd < 0) {
        return false;
    }
    bool ok = json_object_to_fd(fd, record, JSON_C_TO_STRING_PLAIN) == 0;
    if (close(fd) != 0 || !ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

bool rot_store_update(rot_store *store, rot_item *item, const char *key, json_object *value) {
    char dir[4096];
    if (!value || json_object_object_add(item->record, key, value) != 0) {
        json_object_put(value);
        return false;
    }
    return join(dir, store->root, item->id) && write_record(dir, item->record);
}

static bool protected_item(const rot_store *store, const rot_item *item) {
    int64_t until = number(item, "keep_until");
    return until > store->now && until - store->now <= ROT_KEEP_MS;
}

bool rot_store_remove(rot_store *store, rot_item *item) {
    if (protected_item(store, item)) {
        if (!rot_store_update(store, item, "removed", json_object_new_boolean(true))) {
            return false;
        }
        item->hidden = true;
        return true;
    }
    char dir[4096], trash[4096];
    if (!join(dir, store->root, item->id) || !join(trash, store->root, ".discard") || rename(dir, trash) != 0) {
        return false;
    }
    item->hidden = true;
    item->size = 0;
    if (!walk(trash, NULL)) {
        fprintf(stderr, "rotulus: discarded files await cleanup\n");
    }
    return true;
}

static bool recover(const char *path, const char *name) {
    if (!strcmp(name, ".discard")) {
        return walk(path, NULL);
    }
    if (strncmp(name, ".pending-", 9) || !valid_id(name + 9)) {
        return true;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (fd < 0) {
        return false;
    }
    bool ok = flock(fd, LOCK_EX | LOCK_NB) == 0 ? walk(path, NULL) : errno == EWOULDBLOCK;
    close(fd);
    return ok;
}

static int newest_first(const void *a, const void *b) {
    const rot_item *left = a, *right = b;
    return strcmp(right->id, left->id);
}

static bool scan(rot_store *store) {
    DIR *dir = opendir(store->root);
    if (!dir) {
        return false;
    }
    bool ok = false;
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            ok = errno == 0;
            break;
        }
        const char *name = entry->d_name;
        char path[4096];
        if (!join(path, store->root, name)) {
            break;
        }
        if (!valid_id(name)) {
            if (!recover(path, name)) {
                break;
            }
            continue;
        }
        rot_item *items = reallocarray(store->items, store->count + 1, sizeof *items);
        if (!items) {
            break;
        }
        store->items = items;
        rot_item *item = &items[store->count];
        *item = (rot_item){0};
        if (!read_item(path, name, item)) {
            break;
        }
        store->count++;
    }
    closedir(dir);
    if (store->count > 1) {
        qsort(store->items, store->count, sizeof *store->items, newest_first);
    }
    return ok;
}

static bool prune(rot_store *store, const rot_config *cfg) {
    int64_t cutoff = store->now - (int64_t)cfg->max_age_hours * 3600000;
    uint64_t limit = (uint64_t)cfg->max_mb * 1000000;
    uint64_t total = 0;
    rot_item *newest = NULL;
    for (size_t i = 0; i < store->count; i++) {
        rot_item *item = &store->items[i];
        if (!item->size) {
            continue;
        }
        item->hidden = number(item, "created_at") <= cutoff || number(item, "removed") != 0;
        if (item->hidden && !protected_item(store, item)) {
            if (!rot_store_remove(store, item)) {
                return false;
            }
            continue;
        }
        if (!newest && !item->hidden) {
            newest = item;
        }
        if (item->size > UINT64_MAX - total) {
            return false;
        }
        total += item->size;
    }
    for (size_t i = store->count; i-- && total > limit;) {
        rot_item *item = &store->items[i];
        if (item == newest || item->hidden || protected_item(store, item)) {
            continue;
        }
        total -= item->size;
        if (!rot_store_remove(store, item)) {
            return false;
        }
    }
    return true;
}

void rot_store_close(rot_store *store) {
    for (size_t i = 0; i < store->count; i++) {
        json_object_put(store->items[i].record);
    }
    free(store->items);
    close(store->lock);
}

bool rot_store_open(rot_store *store, const rot_config *cfg) {
    *store = (rot_store){0};
    store->lock = lock_root(store->root);
    if (store->lock < 0) {
        return false;
    }
    store->now = rot_session_now_ms();
    if (store->now <= 0 || !scan(store) || !prune(store, cfg)) {
        rot_store_close(store);
        return false;
    }
    return true;
}

void rot_store_sweep(const rot_config *cfg) {
    char root[4096];
    struct stat st = {0};
    if (!store_root(root) || lstat(root, &st) != 0) {
        return;
    }
    rot_store store = {0};
    if (rot_store_open(&store, cfg)) {
        rot_store_close(&store);
    } else {
        fprintf(stderr, "rotulus: cannot prune recent captures\n");
    }
}

rot_item *rot_store_find(rot_store *store, const char *id) {
    for (size_t i = 0; i < store->count; i++) {
        rot_item *item = &store->items[i];
        if (!item->hidden && (!strcmp(id, "last") || !strcmp(id, item->id))) {
            return item;
        }
    }
    return NULL;
}

static bool digest_file(const char *file, char digest[65], int64_t *bytes) {
    FILE *fp = fopen(file, "rb");
    if (!fp) {
        return false;
    }
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    bool ok = ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1;
    unsigned char buf[65536], hash[32];
    while (ok) {
        size_t n = fread(buf, 1, sizeof buf, fp);
        if (!n) {
            break;
        }
        ok = EVP_DigestUpdate(ctx, buf, n) == 1;
    }
    *bytes = ftello(fp);
    ok = ok && *bytes > 0 && feof(fp) && !ferror(fp) && EVP_DigestFinal_ex(ctx, hash, NULL) == 1;
    EVP_MD_CTX_free(ctx);
    fclose(fp);
    if (!ok) {
        return false;
    }
    for (size_t i = 0; i < sizeof hash; i++) {
        if (snprintf(digest + i * 2, 3, "%02x", (unsigned)hash[i]) != 2) {
            return false;
        }
    }
    return true;
}

static bool record_picture(rot_item *item, const rot_origin *origin, const rot_row_source *src, bool scroll,
                           int64_t now) {
    char digest[65];
    int64_t bytes = 0;
    if (!digest_file(item->path, digest, &bytes)) {
        return false;
    }
    json_object *obj = json_object_new_object();
    item->record = obj;
    if (!obj) {
        return false;
    }
    json_object_object_add(obj, "schema", json_object_new_string("rotulus/item-1"));
    json_object_object_add(obj, "id", json_object_new_string(item->id));
    json_object_object_add(obj, "kind", json_object_new_string(scroll ? "scroll" : "snip"));
    json_object_object_add(obj, "created_at", json_object_new_int64(now));
    json_object_object_add(obj, "geometry", json_object_new_string(origin->geometry));
    json_object_object_add(obj, "outputs", json_object_new_string(origin->outputs));
    json_object_object_add(obj, "scale", json_object_new_double(origin->scale));
    json_object_object_add(obj, "width", json_object_new_int64(src->width));
    json_object_object_add(obj, "height", json_object_new_int64(src->height));
    json_object_object_add(obj, "format", json_object_new_string("png"));
    json_object_object_add(obj, "bytes", json_object_new_int64(bytes));
    json_object_object_add(obj, "digest", json_object_new_string(digest));
    return true;
}

/* Reserve capture order before encoding. Wall time may repeat or go backwards. */
static int begin_stage(char stage[4096], rot_item *item, int64_t *created) {
    char root[4096];
    int lock = lock_root(root);
    if (lock < 0) {
        return -1;
    }
    int fd = -1;
    *created = rot_session_now_ms();
    if (*created <= 0 || *created > INT64_MAX / 1000000) {
        goto done;
    }
    int seq = openat(lock, ".sequence", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (seq < 0) {
        goto done;
    }
    int64_t prev = 0;
    ssize_t n = read(seq, &prev, sizeof prev);
    int64_t next = *created * 1000000;
    bool ok = (n == 0 || n == sizeof prev) && prev >= 0 && prev < INT64_MAX;
    if (ok && prev >= next) {
        next = prev + 1;
    }
    ok = ok && pwrite(seq, &next, sizeof next, 0) == sizeof next;
    if (close(seq) != 0 || !ok) {
        goto done;
    }
    if (snprintf(item->id, sizeof item->id, "%019" PRId64, next) != ROT_ID_LEN) {
        goto done;
    }
    int len = snprintf(stage, 4096, "%s/.pending-%s", root, item->id);
    if (len < 0 || len >= 4096 || !join(item->path, stage, "picture.png") || mkdir(stage, 0700) != 0) {
        goto done;
    }
    fd = open(stage, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd >= 0 && flock(fd, LOCK_EX) != 0) {
        close(fd);
        fd = -1;
    }
    if (fd < 0) {
        rmdir(stage);
    }
done:
    close(lock);
    return fd;
}

static bool choose_name(const rot_store *store, const rot_item *item, char file[80]) {
    time_t sec = number(item, "created_at") / 1000;
    struct tm when = {0};
    char stamp[48];
    if (!localtime_r(&sec, &when) || !strftime(stamp, sizeof stamp, "rotulus-%Y%m%d-%H%M%S", &when)) {
        return false;
    }
    for (size_t i = 1; i <= store->count + 1; i++) {
        int n = i == 1 ? snprintf(file, 80, "%s.png", stamp) : snprintf(file, 80, "%s-%zu.png", stamp, i);
        if (n < 0 || n >= 80) {
            return false;
        }
        bool used = false;
        for (size_t j = 0; j < store->count; j++) {
            if (!strcmp(file, rot_item_string(&store->items[j], "file"))) {
                used = true;
                break;
            }
        }
        if (!used) {
            return true;
        }
    }
    return false;
}

static bool admit(rot_store *store, const char *stage, rot_item *item) {
    char file[80], picture[4096], dir[4096];
    if (!choose_name(store, item, file) || !join(picture, stage, file) || !join(dir, store->root, item->id) ||
        rename(item->path, picture) != 0 || !join(item->path, dir, file)) {
        return false;
    }
    json_object_object_add(item->record, "file", json_object_new_string(file));
    json_object_object_add(item->record, "path", json_object_new_string(item->path));
    if (!write_record(stage, item->record) || !walk(stage, &item->size) || rot_sig_cancel_requested()) {
        return false;
    }
    return renameat2(AT_FDCWD, stage, AT_FDCWD, dir, RENAME_NOREPLACE) == 0;
}

static bool cancelled(void *ctx) {
    (void)ctx;
    return rot_sig_cancel_requested();
}

bool rot_store_begin(const rot_config *cfg, const rot_row_source *src, const rot_origin *origin, bool scroll,
                     rot_store *store, rot_item *out) {
    char stage[4096];
    rot_item item = {0};
    int64_t created = 0;
    int fd = begin_stage(stage, &item, &created);
    if (fd < 0) {
        return false;
    }
    bool ok = false;
    if (rot_picture_write_cancel(item.path, ROT_FMT_PNG, src, cancelled, NULL) != ROT_OK ||
        !record_picture(&item, origin, src, scroll, created) || !rot_store_open(store, cfg)) {
        goto done;
    }
    rot_item *items = reallocarray(store->items, store->count + 1, sizeof *items);
    if (items) {
        store->items = items;
        if (scroll && origin->replaces[0] && rot_store_find(store, origin->replaces)) {
            json_object_object_add(item.record, "replaces", json_object_new_string(origin->replaces));
        }
        ok = admit(store, stage, &item);
    }
    if (ok) {
        *out = item;
    } else {
        rot_store_close(store);
    }
done:
    if (!ok) {
        json_object_put(item.record);
        walk(stage, NULL);
    }
    close(fd);
    return ok;
}

bool rot_store_finish(rot_store *store, const rot_config *cfg, rot_item *item, bool commit) {
    const char *replace = rot_item_string(item, "replaces");
    rot_item *old = *replace ? rot_store_find(store, replace) : NULL;
    if (commit && old) {
        commit = rot_store_remove(store, old);
    }
    if (commit) {
        json_object_get(item->record);
        store->items[store->count++] = *item;
        qsort(store->items, store->count, sizeof *store->items, newest_first);
        if (!prune(store, cfg)) {
            fprintf(stderr, "rotulus: cannot prune recent captures\n");
        }
        if (item->size > (uint64_t)cfg->max_mb * 1000000) {
            fprintf(stderr, "rotulus: capture exceeds recent.max_mb, kept newest picture\n");
        }
    } else if (!rot_store_remove(store, item)) {
        fprintf(stderr, "rotulus: cannot remove incomplete capture\n");
    }
    rot_store_close(store);
    return commit;
}
