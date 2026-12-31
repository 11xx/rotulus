#define _GNU_SOURCE
#include "clipboard.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/pidfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "cli_opts.h"
#include "cli_signals.h"

/* wl-copy leaves a child behind and returns as soon as it owns the clipboard. */
enum { HELPER_MS = 10000 };

static pid_t start_helper(int input, rot_copy_mode mode, const char *path) {
    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull < 0 || dup2(input >= 0 ? input : devnull, STDIN_FILENO) < 0 || dup2(devnull, STDOUT_FILENO) < 0 ||
            dup2(devnull, STDERR_FILENO) < 0) {
            _exit(126);
        }
        if (devnull > STDERR_FILENO) {
            close(devnull);
        }
        if (mode == ROT_COPY_IMAGE) {
            execlp("wl-copy", "wl-copy", "--type", "image/png", (char *)NULL);
        } else if (mode == ROT_COPY_TEXT) {
            execlp("wl-copy", "wl-copy", "--type", "text/plain;charset=utf-8", (char *)NULL);
        } else if (mode == ROT_COPY_PATH) {
            execlp("wl-copy", "wl-copy", "--type", "text/plain", "--", path, (char *)NULL);
        } else {
            execlp("notify-send", "notify-send", "--app-name=rotulus", path ? "Capture failed" : "Picture captured",
                   path, (char *)NULL);
        }
        _exit(errno == ENOENT ? 127 : 126);
    }
    return pid;
}

/* False if the helper hangs, the user cancels, or nothing can tell when the helper ends. The next picture waits for this one, so neither may block. */
static bool helper_returns(pid_t pid) {
    int fd = pidfd_open(pid, 0);
    if (fd < 0) {
        return false;
    }
    struct pollfd fds[2] = {{.fd = fd, .events = POLLIN}, {.fd = rot_sig_fd(), .events = POLLIN}};
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t end = now.tv_sec * 1000 + now.tv_nsec / 1000000 + HELPER_MS;
    while (!rot_sig_cancel_requested()) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t left = end - (now.tv_sec * 1000 + now.tv_nsec / 1000000);
        if (left <= 0 || (poll(fds, 2, (int)left) < 0 && errno != EINTR) || fds[0].revents) {
            break;
        }
        if (fds[1].revents) {
            rot_sig_drain();
        }
    }
    close(fd);
    return fds[0].revents != 0;
}

static bool run_helper(int input, rot_copy_mode mode, const char *path) {
    pid_t pid = start_helper(input, mode, path);
    if (pid < 0) {
        return false;
    }
    bool returned = helper_returns(pid);
    if (!returned) {
        kill(pid, SIGKILL);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return false;
        }
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        return true;
    }
    fprintf(stderr, "rotulus: nothing copied (%s)\n",
            !returned                                         ? "wl-copy did not finish"
            : WIFEXITED(status) && WEXITSTATUS(status) == 127 ? "wl-copy not found in PATH"
                                                              : "wl-copy failed");
    return false;
}

bool rot_clipboard_text(const char *text) {
    int fd = memfd_create("rotulus-text", MFD_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    size_t len = strlen(text);
    bool ok =
        write(fd, text, len) == (ssize_t)len && lseek(fd, 0, SEEK_SET) == 0 && run_helper(fd, ROT_COPY_TEXT, NULL);
    close(fd);
    return ok;
}

void rot_notify_snip(void) {
    (void)start_helper(-1, ROT_COPY_NONE, NULL);
}

void rot_notify_failure(bool allowed, rot_status status) {
    if (!allowed || isatty(STDERR_FILENO)) {
        return;
    }
    const char *reason = "The screen could not be read. rotulus doctor tells more.";
    if (status == ROT_ERR_NO_SPACE) {
        reason = "The disk is full.";
    } else if (status == ROT_ERR_IO) {
        reason = "The picture could not be stored.";
    } else if (status == ROT_ERR_NO_MEMORY || status == ROT_ERR_OVERFLOW) {
        reason = "The region is too large.";
    }
    (void)start_helper(-1, ROT_COPY_NONE, reason);
}

static bool offer(const rot_item *item, rot_copy_mode mode) {
    int fd = -1;
    if (mode == ROT_COPY_IMAGE) {
        fd = open(item->path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            return false;
        }
    }
    bool ok = run_helper(fd, mode, item->path);
    if (fd >= 0) {
        close(fd);
    }
    return ok;
}

bool rot_clipboard_copy(const rot_item *item, rot_copy_mode mode, bool automatic) {
    if (mode == ROT_COPY_NONE) {
        return true;
    }
    if (!*item->id) {
        return offer(item, mode);
    }
    char cache[4096], path[4096];
    if (!rot_cli_resolve_cache_dir(cache, sizeof cache)) {
        return false;
    }
    int n = snprintf(path, sizeof path, "%s/recent/.clipboard", cache);
    if (n < 0 || (size_t)n >= sizeof path) {
        return false;
    }
    int lock = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock < 0) {
        return false;
    }
    bool ok = false;
    if (flock(lock, LOCK_EX) != 0) {
        goto done;
    }
    char last[ROT_ID_LEN + 1] = {0};
    ssize_t got = read(lock, last, ROT_ID_LEN);
    if (got < 0) {
        goto done;
    }
    if (automatic && strcmp(last, item->id) > 0) {
        ok = true;
        goto done;
    }
    ok = offer(item, mode);
    if (ok && strcmp(last, item->id) < 0) {
        ok = pwrite(lock, item->id, ROT_ID_LEN, 0) == ROT_ID_LEN;
    }
done:
    close(lock);
    return ok;
}
