#define _GNU_SOURCE
#include "provider_client.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "wire.h"

enum { MANIFEST_LIMIT = 256 * 1024, MAX_ARGS = 64, MAX_PROGRESS = 4096 };

static bool reject(json_t *errors, const char *path, const char *format, ...) __attribute__((format(printf, 3, 4)));
static bool reject(json_t *errors, const char *path, const char *format, ...) {
    if (errors) {
        va_list args;
        va_start(args, format);
        json_object_set_new(errors, path, json_vsprintf(format, args));
        va_end(args);
    }
    return false;
}

bool provider_trusted(const char *path, bool directory, json_t *errors, const char *key) {
    if (!path || *path != '/' || strlen(path) >= PATH_MAX) {
        return reject(errors, key, "%s must be an absolute path shorter than PATH_MAX", path ? path : "argv[0]");
    }
    char buf[PATH_MAX];
    memcpy(buf, path, strlen(path) + 1);
    int links = 0;
    for (char *p = buf + 1;; p++) {
        if (*p && *p != '/') {
            continue;
        }
        char end = *p;
        *p = 0;
        struct stat st;
        if (lstat(buf, &st)) {
            return reject(errors, key, "%s (%s)", buf, strerror(errno));
        }
        if (st.st_uid != getuid() && st.st_uid != 0) {
            return reject(errors, key, "%s must belong to the user or root", buf);
        }
        if (S_ISLNK(st.st_mode)) {
            char target[PATH_MAX], expanded[PATH_MAX];
            ssize_t len = readlink(buf, target, sizeof target);
            if (len < 1 || len == PATH_MAX || ++links > 40) {
                return reject(errors, key, "Cannot resolve link %s (check target and loops)", buf);
            }
            target[len] = 0;
            int prefix = *target == '/' ? 0 : (int)(strrchr(buf, '/') + 1 - buf);
            *p = end;
            int n = snprintf(expanded, sizeof expanded, "%.*s%s%s", prefix, buf, target, p);
            if (n < 0 || n >= PATH_MAX) {
                return reject(errors, key, "%s resolves to an overlong path", path);
            }
            memcpy(buf, expanded, (size_t)n + 1);
            p = buf;
            continue;
        }
        if (wire_writable_by_others(&st)) {
            return reject(errors, key, "%s is writable by others", buf);
        }
        bool dir = end || directory;
        if (dir ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode)) {
            return reject(errors, key, "%s must be a %s", buf, dir ? "directory" : "regular file");
        }
        if (!end) {
            return true;
        }
        *p = end;
    }
}

static bool token(const char *s) {
    return *s && strlen(s) <= 128 &&
           strspn(s, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ._-") == strlen(s);
}

bool provider_valid_pin(const char *pin) {
    if (!*pin) {
        return true;
    }
    const char *slash = strchr(pin, '/');
    char id[129];
    if (!slash || (size_t)(slash - pin) >= sizeof id) {
        return false;
    }
    memcpy(id, pin, (size_t)(slash - pin));
    id[slash - pin] = 0;
    return token(id) && token(slash + 1);
}

json_t *provider_languages(const char *comma_separated) {
    json_t *tags = json_array();
    if (!*comma_separated) {
        return tags;
    }
    const char *start = comma_separated;
    for (;;) {
        start += strspn(start, " \t");
        size_t n = strcspn(start, ", \t");
        if (!n || json_array_append_new(tags, json_stringn(start, n))) {
            break;
        }
        start += n;
        start += strspn(start, " \t");
        if (!*start && wire_languages(tags)) {
            return tags;
        }
        if (*start != ',') {
            break;
        }
        start++;
    }
    json_decref(tags);
    return NULL;
}

bool provider_valid_text(json_t *result, json_t *params, const char *id) {
    return wire_result(result, params, id);
}

static const char *offer_error(json_t *o) {
    const char *method = wire_string(o, "method"), *slash = strchr(method, '/');
    json_t *inputs = json_object_get(o, "inputs"), *size = json_object_get(o, "download_bytes");
    bool version = slash && slash != method && slash[1] && strspn(slash + 1, "0123456789") == strlen(slash + 1);
    return !version                                           ? "method needs a name/major version"
           : !token(wire_string(o, "variant"))                ? "variant needs a nonempty identifier"
           : !*wire_string(o, "billing")                      ? "billing needs a nonempty string"
           : !*wire_string(o, "network")                      ? "network needs a nonempty string"
           : !wire_languages(json_object_get(o, "languages")) ? "languages needs an array of language tags"
           : !wire_list(json_object_get(o, "features"))       ? "features needs an array of strings"
           : !wire_list(inputs) || !json_array_size(inputs)   ? "inputs needs a nonempty array of media types"
           : size && (!json_is_integer(size) || json_integer_value(size) < 0)
               ? "download_bytes must be a nonnegative integer"
           : (size || json_object_get(o, "license")) && !*wire_string(o, "license") ? "license needs a nonempty string"
                                                                                    : NULL;
}

static bool valid(json_t *m, json_t *errors, const char *key) {
    json_t *argv = json_object_get(m, "argv"), *offers = json_object_get(m, "offers");
    const char *path = json_string_value(json_array_get(argv, 0));
    const char *problem = strcmp(wire_string(m, "schema"), "provider/1") ? "schema must be provider/1"
                          : !token(wire_string(m, "id"))                 ? "id must be a nonempty identifier"
                          : !*wire_string(m, "name")                     ? "name needs a nonempty string"
                          : !wire_list(argv) || !path || json_array_size(argv) > MAX_ARGS
                              ? "argv needs 1 to 64 nonempty strings"
                              : NULL;
    if (problem) {
        return reject(errors, key, "%s", problem);
    }
    if (!provider_trusted(path, false, errors, key)) {
        return false;
    }
    if (access(path, X_OK)) {
        return reject(errors, key, "argv[0] %s is not executable", path);
    }
    if (!json_array_size(offers)) {
        return reject(errors, key, "offers must be a nonempty array");
    }
    size_t i;
    json_t *o;
    json_array_foreach(offers, i, o) {
        const char *reason = offer_error(o);
        if (reason) {
            return reject(errors, key, "offers[%zu].%s", i, reason);
        }
        for (size_t j = 0; j < i; j++) {
            json_t *prior = json_array_get(offers, j);
            if (!strcmp(wire_string(o, "method"), wire_string(prior, "method")) &&
                !strcmp(wire_string(o, "variant"), wire_string(prior, "variant"))) {
                return reject(errors, key, "offers[%zu] duplicates method and variant of offers[%zu]", i, j);
            }
        }
    }
    return true;
}

json_t *provider_manifest(const char *path, json_t *errors) {
    struct stat st;
    if (!provider_trusted(path, false, errors, path)) {
        return NULL;
    }
    if (stat(path, &st) || st.st_size > MANIFEST_LIMIT) {
        reject(errors, path, "Manifest must be readable and at most 256 KiB");
        return NULL;
    }
    json_error_t error;
    json_t *m = json_load_file(path, JSON_REJECT_DUPLICATES, &error);
    if (!m) {
        reject(errors, path, "JSON line %d (%s)", error.line, error.text);
    } else if (valid(m, errors, path)) {
        return m;
    }
    json_decref(m);
    return NULL;
}

static void scan(json_t *catalog, json_t *errors, const char *root, const char *suffix) {
    char dir[PATH_MAX];
    int n = snprintf(dir, sizeof dir, "%s/%s", root, suffix);
    if (n < 0 || (size_t)n >= sizeof dir || (access(dir, F_OK) && errno == ENOENT) ||
        !provider_trusted(dir, true, errors, dir)) {
        return;
    }
    struct dirent **entries = NULL;
    int count = scandir(dir, &entries, NULL, alphasort);
    if (count < 0) {
        reject(errors, dir, "Cannot list directory (%s)", strerror(errno));
    }
    for (int i = 0; i < count; i++) {
        const char *name = entries[i]->d_name;
        char path[PATH_MAX];
        n = snprintf(path, sizeof path, "%s/%s", dir, name);
        if (n > 0 && (size_t)n < sizeof path && strlen(name) > 5 && !strcmp(name + strlen(name) - 5, ".json")) {
            json_t *m = provider_manifest(path, errors);
            if (m && !json_object_get(catalog, wire_string(m, "id"))) {
                json_object_set(catalog, wire_string(m, "id"), m);
            } else if (m) {
                reject(errors, path, "id %s already found in an earlier manifest", wire_string(m, "id"));
            }
            json_decref(m);
        }
        free(entries[i]);
    }
    free(entries);
}

json_t *provider_discover(json_t *errors) {
    json_t *catalog = json_object();
    const char *ai = getenv("XDG_AI_HOME"), *home = getenv("HOME"), *dirs = getenv("XDG_DATA_DIRS");
    if (ai && *ai) {
        scan(catalog, errors, ai, "providers");
    } else if (home) {
        scan(catalog, errors, home, ".local/ai/providers");
    }
    const char *data = getenv("XDG_DATA_HOME");
    if (data && *data) {
        scan(catalog, errors, data, "ai/providers");
    } else if (home) {
        scan(catalog, errors, home, ".local/share/ai/providers");
    }
    char *list = strdup(dirs && *dirs ? dirs : "/usr/local/share:/usr/share");
    char *cursor = list, *dir;
    while ((dir = strsep(&cursor, ":"))) {
        if (*dir) {
            scan(catalog, errors, dir, "ai/providers");
        }
    }
    free(list);
    return catalog;
}

bool provider_select(json_t *catalog, const char *method, json_t *languages, json_t *require, const char *pin,
                     provider_choice *out) {
    const char *id;
    json_t *m, *o;
    size_t i;
    json_object_foreach(catalog, id, m) {
        json_array_foreach(json_object_get(m, "offers"), i, o) {
            const char *variant = wire_string(o, "variant");
            if (pin ? (strncmp(pin, id, strlen(id)) || pin[strlen(id)] != '/' || strcmp(pin + strlen(id) + 1, variant))
                    : strcmp(wire_string(o, "network"), "none")) {
                continue;
            }
            json_t *png = json_pack("[s]", "image/png");
            bool match = !strcmp(wire_string(o, "billing"), "free") && !strcmp(method, wire_string(o, "method")) &&
                         wire_coverage(languages, json_object_get(o, "languages")) &&
                         wire_subset(require, json_object_get(o, "features")) &&
                         (strcmp(method, PROVIDER_TEXT) || wire_subset(png, json_object_get(o, "inputs")));
            json_decref(png);
            if (match) {
                *out = (provider_choice){.manifest = m, .offer = o};
                return true;
            }
        }
    }
    return false;
}

struct provider_session {
    pid_t pid;
    int fd;
    provider_mode mode;
    provider_state state;
    const char *problem;
    int64_t deadline;
    int loading_limit;
    int64_t loading_start;
    provider_progress progress;
    void *user;
    json_t *manifest, *offer, *params, *reply;
    char *sendbuf, *buf;
    size_t sent, len, capacity, lines, total;
    unsigned long long serial;
    char id[32];
    bool finishing, shutdown, cancelling;
};

static int64_t now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static provider_state stop(provider_session *s, provider_state state) {
    if (s->pid > 0) {
        kill(-s->pid, SIGKILL);
        kill(s->pid, SIGKILL);
    }
    s->state = state;
    return state;
}

static void *reap(void *ptr) {
    pid_t pid = (pid_t)(intptr_t)ptr;
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
    }
    return NULL;
}

void provider_close(provider_session *s) {
    if (!s) {
        return;
    }
    stop(s, PROVIDER_EOF);
    if (s->fd >= 0) {
        close(s->fd);
    }
    if (s->pid > 0 && waitpid(s->pid, NULL, WNOHANG) == 0) {
        pthread_t tid;
        if (!pthread_create(&tid, NULL, reap, (void *)(intptr_t)s->pid)) {
            pthread_detach(tid);
        } else {
            reap((void *)(intptr_t)s->pid);
        }
    }
    free(s->buf);
    free(s->sendbuf);
    json_decref(s->manifest);
    json_decref(s->offer);
    json_decref(s->params);
    json_decref(s->reply);
    free(s);
}

static pid_t launch(provider_choice choice, provider_mode mode, int fd) {
    json_t *args = json_object_get(choice.manifest, "argv");
    char *argv[MAX_ARGS + 4] = {0};
    size_t i;
    json_t *v;
    json_array_foreach(args, i, v) {
        argv[i] = strdup(json_string_value(v));
    }
    size_t count = json_array_size(args);
    argv[count++] = strdup(mode == PROVIDER_SERVE ? "serve" : mode == PROVIDER_ENABLE ? "enable" : "status");
    if (mode != PROVIDER_SERVE) {
        argv[count++] = strdup(wire_string(choice.offer, "method"));
        argv[count++] = strdup(wire_string(choice.offer, "variant"));
    }
    pid_t pid = -1;
    for (i = 0; i < count; i++) {
        if (!argv[i]) {
            goto done;
        }
    }
    pid = fork();
    if (pid == 0) {
        if (setpgid(0, 0) || dup2(fd, 0) < 0 || dup2(fd, 1) < 0) {
            _exit(126);
        }
        close_range(3, UINT_MAX, 0);
        execv(argv[0], argv);
        _exit(127);
    }
    if (pid > 0) {
        setpgid(pid, pid);
    }
done:
    for (i = 0; i < count; i++) {
        free(argv[i]);
    }
    return pid;
}

provider_session *provider_open(provider_choice choice, provider_mode mode, int timeout_ms, provider_progress progress,
                                void *user) {
    bool listed = false;
    size_t index;
    json_t *offer;
    json_array_foreach(json_object_get(choice.manifest, "offers"), index, offer) {
        if (offer == choice.offer) {
            listed = true;
        }
    }
    if (!listed || strcmp(wire_string(choice.offer, "billing"), "free") || !valid(choice.manifest, NULL, NULL) ||
        timeout_ms <= 0) {
        return NULL;
    }
    provider_session *s = calloc(1, sizeof *s);
    if (!s) {
        return NULL;
    }
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) {
        free(s);
        return NULL;
    }
    s->fd = pair[0];
    s->pid = launch(choice, mode, pair[1]);
    close(pair[1]);
    if (s->pid < 0 || fcntl(s->fd, F_SETFL, O_NONBLOCK) < 0) {
        provider_close(s);
        return NULL;
    }
    s->manifest = json_incref(choice.manifest);
    s->offer = json_incref(choice.offer);
    s->mode = mode;
    s->state = mode == PROVIDER_SERVE ? PROVIDER_IDLE : PROVIDER_PENDING;
    s->progress = progress;
    s->user = user;
    s->deadline = now() + timeout_ms;
    s->finishing = mode != PROVIDER_SERVE;
    return s;
}

static bool queue(provider_session *s, json_t *req) {
    char *data = req ? json_dumps(req, JSON_COMPACT) : NULL;
    json_decref(req);
    if (!data) {
        return false;
    }
    size_t len = strlen(data);
    if (len >= WIRE_REQUEST) {
        free(data);
        return false;
    }
    char *buf = realloc(data, len + 2);
    if (!buf) {
        free(data);
        return false;
    }
    buf[len] = '\n';
    buf[len + 1] = 0;
    s->sendbuf = buf;
    s->sent = 0;
    return true;
}

bool provider_call(provider_session *s, json_t *params, int timeout_ms) {
    if (s->state != PROVIDER_IDLE || s->finishing || timeout_ms <= 0 || !json_is_object(params) ||
        strcmp(wire_string(params, "variant"), wire_string(s->offer, "variant"))) {
        return false;
    }
    int n = snprintf(s->id, sizeof s->id, "%llu", ++s->serial);
    if (n <= 0 || (size_t)n >= sizeof s->id ||
        !queue(s, json_pack("{s:s,s:s,s:s,s:O}", "jsonrpc", "2.0", "id", s->id, "method",
                            wire_string(s->offer, "method"), "params", params))) {
        return false;
    }
    s->params = json_incref(params);
    s->state = PROVIDER_PENDING;
    s->deadline = now() + timeout_ms;
    s->total = 0;
    s->lines = 0;
    return true;
}

void provider_allow_loading(provider_session *s, int limit_ms) {
    if (s->mode == PROVIDER_SERVE && !s->serial && limit_ms > 0) {
        s->loading_limit = limit_ms;
    }
}

static void loading_progress(provider_session *s, const char *stage) {
    if (s->serial != 1 || !s->loading_limit || s->cancelling) {
        return;
    }
    if (!strcmp(stage, "loading")) {
        if (!s->loading_start) {
            s->loading_start = now();
            s->deadline += s->loading_limit;
        }
    } else if (s->loading_start) {
        int64_t elapsed = now() - s->loading_start;
        if (elapsed < s->loading_limit) {
            s->deadline -= s->loading_limit - elapsed;
        }
        s->loading_limit = 0;
    }
}

void provider_finish(provider_session *s) {
    s->finishing = true;
    if (s->state == PROVIDER_IDLE) {
        s->state = PROVIDER_PENDING;
        s->deadline = now() + 2000;
    }
    if (!s->sendbuf && !s->shutdown) {
        shutdown(s->fd, SHUT_WR);
        s->shutdown = true;
    }
}

void provider_cancel(provider_session *s) {
    if (s->state != PROVIDER_PENDING || s->cancelling) {
        return;
    }
    s->cancelling = true;
    if (s->sendbuf || s->finishing ||
        !queue(s,
               json_pack("{s:s,s:s,s:{s:s}}", "jsonrpc", "2.0", "method", "$/cancelRequest", "params", "id", s->id))) {
        stop(s, PROVIDER_CANCELLED);
        return;
    }
    int64_t grace = now() + 250;
    if (s->deadline > grace) {
        s->deadline = grace;
    }
}

int provider_prepare_poll(provider_session *s, struct pollfd *fd) {
    *fd = (struct pollfd){.fd = s->fd, .events = (short)(POLLIN | (s->sendbuf ? POLLOUT : 0))};
    if (s->state != PROVIDER_PENDING) {
        return 0;
    }
    int64_t left = s->deadline - now();
    return left > INT_MAX ? INT_MAX : left > 0 ? (int)left : 0;
}

static const char *accept_line(provider_session *s, json_t *obj) {
    if (!json_is_object(obj) || s->reply || ++s->lines > MAX_PROGRESS) {
        return !json_is_object(obj) ? "expected a UTF-8 JSON object"
               : s->reply           ? "duplicate answer"
                                    : "too many progress records";
    }
    json_t *progress = NULL;
    if (s->mode == PROVIDER_SERVE) {
        if (!s->params || strcmp(wire_string(obj, "jsonrpc"), "2.0")) {
            return "expected JSON-RPC 2.0 response";
        }
        if (json_object_get(obj, "method")) {
            progress = json_object_get(obj, "params");
            if (strcmp(wire_string(obj, "method"), "progress") || json_object_get(obj, "id") ||
                strcmp(wire_string(progress, "id"), s->id)) {
                return "invalid progress method or request id";
            }
        } else {
            json_t *result = json_object_get(obj, "result"), *err = json_object_get(obj, "error");
            if (strcmp(wire_string(obj, "id"), s->id) || !!result == !!err) {
                return strcmp(wire_string(obj, "id"), s->id) ? "wrong response id"
                                                             : "expected exactly one result or error";
            }
            if (result && !strcmp(wire_string(s->offer, "method"), PROVIDER_TEXT) &&
                !wire_result(result, s->params, wire_string(s->manifest, "id"))) {
                return "invalid text-recognition/1 result (check metadata, spans and requirements)";
            }
            if (err && (!json_is_integer(json_object_get(err, "code")) || !*wire_string(err, "message") ||
                        (json_integer_value(json_object_get(err, "code")) == -32000 &&
                         !*wire_string(json_object_get(err, "data"), "reason")))) {
                return "invalid RPC error code, message or reason";
            }
        }
    } else if (json_object_get(obj, "stage") && s->mode == PROVIDER_ENABLE) {
        progress = obj;
    } else {
        const char *state = wire_string(obj, "state");
        if ((strcmp(state, "ready") &&
             (!*wire_string(obj, "reason") ||
              (strcmp(state, "not-enabled") && strcmp(state, "damaged") && strcmp(state, "unavailable")))) ||
            (json_object_get(obj, "languages") && !wire_languages(json_object_get(obj, "languages")))) {
            return "invalid status state, reason or languages";
        }
    }
    if (progress) {
        json_t *done = json_object_get(progress, "done"), *total = json_object_get(progress, "total");
        if (!*wire_string(progress, "stage") || (done && (!json_is_integer(done) || json_integer_value(done) < 0)) ||
            (total && (!json_is_integer(total) || json_integer_value(total) < json_integer_value(done))) ||
            (s->mode == PROVIDER_ENABLE && (!done || !total || !*wire_string(progress, "license")))) {
            return "invalid progress stage, counts or license";
        }
        loading_progress(s, wire_string(progress, "stage"));
        if (s->progress) {
            s->progress(s->user, progress);
        }
    } else {
        s->reply = json_incref(obj);
    }
    return NULL;
}

static bool receive(provider_session *s, const char *buf, size_t n) {
    s->total += n;
    if (s->total > WIRE_REPLY) {
        return false;
    }
    if (s->len + n > s->capacity) {
        size_t capacity = (s->len + n) * 2;
        char *data = realloc(s->buf, capacity);
        if (!data) {
            return false;
        }
        s->buf = data;
        s->capacity = capacity;
    }
    memcpy(s->buf + s->len, buf, n);
    size_t scanned = s->len;
    s->len += n;
    char *end;
    while ((end = memchr(s->buf + scanned, '\n', s->len - scanned))) {
        size_t len = (size_t)(end - s->buf);
        json_t *obj = json_loadb(s->buf, len, JSON_REJECT_DUPLICATES, NULL);
        s->problem = accept_line(s, obj);
        json_decref(obj);
        if (s->problem) {
            return false;
        }
        s->len -= len + 1;
        memmove(s->buf, end + 1, s->len);
        scanned = 0;
    }
    return !s->reply || !s->len;
}

const char *provider_problem(const provider_session *s) {
    return !s                             ? "cannot start provider"
           : s->state == PROVIDER_TIMEOUT ? "deadline exceeded"
           : s->state == PROVIDER_LOST    ? "process disconnected before replying"
           : s->problem                   ? s->problem
                                          : "incomplete, oversized or unexpected output";
}

provider_state provider_step(provider_session *s) {
    if (s->state != PROVIDER_PENDING) {
        return s->state;
    }
    if (now() >= s->deadline) {
        return stop(s, s->cancelling ? PROVIDER_CANCELLED : PROVIDER_TIMEOUT);
    }
    if (s->sendbuf) {
        size_t len = strlen(s->sendbuf);
        ssize_t n = send(s->fd, s->sendbuf + s->sent, len - s->sent, MSG_NOSIGNAL);
        if (n < 0 && errno != EAGAIN && errno != EINTR) {
            return stop(s, PROVIDER_LOST);
        }
        if (n > 0) {
            s->sent += (size_t)n;
        }
        if (s->sent == len) {
            free(s->sendbuf);
            s->sendbuf = NULL;
        }
    }
    if (s->finishing) {
        provider_finish(s);
    }
    char buf[16384];
    ssize_t n = recv(s->fd, buf, sizeof buf, 0);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
        return s->state;
    }
    if (n < 0) {
        return stop(s, PROVIDER_LOST);
    }
    if (!n) {
        if (s->len) {
            return stop(s, PROVIDER_INVALID);
        }
        if (s->reply) {
            return s->state = PROVIDER_REPLY;
        }
        if (s->finishing && !s->params && s->mode == PROVIDER_SERVE) {
            return s->state = PROVIDER_EOF;
        }
        return stop(s, PROVIDER_LOST);
    }
    if (!receive(s, buf, (size_t)n)) {
        return stop(s, PROVIDER_INVALID);
    }
    if (s->reply && !s->finishing) {
        s->state = PROVIDER_REPLY;
    }
    return s->state;
}

json_t *provider_take(provider_session *s) {
    if (s->state != PROVIDER_REPLY) {
        return NULL;
    }
    json_t *obj = s->reply;
    s->reply = NULL;
    json_decref(s->params);
    s->params = NULL;
    s->state = s->finishing ? PROVIDER_EOF : PROVIDER_IDLE;
    if (s->cancelling) {
        stop(s, PROVIDER_CANCELLED);
    }
    return obj;
}
