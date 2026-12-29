#define _GNU_SOURCE
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cli_output.h"
#include "actions.h"
#include "config_edit.h"
#include "store.h"

typedef enum fault {
    NORMAL,
    AFTER_MKDIR,
    AFTER_IMAGE,
    AFTER_NAME,
    AFTER_JSON,
    AFTER_METADATA,
    AFTER_PUBLISH,
    DISK_FULL,
    FOREIGN_OWNER,
    VANISH,
} fault;

static fault failure;
static size_t lookups;
static int64_t now = 1800000000000;
static const char root[] = "rotulus/recent";

int64_t __wrap_rot_session_now_ms(void);
int64_t __wrap_rot_session_now_ms(void) {
    return now;
}

int __real_lstat(const char *path, struct stat *st);
int __wrap_lstat(const char *path, struct stat *st);
int __wrap_lstat(const char *path, struct stat *st) {
    lookups++;
    if (failure == VANISH && strstr(path, "/text.json")) {
        assert(!unlink(path));
        failure = NORMAL;
    }
    int rc = __real_lstat(path, st);
    if (!rc && failure == FOREIGN_OWNER && strstr(path, "/recent")) {
        st->st_uid++;
    }
    return rc;
}

int __real_mkdir(const char *path, mode_t mode);
int __wrap_mkdir(const char *path, mode_t mode);
int __wrap_mkdir(const char *path, mode_t mode) {
    int rc = __real_mkdir(path, mode);
    if (!rc && failure == AFTER_MKDIR && strstr(path, "/.pending-")) {
        raise(SIGKILL);
    }
    return rc;
}

int __real_rename(const char *src, const char *dest);
int __wrap_rename(const char *src, const char *dest);
int __wrap_rename(const char *src, const char *dest) {
    int rc = __real_rename(src, dest);
    if (!rc && ((failure == AFTER_IMAGE && strstr(dest, "/picture.png")) ||
                (failure == AFTER_NAME && strstr(src, "/picture.png")) ||
                (failure == AFTER_METADATA && strstr(dest, "/item.json")))) {
        raise(SIGKILL);
    }
    return rc;
}

int __real_renameat2(int a, const char *src, int b, const char *dest, unsigned flags);
int __wrap_renameat2(int a, const char *src, int b, const char *dest, unsigned flags);
int __wrap_renameat2(int a, const char *src, int b, const char *dest, unsigned flags) {
    int rc = __real_renameat2(a, src, b, dest, flags);
    if (!rc && failure == AFTER_PUBLISH) {
        raise(SIGKILL);
    }
    return rc;
}

int __real_json_dumpfd(const json_t *obj, int fd, size_t flags);
int __wrap_json_dumpfd(const json_t *obj, int fd, size_t flags);
int __wrap_json_dumpfd(const json_t *obj, int fd, size_t flags) {
    if (failure == DISK_FULL) {
        assert(write(fd, "{", 1) == 1);
        errno = ENOSPC;
        return -1;
    }
    int rc = __real_json_dumpfd(obj, fd, flags);
    if (!rc && failure == AFTER_JSON) {
        raise(SIGKILL);
    }
    return rc;
}

static bool publish(const rot_config *cfg, rot_item *item) {
    uint8_t pixels[8 * 8 * 4] = {0};
    rot_frame frame = {.width = 8, .height = 8, .stride = 32, .pixels = pixels};
    rot_row_source src = rot_cli_frame_row_source(&frame);
    rot_origin origin = {.geometry = "0,0 8x8", .scale = 1, .outputs = "test"};
    rot_store store = {0};
    if (!rot_store_begin(cfg, &src, &origin, false, &store, item) || !rot_store_finish(&store, cfg, item, true)) {
        return false;
    }
    rot_store_sweep(cfg);
    return true;
}

static size_t sweep_cost(const rot_config *cfg) {
    lookups = 0;
    rot_store_sweep(cfg);
    return lookups;
}

static void check_items(const rot_config *cfg, size_t count) {
    rot_store store = {0};
    assert(rot_store_open(&store, cfg));
    size_t seen = 0;
    for (size_t i = 0; i < store.count; i++) {
        rot_item *item = &store.items[i];
        if (item->hidden) {
            continue;
        }
        seen++;
        assert(access(item->path, R_OK) == 0);
        if (i) {
            assert(strcmp(store.items[i - 1].id, item->id) > 0);
        }
        for (size_t j = 0; j < i; j++) {
            assert(strcmp(rot_item_string(item, "file"), rot_item_string(&store.items[j], "file")));
        }
    }
    assert(seen == count);
    rot_store_close(&store);
    DIR *dir = opendir(root);
    assert(dir);
    for (struct dirent *entry = readdir(dir); entry; entry = readdir(dir)) {
        assert(strncmp(entry->d_name, ".pending-", 9));
    }
    closedir(dir);
}

/* A sweep with nothing to do looks at the store's directory and at no picture. */
static void test_settled(rot_config cfg) {
    rot_item a = {0}, b = {0}, item = {0};
    assert(publish(&cfg, &a));
    now += 1000;
    assert(publish(&cfg, &b));
    assert(sweep_cost(&cfg) == 1);

    uint8_t pixels[4] = {0};
    rot_frame frame = {.width = 1, .height = 1, .stride = 4, .pixels = pixels};
    rot_row_source src = rot_cli_frame_row_source(&frame);
    rot_origin origin = {.geometry = "0,0 1x1", .scale = 1, .outputs = "test"};
    rot_store store = {0};
    assert(rot_store_begin(&cfg, &src, &origin, false, &store, &item) && !store.count);
    assert(rot_store_finish(&store, &cfg, &item, true));
    assert(sweep_cost(&cfg) > 3 && sweep_cost(&cfg) == 1);

    char stage[200];
    int n = snprintf(stage, sizeof stage, "%s/.pending-%s", root, a.id);
    assert(n > 0 && (size_t)n < sizeof stage && !mkdir(stage, 0700));
    int fd = open(stage, O_RDONLY | O_DIRECTORY);
    pid_t pid = fork();
    assert(fd >= 0 && pid >= 0);
    if (!pid) {
        _exit(flock(fd, LOCK_EX) != 0 || sweep_cost(&cfg) <= 3 || sweep_cost(&cfg) <= 3);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
    close(fd);
    assert(sweep_cost(&cfg) > 3 && access(stage, F_OK) != 0);

    cfg.max_age_hours = 23;
    assert(sweep_cost(&cfg) > 3 && sweep_cost(&cfg) == 1);
    now += 23 * 3600000 - 1000;
    assert(sweep_cost(&cfg) > 3 && access(a.path, F_OK) != 0 && !access(b.path, F_OK));
    assert(sweep_cost(&cfg) == 1);
    assert(rot_store_open(&store, &cfg));
    assert(rot_store_update(&store, rot_store_find(&store, b.id), "keep_until", json_integer(now + ROT_KEEP_MS)));
    rot_store_close(&store);
    now += 2000;
    assert(sweep_cost(&cfg) > 3 && !access(b.path, F_OK) && sweep_cost(&cfg) == 1);
    now += ROT_KEEP_MS;
    assert(sweep_cost(&cfg) > 3 && access(b.path, F_OK) != 0);
    check_items(&cfg, 0);
    json_decref(a.record);
    json_decref(b.record);
    json_decref(item.record);
}

static void test_crashes(rot_config cfg) {
    rot_item item = {0};
    assert(publish(&cfg, &item));
    for (fault f = AFTER_MKDIR; f <= AFTER_PUBLISH; f++) {
        pid_t pid = fork();
        assert(pid >= 0);
        if (pid == 0) {
            failure = f;
            rot_item child = {0};
            publish(&cfg, &child);
            _exit(1);
        }
        int status = 0;
        assert(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
        assert(access(item.path, R_OK) == 0);
        check_items(&cfg, f == AFTER_PUBLISH ? 2 : 1);
    }
    failure = DISK_FULL;
    rot_item failed = {0};
    assert(!publish(&cfg, &failed));
    failure = NORMAL;
    check_items(&cfg, 2);
    json_decref(item.record);
    now += 86400000;
    check_items(&cfg, 0);
}

static void test_parallel(rot_config cfg) {
    pid_t pids[6];
    for (size_t i = 0; i < 6; i++) {
        pids[i] = fork();
        assert(pids[i] >= 0);
        if (!pids[i]) {
            rot_item child = {0};
            assert(publish(&cfg, &child));
            json_decref(child.record);
            _exit(0);
        }
    }
    for (size_t i = 0; i < 6; i++) {
        int status = 0;
        assert(waitpid(pids[i], &status, 0) == pids[i] && WIFEXITED(status) && !WEXITSTATUS(status));
    }
    check_items(&cfg, 6);
    now -= 5000;
    rot_item later = {0};
    assert(publish(&cfg, &later));
    rot_store store = {0};
    assert(rot_store_open(&store, &cfg));
    assert(!strcmp(rot_store_find(&store, "last")->id, later.id));
    rot_store_close(&store);
    json_decref(later.record);
    now += 86405000;
    check_items(&cfg, 0);
}

static void add_extra(const rot_item *item, off_t bytes) {
    char path[256];
    int n = snprintf(path, sizeof path, "%s/%s/text.json", root, item->id);
    assert(n > 0 && (size_t)n < sizeof path);
    int fd = open(path, O_CREAT | O_WRONLY, 0600);
    assert(fd >= 0 && !ftruncate(fd, bytes) && !close(fd));
}

static void test_recovery(rot_config cfg) {
    rot_item a = {0}, b = {0}, c = {0};
    assert(publish(&cfg, &a));
    add_extra(&a, 1000);
    failure = VANISH;
    assert(publish(&cfg, &b));
    assert(failure == NORMAL);
    check_items(&cfg, 2);

    int fd = open("rotulus/recent/.sequence", O_WRONLY | O_TRUNC);
    assert(fd >= 0 && write(fd, "bad", 3) == 3 && !close(fd));
    assert(publish(&cfg, &c));
    assert(strcmp(c.id, b.id) > 0);
    check_items(&cfg, 3);

    char record[200], extra[200], dir[200];
    int n = snprintf(dir, sizeof dir, "%s/%s", root, a.id);
    assert(n > 0 && (size_t)n < sizeof dir);
    n = snprintf(record, sizeof record, "%s/item.json", dir);
    assert(n > 0 && (size_t)n < sizeof record);
    n = snprintf(extra, sizeof extra, "%s/text.json", dir);
    assert(n > 0 && (size_t)n < sizeof extra);
    FILE *fp = fopen(record, "w");
    assert(fp);
    fputs("{\"schema\":\"rotulus/item-2\"}", fp);
    assert(!fclose(fp));
    add_extra(&a, 1000000);
    cfg.max_mb = 1;
    check_items(&cfg, 1);
    assert(!access(a.path, F_OK) && access(b.path, F_OK) != 0 && !access(c.path, F_OK));
    assert(!unlink(a.path) && !unlink(record) && !unlink(extra) && !rmdir(dir));
    now += 86400000;
    check_items(&cfg, 0);
    json_decref(a.record);
    json_decref(b.record);
    json_decref(c.record);
}

static void test_retention(rot_config cfg) {
    cfg.max_mb = 1;
    cfg.max_age_hours = 1;
    rot_item a = {0}, b = {0}, c = {0};
    assert(publish(&cfg, &a));
    add_extra(&a, 650000);
    assert(publish(&cfg, &b));
    add_extra(&b, 650000);
    check_items(&cfg, 1);
    assert(access(a.path, F_OK) != 0 && access(b.path, F_OK) == 0);
    now += 3599000;
    rot_store store = {0};
    assert(rot_store_open(&store, &cfg));
    assert(rot_store_update(&store, rot_store_find(&store, b.id), "keep_until", json_integer(now + ROT_KEEP_MS)));
    rot_store_close(&store);
    assert(publish(&cfg, &c));
    add_extra(&c, 1250000);
    check_items(&cfg, 2);
    now += 1000;
    check_items(&cfg, 1);
    assert(rot_store_open(&store, &cfg));
    assert(!rot_store_find(&store, b.id) && access(b.path, F_OK) == 0);
    rot_store_close(&store);
    now += ROT_KEEP_MS;
    check_items(&cfg, 1);
    assert(access(b.path, F_OK) != 0 && !access(c.path, F_OK));
    now += 3600000;
    check_items(&cfg, 0);
    json_decref(a.record);
    json_decref(b.record);
    json_decref(c.record);
}

static void test_oversize(rot_config cfg) {
    cfg.max_mb = 1;
    rot_item old = {0}, item = {0};
    assert(publish(&cfg, &old));
    enum { SIDE = 700 };
    uint8_t *pixels = malloc(SIDE * SIDE * 4);
    assert(pixels);
    uint32_t state = 1;
    for (size_t i = 0; i < SIDE * SIDE * 4; i++) {
        state = state * 1664525U + 1013904223U;
        pixels[i] = (uint8_t)(state >> 24);
    }
    rot_frame frame = {.width = SIDE, .height = SIDE, .stride = SIDE * 4, .pixels = pixels};
    rot_row_source src = rot_cli_frame_row_source(&frame);
    rot_origin origin = {.geometry = "0,0 700x700", .scale = 1, .outputs = "test"};
    rot_store store = {0};
    assert(rot_store_begin(&cfg, &src, &origin, false, &store, &item));
    assert(rot_store_finish(&store, &cfg, &item, true));
    rot_store_sweep(&cfg);
    free(pixels);
    assert(item.size > 1000000 && !access(item.path, F_OK) && access(old.path, F_OK) != 0);
    check_items(&cfg, 1);
    json_decref(item.record);
    json_decref(old.record);
    now += 86400000;
    check_items(&cfg, 0);
}

static void test_directory(rot_config cfg) {
    rot_store store = {0};
    assert(mkdir("rotulus", 0700) == 0);
    assert(symlink(".", root) == 0);
    assert(!rot_store_open(&store, &cfg));
    assert(unlink(root) == 0);
    assert(mkdir(root, 0700) == 0);
    failure = FOREIGN_OWNER;
    assert(!rot_store_open(&store, &cfg));
    failure = NORMAL;
    assert(chmod(root, 0755) == 0);
    assert(!rot_store_open(&store, &cfg));
    assert(chmod(root, 0700) == 0);
}

static void test_config(void) {
    FILE *fp = fopen("target", "w");
    assert(fp);
    fputs("# header\n[snip] # note\n  copy = 'none'  # tail\nfuture = 8\n[output]\ncopy = 'none'\nnotify = "
          "false\n[other]\nnext = 123\n",
          fp);
    assert(!fclose(fp));
    assert(!symlink("target", "config"));
    int old = open("target", O_RDONLY);
    assert(old >= 0);
    rot_config updated = {0};
    assert(rot_config_set("config", "snip.copy", "path", &updated));
    struct stat before = {0}, after = {0};
    assert(!fstat(old, &before) && !stat("target", &after) && before.st_ino != after.st_ino);
    close(old);
    assert(!lstat("config", &after) && S_ISLNK(after.st_mode));
    assert(rot_config_set("config", "snip.notify", "false", &updated));
    assert(rot_config_set("config", "recent.max_mb", "4", &updated));
    assert(rot_config_set("config", "output.directory", "a\"#b\\c", &updated));
    assert(!rot_config_set("config", "recent.max_mb", "0", &updated));
    assert(!rot_config_set("config", "recent.max_age_hours", "4294967296", &updated));
    assert(!rot_config_set("config", "snip.copy", "invalid", &updated));
    assert(!rot_config_set("config", "snip.notify", "yes", &updated));
    assert(!rot_config_set("config", "future.value", "1", &updated));
    rot_config cfg = {0};
    char error[128];
    assert(rot_config_load("config", &cfg, error, sizeof error) == ROT_OK);
    assert(cfg.snip_copy == ROT_COPY_PATH && !cfg.snip_notify && cfg.max_mb == 4 && cfg.max_age_hours == 24);
    assert(!strcmp(cfg.output_dir, "a\"#b\\c"));
    fp = fopen("target", "r");
    assert(fp);
    char buf[1024] = {0};
    assert(fread(buf, 1, sizeof buf - 1, fp) > 0 && feof(fp));
    fclose(fp);
    assert(strstr(buf, "# header\n[snip] # note\n  copy = \"path\"  # tail\nfuture = 8\n"));
    assert(strstr(buf, "[other]\nnext = 123\n"));
    assert(cfg.capture_copy == ROT_COPY_PATH && !cfg.capture_notify);
    assert(rot_config_set("config", "capture.copy", "auto", &updated));
    assert(updated.capture_copy == ROT_COPY_AUTO && !updated.capture_notify);
    assert(rot_config_set("config", "capture.notify", "true", &updated));
    assert(updated.capture_copy == ROT_COPY_AUTO && updated.capture_notify);
    assert(!rot_config_set("config", "capture.copy", "invalid", &updated));
    assert(!updated.layers_excluded && rot_config_set("config", "capture.layers", "exclude", &updated));
    assert(updated.layers_excluded && !rot_config_set("config", "capture.layers", "true", &updated));
    assert(!rot_config_set("config", "capture.notify", "yes", &updated));
    fp = fopen("target", "w");
    assert(fp);
    fputs("[capture]\ncopy='none'\nnotify=false\n[snip]\ncopy='image'\nnotify=true\n", fp);
    assert(!fclose(fp));
    assert(rot_config_load("config", &cfg, error, sizeof error) == ROT_OK);
    assert(cfg.capture_copy == ROT_COPY_NONE && !cfg.capture_notify);
    assert(!*updated.actions_enabled && rot_config_set("config", "actions.enabled", "b.2, a-1", &updated));
    assert(!strcmp(updated.actions_enabled, "b.2, a-1"));
    assert(!rot_config_set("config", "actions.enabled", "Upper", &updated));
    assert(!rot_config_set("config", "actions.enabled", "a/b", &updated));
    assert(!unlink("config") && !unlink("target"));
}

static void write_action(const char *path, const char *text) {
    FILE *fp = fopen(path, "w");
    assert(fp && fputs(text, fp) >= 0 && !fclose(fp));
}

static void test_actions(const char *cwd) {
    static const char *const folders[] = {"one", "one/rotulus", "one/rotulus/actions",
                                          "two", "two/rotulus", "two/rotulus/actions"};
    for (size_t i = 0; i < 6; i++) {
        assert(!mkdir(folders[i], 0700));
    }
    char dirs[4096];
    snprintf(dirs, sizeof dirs, "%s/one", cwd);
    assert(!setenv("XDG_DATA_HOME", dirs, 1));
    snprintf(dirs, sizeof dirs, "relative:%s/two", cwd);
    assert(!setenv("XDG_DATA_DIRS", dirs, 1));
    static const struct {
        const char *file, *text, *problem;
    } cases[] = {
#define ACTION(id, name, argv)                                                                                         \
    "{\"schema\":\"rotulus/action-1\",\"id\":\"" id "\",\"name\":\"" name "\",\"program\":\"p\",\"argv\":" argv "}"
        {.file = "one/rotulus/actions/a.json", .text = ACTION("a", "First", "[\"/bin/true\"]")},
        {.file = "one/rotulus/actions/c.json", .text = ACTION("c", "Third", "[\"/bin/true\"]")},
        {.file = "two/rotulus/actions/b.json",
         .text = ACTION("b", "\303\251t\303\251 1234567890ab", "[\"/bin/true\"]")},
        {.file = "two/rotulus/actions/a.json", .text = ACTION("a", "Later", "[\"/bin/true\"]"), .problem = "earlier"},
        {.file = "one/rotulus/actions/d.json", .text = ACTION("e", "N", "[\"/bin/true\"]"), .problem = "named after"},
        {.file = "one/rotulus/actions/f.json", .text = ACTION("f", "N", "[\"true\"]"), .problem = "absolute"},
        {.file = "one/rotulus/actions/g.json", .text = ACTION("g", "N", "[]"), .problem = "argv needs"},
        {.file = "one/rotulus/actions/h.json",
         .text = ACTION("h", "12345678901234567", "[\"/bin/true\"]"),
         .problem = "name needs"},
        {.file = "one/rotulus/actions/i.json",
         .text = ACTION("i", "a\\nb", "[\"/bin/true\"]"),
         .problem = "name needs"},
        {.file = "one/rotulus/actions/j.json", .text = "{", .problem = "valid JSON"},
        {.file = "one/rotulus/actions/k.json", .text = ACTION("k", "N", "[\"/etc/passwd\"]"), .problem = "executable"},
        {.file = "one/rotulus/actions/l.json", .text = ACTION("l", "N", "[\"/bin/true\"]"), .problem = "writable"},
#undef ACTION
    };
    enum { CASES = sizeof cases / sizeof *cases };
    for (size_t i = 0; i < CASES; i++) {
        write_action(cases[i].file, cases[i].text);
    }
    assert(!chmod("one/rotulus/actions/l.json", 0666));
    json_t *refused = json_object(), *catalog = rot_actions_find(refused);
    size_t bad = 0;
    for (size_t i = 0; i < CASES; i++) {
        char path[4200];
        snprintf(path, sizeof path, "%s/%s", cwd, cases[i].file);
        const char *reason = json_string_value(json_object_get(refused, path));
        assert(cases[i].problem ? reason && strstr(reason, cases[i].problem) : !reason);
        bad += cases[i].problem != NULL;
    }
    assert(json_object_size(catalog) == 3 && json_object_size(refused) == bad);
    json_t *shown[ROT_ACTIONS_SHOWN];
    assert(rot_actions_shown(catalog, "", shown) == 0);
    assert(rot_actions_shown(catalog, "gone, b,b, a, c", shown) == 2);
    assert(shown[0] == json_object_get(catalog, "b") && shown[1] == json_object_get(catalog, "a"));
    assert(rot_actions_listed("aa, b", "b") && !rot_actions_listed("aa, b", "a"));
    json_decref(refused);
    json_decref(catalog);
    /* A folder that others can write to is left out as a whole. */
    assert(!chmod("one/rotulus/actions", 0777));
    catalog = rot_actions_find(NULL);
    assert(json_object_size(catalog) == 2 && !json_object_get(catalog, "c"));
    json_decref(catalog);
    for (size_t i = 0; i < CASES; i++) {
        assert(!unlink(cases[i].file));
    }
    for (size_t i = 6; i--;) {
        assert(!rmdir(folders[i]));
    }
}

int main(void) {
    char dir[] = "build/store-XXXXXX";
    assert(mkdtemp(dir) && !chdir(dir));
    char *cwd = getcwd(NULL, 0);
    assert(cwd && !setenv("XDG_CACHE_HOME", cwd, 1));
    rot_config cfg = rot_config_default();
    assert(cfg.snip_copy == ROT_COPY_IMAGE && cfg.snip_notify && cfg.max_mb == 500 && cfg.max_age_hours == 24);
    assert(cfg.capture_copy == ROT_COPY_AUTO && cfg.capture_notify);
    test_directory(cfg);
    test_settled(cfg);
    test_crashes(cfg);
    test_parallel(cfg);
    test_retention(cfg);
    test_recovery(cfg);
    test_oversize(cfg);
    test_config();
    test_actions(cwd);
    assert(!unlink("rotulus/recent/.sequence") && !rmdir(root) && !rmdir("rotulus"));
    assert(!chdir("..") && !rmdir(cwd));
    free(cwd);
    puts("test_store: OK");
}
