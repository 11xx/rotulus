#define _GNU_SOURCE
#include "cli_actions.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/pidfd.h>
#include <sys/wait.h>
#include <unistd.h>

#include "actions.h"
#include "store.h"
#include "wire.h"

enum { START_MS = 2000 };

static void become(char **argv) {
    setsid();
    int fd = open("/dev/null", O_RDWR);
    if (fd < 0 || chdir("/") || dup2(fd, 0) < 0 || dup2(fd, 1) < 0 || dup2(fd, 2) < 0) {
        _exit(127);
    }
    close_range(3, UINT_MAX, 0);
    for (int i = 1; i < NSIG; i++) {
        signal(i, SIG_DFL);
    }
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
    execv(argv[0], argv);
    _exit(127);
}

/* True once the program has ended well, or still runs after START_MS. */
static bool start(json_t *action, const char *picture) {
    char *argv[ROT_ACTION_ARGS + 2] = {0};
    json_t *words_of = json_object_get(action, "argv");
    size_t n = json_array_size(words_of);
    for (size_t i = 0; i < n; i++) {
        argv[i] = (char *)(uintptr_t)json_string_value(json_array_get(words_of, i));
    }
    argv[n] = (char *)(uintptr_t)picture;
    pid_t pid = fork();
    if (pid == 0) {
        become(argv);
    }
    int fd = pid < 0 ? -1 : pidfd_open(pid, 0);
    if (fd < 0) {
        return pid > 0;
    }
    struct pollfd ended = {.fd = fd, .events = POLLIN};
    int ready;
    do {
        ready = poll(&ended, 1, START_MS);
    } while (ready < 0 && errno == EINTR);
    close(fd);
    int status = 0;
    return ready <= 0 || (waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
}

/* The program opens the picture by name, so the file stays for as long as a dropped one. */
static bool reserve(const rot_config *cfg, const char *id, char path[PATH_MAX]) {
    rot_store store = {0};
    if (!rot_store_open(&store, cfg)) {
        return false;
    }
    rot_item *item = rot_store_find(&store, id ? id : "last");
    bool ok = item && rot_store_update(&store, item, "keep_until", json_integer(store.now + ROT_KEEP_MS));
    if (ok) {
        memcpy(path, item->path, strlen(item->path) + 1);
    }
    rot_store_close(&store);
    return ok;
}

static int run(const rot_config *cfg, json_t *catalog, json_t *refused, const char *id, const char *picture) {
    json_t *action = json_object_get(catalog, id);
    char path[PATH_MAX];
    if (!action) {
        fprintf(stderr, "rotulus: no action %s\n", id);
        const char *file;
        json_t *reason;
        json_object_foreach(refused, file, reason) {
            fprintf(stderr, "refused %s (%s)\n", file, json_string_value(reason));
        }
        return 2;
    }
    if (!reserve(cfg, picture, path)) {
        fprintf(stderr, "rotulus: no such picture\n");
        return 2;
    }
    if (!start(action, path)) {
        fprintf(stderr, "rotulus: %s failed\n", wire_string(action, "name"));
        return 1;
    }
    return 0;
}

static void list(const rot_config *cfg, json_t *catalog, json_t *refused, bool as_json) {
    json_t *shown[ROT_ACTIONS_SHOWN] = {0}, *items = json_array(), *action, *reason;
    rot_actions_shown(catalog, cfg->actions_enabled, shown);
    const char *id, *file;
    json_object_foreach(catalog, id, action) {
        const char *name = wire_string(action, "name"), *program = wire_string(action, "program");
        bool on = rot_actions_listed(cfg->actions_enabled, id), seen = action == shown[0] || action == shown[1];
        if (as_json) {
            json_array_append_new(items,
                                  json_pack("{s:s,s:s,s:s,s:s,s:b,s:b}", "id", id, "name", name, "program", program,
                                            "file", wire_string(action, "file"), "enabled", on, "shown", seen));
        } else {
            printf("%s\t%s\t%s\t%s\n", id, name, program, seen ? "shown" : on ? "on" : "off");
        }
    }
    if (as_json) {
        json_t *report =
            json_pack("{s:s,s:O,s:O}", "schema", "rotulus/actions-1", "actions", items, "refused", refused);
        json_dumpf(report, stdout, JSON_COMPACT);
        putchar('\n');
        json_decref(report);
    } else {
        json_object_foreach(refused, file, reason) {
            printf("refused %s (%s)\n", file, json_string_value(reason));
        }
    }
    json_decref(items);
}

int rot_cmd_actions(const rot_cli_opts *opts, const rot_config *cfg) {
    bool runs = opts->positional && !strcmp(opts->positional, "run");
    if (runs ? !opts->argument || opts->print_json : opts->positional != NULL) {
        fprintf(stderr, "rotulus: expected actions [--json] or actions run ID [PICTURE]\n");
        return 2;
    }
    json_t *refused = json_object(), *catalog = rot_actions_find(refused);
    int rc = 0;
    if (runs) {
        rc = run(cfg, catalog, refused, opts->argument, opts->value);
    } else {
        list(cfg, catalog, refused, opts->print_json);
    }
    json_decref(catalog);
    json_decref(refused);
    return rc;
}
