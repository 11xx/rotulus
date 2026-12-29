#ifndef ROTULUS_SESSION_H
#define ROTULUS_SESSION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#define ROT_SESSION_SCHEMA "rotulus/session-1"

typedef enum rot_session_result {
    ROT_SESSION_OK = 0,
    ROT_SESSION_NONE,
    ROT_SESSION_CONFLICT,
    ROT_SESSION_ERR_IO,
    ROT_SESSION_ERR_INVALID,
} rot_session_result;

typedef struct rot_session_info {
    pid_t pid;
    char phase[32];
    char geometry[128];
    bool has_geometry;
    char layers[16]; /* "included" or "excluded" once the picture shows it, before that empty. */
    int64_t started_at_ms;
    uint64_t proc_start_ticks;
    bool has_proc_start;
} rot_session_info;

typedef struct rot_session_handle {
    char dir[3840];
    pid_t owner_pid;
    int64_t started_at_ms;
    uint64_t owner_start_ticks;
    bool has_owner_start;
    bool active;
} rot_session_handle;

/* Resolves the rotulus runtime directory ($XDG_RUNTIME_DIR/rotulus or /tmp/rotulus-<uid>). */
bool rot_session_default_dir(char *buf, size_t cap);

/* Returns current UTC epoch time in milliseconds. */
int64_t rot_session_now_ms(void);

/* Returns true when pid names a live, non-zombie process (including EPERM-protected processes). */
bool rot_session_pid_alive(pid_t pid);

/* Parses a rotulus/session-1 JSON object into out; leaves out unchanged on failure. */
bool rot_session_parse_json(const char *json, size_t len, rot_session_info *out);

/* Writes info as a single-line rotulus/session-1 JSON object terminated by '\n'. */
void rot_session_write_json(FILE *fp, const rot_session_info *info);

/* Atomically claims the single global session under dir (default runtime dir when NULL). */
rot_session_result rot_session_claim_at(const char *dir, const char *phase, const char *geometry,
                                        rot_session_handle *out_handle, pid_t *out_conflict_pid);

/* Updates phase, geometry and layers if the on-disk session still belongs to handle->owner_pid. */
rot_session_result rot_session_update(rot_session_handle *handle, const char *phase, const char *geometry,
                                      const char *layers);

/* Unlinks session.json and session.pid entries that still record handle->owner_pid. */
void rot_session_release(rot_session_handle *handle);

/* Reads the active session under dir (default runtime dir when NULL), cleaning up stale files. */
rot_session_result rot_session_read_at(const char *dir, rot_session_info *out_info);

/* Signals the live global session under dir (default runtime dir when NULL). */
rot_session_result rot_session_signal_at(const char *dir, int sig, pid_t *out_pid);

#endif
