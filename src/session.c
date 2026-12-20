#define _GNU_SOURCE

#include "session.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum {
    ROT_SESSION_PATH_CAP = 4096,
    ROT_SESSION_FILE_CAP = 4096,
};

static bool mkdir_p_private(const char *dir) {
    if (dir == NULL || dir[0] == '\0') {
        return false;
    }
    char tmp[ROT_SESSION_PATH_CAP];
    int n = snprintf(tmp, sizeof tmp, "%s", dir);
    if (n <= 0 || (size_t)n >= sizeof tmp) {
        return false;
    }
    for (char *p = tmp + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0700) != 0 && errno != EEXIST) {
                return false;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0700) != 0 && errno != EEXIST) {
        return false;
    }
    struct stat st = {0};
    return stat(dir, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool join_path(const char *dir, const char *name, char *out, size_t cap) {
    int n = snprintf(out, cap, "%s/%s", dir, name);
    return n > 0 && (size_t)n < cap;
}

bool rot_session_default_dir(char *buf, size_t cap) {
    if (buf == NULL || cap == 0U) {
        return false;
    }
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    int n = 0;
    if (xdg != NULL && xdg[0] != '\0') {
        n = snprintf(buf, cap, "%s/rotulus", xdg);
    } else {
        n = snprintf(buf, cap, "/tmp/rotulus-%u", (unsigned)getuid());
    }
    return n > 0 && (size_t)n < cap;
}

int64_t rot_session_now_ms(void) {
    struct timespec ts = {0};
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000L);
}

bool rot_session_pid_alive(pid_t pid) {
    if (pid <= 0) {
        return false;
    }
    if (kill(pid, 0) != 0) {
        return errno == EPERM;
    }
    char proc_path[64];
    int n = snprintf(proc_path, sizeof proc_path, "/proc/%ld/stat", (long)pid);
    if (n > 0 && (size_t)n < sizeof proc_path) {
        FILE *fp = fopen(proc_path, "r");
        if (fp != NULL) {
            char buf[512];
            size_t got = fread(buf, 1U, sizeof buf - 1U, fp);
            fclose(fp);
            buf[got] = '\0';
            /* Process comm is wrapped in parentheses and may contain spaces or ')'. */
            const char *rparen = strrchr(buf, ')');
            if (rparen != NULL && rparen[1] == ' ' && (rparen[2] == 'Z' || rparen[2] == 'X')) {
                return false;
            }
        }
    }
    return true;
}

static void skip_ws(const char *s, size_t len, size_t *pos) {
    while (*pos < len && isspace((unsigned char)s[*pos])) {
        *pos += 1U;
    }
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

static bool parse_json_string(const char *s, size_t len, size_t *pos, char *out, size_t out_cap) {
    if (*pos >= len || s[*pos] != '"' || out_cap == 0U) {
        return false;
    }
    *pos += 1U;
    size_t w = 0U;
    while (*pos < len) {
        char c = s[*pos];
        *pos += 1U;
        if (c == '"') {
            out[w] = '\0';
            return true;
        }
        if ((unsigned char)c < 0x20U) {
            return false;
        }
        if (c == '\\') {
            if (*pos >= len) {
                return false;
            }
            char esc = s[*pos];
            *pos += 1U;
            switch (esc) {
            case '"':
            case '\\':
            case '/':
                c = esc;
                break;
            case 'b':
                c = '\b';
                break;
            case 'f':
                c = '\f';
                break;
            case 'n':
                c = '\n';
                break;
            case 'r':
                c = '\r';
                break;
            case 't':
                c = '\t';
                break;
            case 'u': {
                if (*pos + 4U > len) {
                    return false;
                }
                int h0 = hex_digit(s[*pos + 0U]);
                int h1 = hex_digit(s[*pos + 1U]);
                int h2 = hex_digit(s[*pos + 2U]);
                int h3 = hex_digit(s[*pos + 3U]);
                if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) {
                    return false;
                }
                int code = (h0 << 12) | (h1 << 8) | (h2 << 4) | h3;
                if (code <= 0 || code > 0x7F) {
                    return false;
                }
                c = (char)code;
                *pos += 4U;
                break;
            }
            default:
                return false;
            }
        }
        if (w + 1U >= out_cap) {
            return false;
        }
        out[w++] = c;
    }
    return false;
}

static bool parse_json_i64(const char *s, size_t len, size_t *pos, int64_t *out) {
    size_t start = *pos;
    if (start >= len || !isdigit((unsigned char)s[start])) {
        return false;
    }
    if (s[start] == '0' && start + 1U < len && isdigit((unsigned char)s[start + 1U])) {
        return false;
    }
    uint64_t acc = 0U;
    while (*pos < len && isdigit((unsigned char)s[*pos])) {
        uint64_t digit = (uint64_t)(s[*pos] - '0');
        if (acc > ((uint64_t)INT64_MAX - digit) / 10U) {
            return false;
        }
        acc = acc * 10U + digit;
        *pos += 1U;
    }
    if (*pos < len && (s[*pos] == '.' || s[*pos] == 'e' || s[*pos] == 'E')) {
        return false;
    }
    *out = (int64_t)acc;
    return true;
}

static bool parse_json_null(const char *s, size_t len, size_t *pos) {
    if (*pos + 4U > len || memcmp(s + *pos, "null", 4U) != 0) {
        return false;
    }
    *pos += 4U;
    return true;
}

bool rot_session_parse_json(const char *json, size_t len, rot_session_info *out) {
    if (json == NULL || out == NULL) {
        return false;
    }
    size_t pos = 0U;
    skip_ws(json, len, &pos);
    if (pos >= len || json[pos] != '{') {
        return false;
    }
    pos += 1U;

    rot_session_info parsed = {0};
    bool seen_schema = false;
    bool seen_pid = false;
    bool seen_phase = false;
    bool seen_geometry = false;
    bool seen_started = false;

    skip_ws(json, len, &pos);
    if (pos >= len || json[pos] == '}') {
        return false;
    }

    for (;;) {
        char key[64];
        if (!parse_json_string(json, len, &pos, key, sizeof key)) {
            return false;
        }
        skip_ws(json, len, &pos);
        if (pos >= len || json[pos] != ':') {
            return false;
        }
        pos += 1U;
        skip_ws(json, len, &pos);

        if (strcmp(key, "schema") == 0) {
            char schema[64];
            if (seen_schema || !parse_json_string(json, len, &pos, schema, sizeof schema) ||
                strcmp(schema, ROT_SESSION_SCHEMA) != 0) {
                return false;
            }
            seen_schema = true;
        } else if (strcmp(key, "pid") == 0) {
            int64_t v = 0;
            if (seen_pid || !parse_json_i64(json, len, &pos, &v) || v <= 0 || (int64_t)(pid_t)v != v) {
                return false;
            }
            parsed.pid = (pid_t)v;
            seen_pid = true;
        } else if (strcmp(key, "phase") == 0) {
            if (seen_phase || !parse_json_string(json, len, &pos, parsed.phase, sizeof parsed.phase) ||
                parsed.phase[0] == '\0') {
                return false;
            }
            seen_phase = true;
        } else if (strcmp(key, "geometry") == 0) {
            if (seen_geometry) {
                return false;
            }
            if (pos < len && json[pos] == 'n') {
                if (!parse_json_null(json, len, &pos)) {
                    return false;
                }
                parsed.geometry[0] = '\0';
                parsed.has_geometry = false;
            } else {
                if (!parse_json_string(json, len, &pos, parsed.geometry, sizeof parsed.geometry)) {
                    return false;
                }
                parsed.has_geometry = parsed.geometry[0] != '\0';
            }
            seen_geometry = true;
        } else if (strcmp(key, "started_at") == 0) {
            int64_t v = 0;
            if (seen_started || !parse_json_i64(json, len, &pos, &v) || v < 0) {
                return false;
            }
            parsed.started_at_ms = v;
            seen_started = true;
        } else {
            return false;
        }

        skip_ws(json, len, &pos);
        if (pos >= len) {
            return false;
        }
        if (json[pos] == '}') {
            pos += 1U;
            break;
        }
        if (json[pos] != ',') {
            return false;
        }
        pos += 1U;
        skip_ws(json, len, &pos);
    }

    skip_ws(json, len, &pos);
    if (pos != len || !seen_schema || !seen_pid || !seen_phase) {
        return false;
    }
    *out = parsed;
    return true;
}

static void write_json_escaped(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const char *p = s; *p != '\0'; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            fputc('\\', fp);
            fputc((int)c, fp);
        } else if (c == '\b') {
            fputs("\\b", fp);
        } else if (c == '\f') {
            fputs("\\f", fp);
        } else if (c == '\n') {
            fputs("\\n", fp);
        } else if (c == '\r') {
            fputs("\\r", fp);
        } else if (c == '\t') {
            fputs("\\t", fp);
        } else if (c < 0x20U) {
            fprintf(fp, "\\u%04x", (unsigned)c);
        } else {
            fputc((int)c, fp);
        }
    }
    fputc('"', fp);
}

void rot_session_write_json(FILE *fp, const rot_session_info *info) {
    if (fp == NULL || info == NULL) {
        return;
    }
    fputs("{\"schema\": \"" ROT_SESSION_SCHEMA "\", \"pid\": ", fp);
    fprintf(fp, "%ld, \"phase\": ", (long)info->pid);
    write_json_escaped(fp, info->phase);
    fputs(", \"geometry\": ", fp);
    if (info->has_geometry && info->geometry[0] != '\0') {
        write_json_escaped(fp, info->geometry);
    } else {
        fputs("null", fp);
    }
    fprintf(fp, ", \"started_at\": %" PRId64 "}\n", info->started_at_ms);
}

static bool write_file_atomic(const char *dir, const char *filename, const char *payload, size_t len) {
    char final_path[ROT_SESSION_PATH_CAP];
    char tmp_name[128];
    char tmp_path[ROT_SESSION_PATH_CAP];
    if (!join_path(dir, filename, final_path, sizeof final_path)) {
        return false;
    }
    int n = snprintf(tmp_name, sizeof tmp_name, ".%s.%ld.tmp", filename, (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof tmp_name || !join_path(dir, tmp_name, tmp_path, sizeof tmp_path)) {
        return false;
    }
    (void)unlink(tmp_path);
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    size_t off = 0U;
    while (off < len) {
        ssize_t wrote = write(fd, payload + off, len - off);
        if (wrote < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            (void)unlink(tmp_path);
            return false;
        }
        off += (size_t)wrote;
    }
    if (close(fd) != 0) {
        (void)unlink(tmp_path);
        return false;
    }
    if (rename(tmp_path, final_path) != 0) {
        (void)unlink(tmp_path);
        return false;
    }
    return true;
}

static bool write_session_json_atomic(const char *dir, const rot_session_info *info) {
    char buf[1024];
    FILE *fp = fmemopen(buf, sizeof buf - 1U, "w");
    if (fp == NULL) {
        return false;
    }
    rot_session_write_json(fp, info);
    bool err = ferror(fp) != 0;
    long size = ftell(fp);
    if (fclose(fp) != 0 || err || size <= 0 || (size_t)size >= sizeof buf) {
        return false;
    }
    return write_file_atomic(dir, "session.json", buf, (size_t)size);
}

static bool write_session_pid_atomic(const char *dir, pid_t pid) {
    char buf[64];
    int n = snprintf(buf, sizeof buf, "%ld\n", (long)pid);
    if (n <= 0 || (size_t)n >= sizeof buf) {
        return false;
    }
    return write_file_atomic(dir, "session.pid", buf, (size_t)n);
}

static bool read_file_bounded(const char *path, char *buf, size_t cap, size_t *out_len, bool *out_missing,
                              int64_t *out_mtime_ms) {
    *out_missing = false;
    if (out_mtime_ms != NULL) {
        *out_mtime_ms = 0;
    }
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {
            *out_missing = true;
        }
        return false;
    }
    if (out_mtime_ms != NULL) {
        struct stat st = {0};
        if (fstat(fd, &st) == 0) {
            *out_mtime_ms = (int64_t)st.st_mtim.tv_sec * 1000 + (int64_t)(st.st_mtim.tv_nsec / 1000000L);
        }
    }
    size_t total = 0U;
    while (total + 1U < cap) {
        ssize_t got = read(fd, buf + total, cap - 1U - total);
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            return false;
        }
        if (got == 0) {
            break;
        }
        total += (size_t)got;
    }
    char extra = 0;
    ssize_t tail = read(fd, &extra, 1U);
    close(fd);
    if (tail > 0) {
        return false;
    }
    buf[total] = '\0';
    *out_len = total;
    return true;
}

static bool parse_pid_text(const char *buf, size_t len, pid_t *out_pid) {
    size_t pos = 0U;
    skip_ws(buf, len, &pos);
    if (pos >= len || !isdigit((unsigned char)buf[pos])) {
        return false;
    }
    int64_t val = 0;
    if (!parse_json_i64(buf, len, &pos, &val) || val <= 0 || (int64_t)(pid_t)val != val) {
        return false;
    }
    skip_ws(buf, len, &pos);
    if (pos != len) {
        return false;
    }
    *out_pid = (pid_t)val;
    return true;
}

static bool lock_session_dir(const char *dir, bool create_dir, int *out_fd, bool *out_missing_dir) {
    *out_fd = -1;
    if (out_missing_dir != NULL) {
        *out_missing_dir = false;
    }
    if (create_dir) {
        if (!mkdir_p_private(dir)) {
            return false;
        }
    } else {
        struct stat st = {0};
        if (stat(dir, &st) != 0) {
            if (errno == ENOENT && out_missing_dir != NULL) {
                *out_missing_dir = true;
            }
            return false;
        }
        if (!S_ISDIR(st.st_mode)) {
            return false;
        }
    }
    char lock_path[ROT_SESSION_PATH_CAP];
    if (!join_path(dir, "session.lock", lock_path, sizeof lock_path)) {
        return false;
    }
    int fd = open(lock_path, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    while (flock(fd, LOCK_EX) != 0) {
        if (errno != EINTR) {
            close(fd);
            return false;
        }
    }
    *out_fd = fd;
    return true;
}

static void unlock_session_dir(int fd) {
    if (fd >= 0) {
        (void)flock(fd, LOCK_UN);
        close(fd);
    }
}

static rot_session_result read_active_locked(const char *dir, rot_session_info *out_info, bool *out_from_json) {
    if (out_from_json != NULL) {
        *out_from_json = false;
    }
    char json_path[ROT_SESSION_PATH_CAP];
    char pid_path[ROT_SESSION_PATH_CAP];
    if (!join_path(dir, "session.json", json_path, sizeof json_path) ||
        !join_path(dir, "session.pid", pid_path, sizeof pid_path)) {
        return ROT_SESSION_ERR_IO;
    }

    char buf[ROT_SESSION_FILE_CAP];
    size_t len = 0U;
    bool missing = false;
    if (read_file_bounded(json_path, buf, sizeof buf, &len, &missing, NULL)) {
        rot_session_info info = {0};
        if (rot_session_parse_json(buf, len, &info) && rot_session_pid_alive(info.pid)) {
            *out_info = info;
            if (out_from_json != NULL) {
                *out_from_json = true;
            }
            return ROT_SESSION_OK;
        }
        (void)unlink(json_path);
    } else if (!missing) {
        (void)unlink(json_path);
    }

    int64_t mtime_ms = 0;
    if (read_file_bounded(pid_path, buf, sizeof buf, &len, &missing, &mtime_ms)) {
        pid_t pid = 0;
        if (parse_pid_text(buf, len, &pid) && rot_session_pid_alive(pid)) {
            rot_session_info info = {0};
            info.pid = pid;
            snprintf(info.phase, sizeof info.phase, "capturing");
            info.has_geometry = false;
            info.started_at_ms = mtime_ms;
            *out_info = info;
            return ROT_SESSION_OK;
        }
        (void)unlink(pid_path);
    } else if (!missing) {
        (void)unlink(pid_path);
    }

    return ROT_SESSION_NONE;
}

static bool resolve_dir_arg(const char *dir, char *out, size_t cap) {
    if (dir != NULL && dir[0] != '\0') {
        int n = snprintf(out, cap, "%s", dir);
        return n > 0 && (size_t)n < cap;
    }
    return rot_session_default_dir(out, cap);
}

static bool fill_info_fields(rot_session_info *info, pid_t pid, const char *phase, const char *geometry,
                             int64_t started_at_ms) {
    if (phase == NULL || phase[0] == '\0') {
        return false;
    }
    int pn = snprintf(info->phase, sizeof info->phase, "%s", phase);
    if (pn <= 0 || (size_t)pn >= sizeof info->phase) {
        return false;
    }
    if (geometry != NULL && geometry[0] != '\0') {
        int gn = snprintf(info->geometry, sizeof info->geometry, "%s", geometry);
        if (gn <= 0 || (size_t)gn >= sizeof info->geometry) {
            return false;
        }
        info->has_geometry = true;
    } else {
        info->geometry[0] = '\0';
        info->has_geometry = false;
    }
    info->pid = pid;
    info->started_at_ms = started_at_ms;
    return true;
}

rot_session_result rot_session_claim_at(const char *dir, const char *phase, const char *geometry,
                                        rot_session_handle *out_handle, pid_t *out_conflict_pid) {
    if (out_handle == NULL || phase == NULL || phase[0] == '\0') {
        return ROT_SESSION_ERR_INVALID;
    }
    if (out_conflict_pid != NULL) {
        *out_conflict_pid = 0;
    }
    char resolved[sizeof out_handle->dir];
    if (!resolve_dir_arg(dir, resolved, sizeof resolved)) {
        return ROT_SESSION_ERR_INVALID;
    }
    int64_t now_ms = rot_session_now_ms();
    rot_session_info info = {0};
    if (!fill_info_fields(&info, getpid(), phase, geometry, now_ms)) {
        return ROT_SESSION_ERR_INVALID;
    }

    int lock_fd = -1;
    if (!lock_session_dir(resolved, true, &lock_fd, NULL)) {
        return ROT_SESSION_ERR_IO;
    }

    rot_session_info existing = {0};
    rot_session_result rd = read_active_locked(resolved, &existing, NULL);
    if (rd == ROT_SESSION_OK) {
        if (out_conflict_pid != NULL) {
            *out_conflict_pid = existing.pid;
        }
        unlock_session_dir(lock_fd);
        return ROT_SESSION_CONFLICT;
    }
    if (rd != ROT_SESSION_NONE) {
        unlock_session_dir(lock_fd);
        return rd;
    }

    if (!write_session_pid_atomic(resolved, info.pid)) {
        unlock_session_dir(lock_fd);
        return ROT_SESSION_ERR_IO;
    }
    if (!write_session_json_atomic(resolved, &info)) {
        char pid_path[ROT_SESSION_PATH_CAP];
        if (join_path(resolved, "session.pid", pid_path, sizeof pid_path)) {
            (void)unlink(pid_path);
        }
        unlock_session_dir(lock_fd);
        return ROT_SESSION_ERR_IO;
    }

    unlock_session_dir(lock_fd);

    memset(out_handle, 0, sizeof *out_handle);
    snprintf(out_handle->dir, sizeof out_handle->dir, "%s", resolved);
    out_handle->owner_pid = info.pid;
    out_handle->started_at_ms = info.started_at_ms;
    out_handle->active = true;
    return ROT_SESSION_OK;
}

rot_session_result rot_session_update(rot_session_handle *handle, const char *phase, const char *geometry) {
    if (handle == NULL || !handle->active || phase == NULL || phase[0] == '\0') {
        return ROT_SESSION_ERR_INVALID;
    }
    rot_session_info next = {0};
    if (!fill_info_fields(&next, handle->owner_pid, phase, geometry, handle->started_at_ms)) {
        return ROT_SESSION_ERR_INVALID;
    }

    int lock_fd = -1;
    if (!lock_session_dir(handle->dir, false, &lock_fd, NULL)) {
        return ROT_SESSION_ERR_IO;
    }

    char json_path[ROT_SESSION_PATH_CAP];
    if (!join_path(handle->dir, "session.json", json_path, sizeof json_path)) {
        unlock_session_dir(lock_fd);
        return ROT_SESSION_ERR_IO;
    }
    char buf[ROT_SESSION_FILE_CAP];
    size_t len = 0U;
    bool missing = false;
    if (!read_file_bounded(json_path, buf, sizeof buf, &len, &missing, NULL)) {
        unlock_session_dir(lock_fd);
        return missing ? ROT_SESSION_NONE : ROT_SESSION_ERR_IO;
    }
    rot_session_info current = {0};
    if (!rot_session_parse_json(buf, len, &current) || current.pid != handle->owner_pid) {
        unlock_session_dir(lock_fd);
        return ROT_SESSION_CONFLICT;
    }
    if (!write_session_json_atomic(handle->dir, &next)) {
        unlock_session_dir(lock_fd);
        return ROT_SESSION_ERR_IO;
    }
    unlock_session_dir(lock_fd);
    return ROT_SESSION_OK;
}

void rot_session_release(rot_session_handle *handle) {
    if (handle == NULL || !handle->active) {
        return;
    }
    int lock_fd = -1;
    if (lock_session_dir(handle->dir, false, &lock_fd, NULL)) {
        char json_path[ROT_SESSION_PATH_CAP];
        char pid_path[ROT_SESSION_PATH_CAP];
        char buf[ROT_SESSION_FILE_CAP];
        size_t len = 0U;
        bool missing = false;

        if (join_path(handle->dir, "session.json", json_path, sizeof json_path) &&
            read_file_bounded(json_path, buf, sizeof buf, &len, &missing, NULL)) {
            rot_session_info current = {0};
            if (rot_session_parse_json(buf, len, &current) && current.pid == handle->owner_pid) {
                (void)unlink(json_path);
            }
        }
        if (join_path(handle->dir, "session.pid", pid_path, sizeof pid_path) &&
            read_file_bounded(pid_path, buf, sizeof buf, &len, &missing, NULL)) {
            pid_t current_pid = 0;
            if (parse_pid_text(buf, len, &current_pid) && current_pid == handle->owner_pid) {
                (void)unlink(pid_path);
            }
        }
        unlock_session_dir(lock_fd);
    }
    handle->active = false;
}

rot_session_result rot_session_read_at(const char *dir, rot_session_info *out_info) {
    if (out_info == NULL) {
        return ROT_SESSION_ERR_INVALID;
    }
    char resolved[3840];
    if (!resolve_dir_arg(dir, resolved, sizeof resolved)) {
        return ROT_SESSION_ERR_INVALID;
    }
    int lock_fd = -1;
    bool missing_dir = false;
    if (!lock_session_dir(resolved, false, &lock_fd, &missing_dir)) {
        return missing_dir ? ROT_SESSION_NONE : ROT_SESSION_ERR_IO;
    }
    rot_session_result res = read_active_locked(resolved, out_info, NULL);
    unlock_session_dir(lock_fd);
    return res;
}

rot_session_result rot_session_signal_at(const char *dir, int sig, pid_t *out_pid) {
    if (out_pid != NULL) {
        *out_pid = 0;
    }
    rot_session_info info = {0};
    rot_session_result res = rot_session_read_at(dir, &info);
    if (res != ROT_SESSION_OK) {
        return res;
    }
    if (out_pid != NULL) {
        *out_pid = info.pid;
    }
    if (kill(info.pid, sig) != 0) {
        if (errno == ESRCH) {
            return ROT_SESSION_NONE;
        }
        return ROT_SESSION_ERR_IO;
    }
    return ROT_SESSION_OK;
}
