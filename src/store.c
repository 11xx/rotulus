#define _GNU_SOURCE
#define OPENSSL_SUPPRESS_DEPRECATED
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

#include <openssl/sha.h>
#include "cli_opts.h"
#include "cli_output.h"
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

static bool lock_store(rot_store *store) {
    *store = (rot_store){0};
    store->lock = lock_root(store->root);
    if (store->lock < 0) {
        return false;
    }
    store->now = rot_session_now_ms();
    if (store->now <= 0) {
        close(store->lock);
        return false;
    }
    return true;
}

static bool walk(const char *path, uint64_t *size) {
    struct stat st = {0};
    if (lstat(path, &st) != 0) {
        return errno == ENOENT;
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
    json_t *val = json_object_get(item->record, key);
    return json_is_string(val) ? json_string_value(val) : "";
}

static int64_t number(const rot_item *item, const char *key) {
    return json_integer_value(json_object_get(item->record, key));
}

static bool read_item(const char *dir, const char *id, rot_item *item) {
    char path[4096];
    if (!directory_ok(dir, false) || !join(path, dir, "item.json")) {
        return false;
    }
    struct stat st = {0};
    if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 65536) {
        return false;
    }
    item->record = json_load_file(path, JSON_REJECT_DUPLICATES, NULL);
    if (!item->record) {
        return false;
    }
    const char *schema = rot_item_string(item, "schema");
    if (!strncmp(schema, "rotulus/item-", 13) && schema[13] &&
        strspn(schema + 13, "0123456789") == strlen(schema + 13) && strcmp(schema, "rotulus/item-1")) {
        item->hidden = true;
        if (!walk(dir, &item->size)) {
            fprintf(stderr, "rotulus: warning: could not count a newer item\n");
        }
        return true;
    }
    const char *file = rot_item_string(item, "file");
    if (strcmp(rot_item_string(item, "schema"), "rotulus/item-1") || strcmp(rot_item_string(item, "id"), id) ||
        strncmp(file, "rotulus-", 8) || strchr(file, '/') || !join(item->path, dir, file) ||
        lstat(item->path, &st) != 0 || !S_ISREG(st.st_mode) || access(item->path, R_OK) != 0 ||
        st.st_size != number(item, "bytes")) {
        json_decref(item->record);
        return false;
    }
    if (!walk(dir, &item->size)) {
        fprintf(stderr, "rotulus: warning: could not count all item files\n");
    }
    memcpy(item->id, id, sizeof item->id);
    return true;
}

static bool write_record(const char *dir, json_t *record) {
    char path[4096], tmp[4096];
    if (!join(path, dir, "item.json") || !join(tmp, dir, ".item-XXXXXX")) {
        return false;
    }
    int fd = mkostemp(tmp, O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    bool ok = json_dumpfd(record, fd, JSON_COMPACT) == 0;
    if (close(fd) != 0 || !ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

bool rot_store_update(rot_store *store, rot_item *item, const char *key, json_t *value) {
    char dir[4096];
    if (!value || json_object_set_new(item->record, key, value) != 0) {
        return false;
    }
    return join(dir, store->root, item->id) && write_record(dir, item->record) && futimens(store->lock, NULL) == 0;
}

static bool protected_item(const rot_store *store, const rot_item *item) {
    int64_t until = number(item, "keep_until");
    return until > store->now && until - store->now <= ROT_KEEP_MS;
}

bool rot_store_remove(rot_store *store, rot_item *item) {
    if (protected_item(store, item)) {
        if (!rot_store_update(store, item, "removed", json_boolean(true))) {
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
        store->unclean = true;
        fprintf(stderr, "rotulus: discarded files await cleanup\n");
    }
    return true;
}

/* A folder in use is left alone, but its owner can still die, so the store is not swept clean. */
static bool recover(rot_store *store, const char *path, const char *name) {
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
    bool locked = flock(fd, LOCK_EX | LOCK_NB) == 0;
    bool ok = locked ? walk(path, NULL) : errno == EWOULDBLOCK;
    store->unclean |= !locked;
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
            fprintf(stderr, "rotulus: warning: recent entry path too long\n");
            continue;
        }
        if (!valid_id(name)) {
            if (!recover(store, path, name)) {
                store->unclean = true;
                fprintf(stderr, "rotulus: warning: cannot remove stray recent entry\n");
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
            if (!walk(path, NULL)) {
                store->unclean = true;
                fprintf(stderr, "rotulus: warning: cannot discard damaged recent item\n");
            }
            continue;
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
        if (!item->hidden &&
            (number(item, "created_at") <= cutoff || json_is_true(json_object_get(item->record, "removed")))) {
            item->hidden = true;
            if (!protected_item(store, item) && !rot_store_remove(store, item)) {
                store->unclean = true;
                fprintf(stderr, "rotulus: warning: cannot discard expired recent item\n");
            }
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
        uint64_t size = item->size;
        if (rot_store_remove(store, item)) {
            total -= size;
        } else {
            store->unclean = true;
            fprintf(stderr, "rotulus: warning: cannot prune recent item\n");
        }
    }
    return true;
}

void rot_store_close(rot_store *store) {
    for (size_t i = 0; i < store->count; i++) {
        json_decref(store->items[i].record);
    }
    free(store->items);
    close(store->lock);
}

/* The nanoseconds of the date below, so that a sweep under other limits does not count. */
static long limits(const rot_config *cfg) {
    return (long)((cfg->max_age_hours * UINT64_C(1000003) + cfg->max_mb) % 1000000000);
}

/* A clean sweep dates the directory to when the next one has something to do. Whatever adds or removes an
 * entry dates it back to the present. */
static void date_next_sweep(const rot_store *store, const rot_config *cfg) {
    int64_t age = (int64_t)cfg->max_age_hours * 3600000, due = store->now + age;
    uint64_t total = 0;
    for (size_t i = 0; i < store->count; i++) {
        total += store->items[i].size;
    }
    for (size_t i = 0; i < store->count; i++) {
        const rot_item *item = &store->items[i];
        int64_t created = number(item, "created_at");
        if (!item->hidden && created < store->now && created + age < due) {
            due = created + age;
        }
        bool waits = item->hidden || total > (uint64_t)cfg->max_mb * 1000000;
        if (waits && protected_item(store, item) && number(item, "keep_until") < due) {
            due = number(item, "keep_until");
        }
    }
    (void)futimens(store->lock,
                   (struct timespec[]){{.tv_nsec = UTIME_OMIT}, {.tv_sec = due / 1000, .tv_nsec = limits(cfg)}});
}

bool rot_store_open(rot_store *store, const rot_config *cfg) {
    if (!lock_store(store)) {
        return false;
    }
    if (!scan(store) || !prune(store, cfg)) {
        rot_store_close(store);
        return false;
    }
    if (!store->unclean) {
        date_next_sweep(store, cfg);
    }
    return true;
}

void rot_store_sweep(const rot_config *cfg) {
    char root[4096];
    struct stat st = {0};
    if (!store_root(root) || lstat(root, &st) != 0 ||
        (st.st_mtim.tv_sec > rot_session_now_ms() / 1000 && st.st_mtim.tv_nsec == limits(cfg))) {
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

void rot_digest_prepare(void) {
    SHA256_CTX ctx;
    (void)SHA256_Init(&ctx);
}

bool rot_digest_file(const char *file, char digest[65], int64_t *bytes) {
    FILE *fp = fopen(file, "rb");
    if (!fp) {
        return false;
    }
    /* The EVP calls would first set up every algorithm of the library, which costs more than most files. */
    SHA256_CTX ctx;
    bool ok = SHA256_Init(&ctx) == 1;
    unsigned char buf[65536], hash[SHA256_DIGEST_LENGTH];
    while (ok) {
        size_t n = fread(buf, 1, sizeof buf, fp);
        if (!n) {
            break;
        }
        ok = SHA256_Update(&ctx, buf, n) == 1;
    }
    *bytes = ftello(fp);
    ok = ok && *bytes > 0 && feof(fp) && !ferror(fp) && SHA256_Final(hash, &ctx) == 1;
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
    if (!rot_digest_file(item->path, digest, &bytes)) {
        return false;
    }
    item->record =
        json_pack("{s:s,s:s?,s:s,s:I,s:s,s:s,s:f,s:I,s:I,s:s,s:I,s:s,s:s}", "schema", "rotulus/item-1", "id",
                  *item->id ? item->id : NULL, "kind", scroll ? "scroll" : "snip", "created_at", (json_int_t)now,
                  "geometry", origin->geometry, "outputs", origin->outputs, "scale", origin->scale, "width",
                  (json_int_t)src->width, "height", (json_int_t)src->height, "format", "png", "bytes",
                  (json_int_t)bytes, "digest", digest, "layers", origin->layers_excluded ? "excluded" : "included");
    return item->record && (!origin->plain_shot || !json_object_set_new(item->record, "scrollable", json_false()));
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
    struct stat st = {0};
    if (n == sizeof prev && fstat(seq, &st) == 0 && st.st_size == sizeof prev && prev >= next && prev < INT64_MAX) {
        next = prev + 1;
    }
    bool ok = false;
    for (; next < INT64_MAX; next++) {
        if (snprintf(item->id, sizeof item->id, "%019" PRId64, next) != ROT_ID_LEN) {
            break;
        }
        int len = snprintf(stage, 4096, "%s/.pending-%s", root, item->id);
        if (len < 0 || len >= 4096 || !join(item->path, stage, "picture.png")) {
            break;
        }
        if (!fstatat(lock, item->id, &st, AT_SYMLINK_NOFOLLOW) || !lstat(stage, &st)) {
            continue;
        }
        ok = pwrite(seq, &next, sizeof next, 0) == sizeof next && ftruncate(seq, sizeof next) == 0;
        break;
    }
    if (close(seq) != 0 || !ok || mkdir(stage, 0700) != 0) {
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

/* Asks every folder for FILE, since reading the records would cost far more. */
static bool name_taken(const rot_store *store, const char *file, bool *taken) {
    DIR *dir = opendir(store->root);
    if (!dir) {
        return false;
    }
    *taken = false;
    errno = 0;
    for (struct dirent *entry; !*taken && (entry = readdir(dir));) {
        char path[ROT_ID_LEN + 82];
        struct stat st;
        int n = valid_id(entry->d_name) ? snprintf(path, sizeof path, "%s/%s", entry->d_name, file) : 0;
        *taken = n > 0 && (size_t)n < sizeof path && !fstatat(store->lock, path, &st, AT_SYMLINK_NOFOLLOW);
        errno = 0;
    }
    bool ok = *taken || errno == 0;
    closedir(dir);
    return ok;
}

static bool choose_name(const rot_store *store, const rot_item *item, char file[80]) {
    time_t sec = number(item, "created_at") / 1000;
    struct tm when = {0};
    char stamp[48];
    if (!localtime_r(&sec, &when) || !strftime(stamp, sizeof stamp, "rotulus-%Y%m%d-%H%M%S", &when)) {
        return false;
    }
    bool taken = true;
    for (size_t i = 1; taken; i++) {
        int n = i == 1 ? snprintf(file, 80, "%s.png", stamp) : snprintf(file, 80, "%s-%zu.png", stamp, i);
        if (n < 0 || n >= 80 || !name_taken(store, file, &taken)) {
            return false;
        }
    }
    return true;
}

static bool admit(rot_store *store, const char *stage, rot_item *item) {
    char file[80], picture[4096], dir[4096];
    if (!choose_name(store, item, file) || !join(picture, stage, file) || !join(dir, store->root, item->id) ||
        rename(item->path, picture) != 0 || !join(item->path, dir, file)) {
        return false;
    }
    if (json_object_set_new(item->record, "file", json_string(file)) ||
        json_object_set_new(item->record, "path", json_string(item->path)) || !write_record(stage, item->record) ||
        !walk(stage, &item->size) || rot_sig_cancel_requested()) {
        return false;
    }
    return renameat2(AT_FDCWD, stage, AT_FDCWD, dir, RENAME_NOREPLACE) == 0;
}

static bool cancelled(void *ctx) {
    (void)ctx;
    return rot_sig_cancel_requested();
}

bool rot_store_fallback(const rot_row_source *src, const rot_origin *origin, bool scroll, rot_item *item) {
    if (rot_sig_cancel_requested() ||
        rot_cli_reserve_output_path(NULL, scroll ? "scroll" : "snip", "png", item->path, sizeof item->path) != ROT_OK) {
        return false;
    }
    if (rot_picture_write_cancel(item->path, ROT_FMT_PNG, src, cancelled, NULL) != ROT_OK) {
        unlink(item->path);
        return false;
    }
    fprintf(stderr, "rotulus: recent store unavailable, saved permanent picture to %s\n", item->path);
    if (scroll) {
        return true;
    }
    if (!record_picture(item, origin, src, false, rot_session_now_ms())) {
        return false;
    }
    json_object_set_new(item->record, "file", json_string(strrchr(item->path, '/') + 1));
    json_object_set_new(item->record, "path", json_string(item->path));
    json_object_set_new(item->record, "saved_path", json_string(item->path));
    json_object_set_new(item->record, "error",
                        json_pack("{s:s,s:s}", "code", "io-error", "message", "recent store unavailable"));
    return true;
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
    bool ok = false, replaces = scroll && origin->replaces[0];
    if (rot_picture_write_cancel(item.path, ROT_FMT_PNG, src, cancelled, NULL) != ROT_OK ||
        !record_picture(&item, origin, src, scroll, created) ||
        !(replaces ? rot_store_open(store, cfg) : lock_store(store))) {
        goto done;
    }
    if (replaces && rot_store_find(store, origin->replaces)) {
        json_object_set_new(item.record, "replaces", json_string(origin->replaces));
    }
    ok = admit(store, stage, &item);
    if (ok) {
        *out = item;
    } else {
        rot_store_close(store);
    }
done:
    if (!ok) {
        json_decref(item.record);
        walk(stage, NULL);
    }
    close(fd);
    return ok;
}

bool rot_store_finish(rot_store *store, const rot_config *cfg, rot_item *item, bool commit) {
    const char *replace = rot_item_string(item, "replaces");
    rot_item *old = *replace ? rot_store_find(store, replace) : NULL;
    if (commit && old) {
        if (!rot_store_remove(store, old)) {
            fprintf(stderr, "rotulus: warning: cannot retire previous snip\n");
        }
    }
    if (commit) {
        if (item->size > (uint64_t)cfg->max_mb * 1000000) {
            fprintf(stderr, "rotulus: capture exceeds recent.max_mb, kept newest picture\n");
        }
    } else if (!rot_store_remove(store, item)) {
        fprintf(stderr, "rotulus: cannot remove incomplete capture\n");
    }
    rot_store_close(store);
    return commit;
}
