#define _GNU_SOURCE
#include "shelf_text.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cli_signals.h"
#include "cli_text.h"
#include "text_provider.h"

const char *rot_shelf_text_label(const rot_shelf_text *text) {
    switch (text->notice.state) {
    case ROT_TEXT_UNKNOWN:
    case ROT_TEXT_HIDDEN:
        return NULL;
    case ROT_TEXT_READY:
        return "Copy text";
    case ROT_TEXT_OFFER:
        return "Enable text";
    case ROT_TEXT_BUSY:
        return "Working…";
    case ROT_TEXT_COPIED:
        return "Copied";
    case ROT_TEXT_FAILED:
        return "Try again";
    }
    return NULL;
}

static void update(void *user, const json_t *params) {
    int fd = *(int *)user;
    rot_shelf_text_notice note = {.state = ROT_TEXT_BUSY};
    if (rot_text_download(json_object_get(params, "total"), json_object_get(params, "done"), note.terms,
                          sizeof note.terms)) {
        send(fd, &note, sizeof note, MSG_NOSIGNAL | MSG_DONTWAIT);
    }
}

static bool describe(provider_choice choice, rot_shelf_text_notice *note) {
    const char *id = json_string_value(json_object_get(choice.manifest, "id"));
    const char *variant = json_string_value(json_object_get(choice.offer, "variant"));
    const char *license = json_string_value(json_object_get(choice.offer, "license"));
    json_t *size = json_object_get(choice.offer, "download_bytes");
    if (!license || !*license || !json_is_integer(size) || json_integer_value(size) < 0) {
        return false;
    }
    int n = snprintf(note->pin, sizeof note->pin, "%s/%s", id, variant);
    if (n <= 0 || (size_t)n >= sizeof note->pin) {
        return false;
    }
    char amount[64];
    if (!rot_text_download(size, NULL, amount, sizeof amount) || strlen(license) >= sizeof note->license) {
        return false;
    }
    note->bytes = json_integer_value(size);
    memcpy(note->license, license, strlen(license) + 1);
    n = snprintf(note->terms, sizeof note->terms, "Needs a one-time %s download", amount);
    return n > 0 && (size_t)n < sizeof note->terms;
}

static bool probe_or_enable(const rot_config *cfg, const rot_shelf_text *text, int fd, rot_shelf_text_notice *note) {
    rot_sig_install();
    json_t *catalog = provider_discover(NULL);
    json_t *languages = provider_languages(cfg->text_languages);
    provider_choice choice;
    bool ok = false;
    const char *pin = cfg->text_provider;
    if (catalog && languages && rot_text_choose(catalog, pin, languages, &choice)) {
        if (rot_text_ready(catalog, pin, languages, &choice)) {
            note->state = ROT_TEXT_READY;
            ok = true;
        } else if (cfg->text_ask_download && describe(choice, note)) {
            if (!*text->pending && !text->install) {
                note->state = ROT_TEXT_OFFER;
            } else if (rot_shelf_same_offer(note, &text->notice)) {
                ok = rot_text_enable(choice, update, &fd);
            }
        }
    }
    json_decref(languages);
    json_decref(catalog);
    rot_sig_close();
    return ok;
}

static void worker(const rot_config *cfg, const rot_shelf_text *text, int fd) {
    if (dup3(fd, 3, O_CLOEXEC) < 0 && fd != 3) {
        _exit(2);
    }
    close_range(4, UINT_MAX, 0);
    int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (devnull < 0 || dup2(devnull, STDOUT_FILENO) < 0 || dup2(devnull, STDERR_FILENO) < 0) {
        _exit(2);
    }
    rot_shelf_text_notice note = {.state = ROT_TEXT_HIDDEN};
    bool copy = *text->pending != 0;
    bool enable = text->notice.state == ROT_TEXT_OFFER;
    bool ready = copy && !enable;
    if (!ready) {
        ready = probe_or_enable(cfg, text, 3, &note);
    }
    if (copy) {
        rot_cli_opts opts = {.cmd = "text", .positional = text->pending, .copy_text = true};
        bool copied = ready && rot_cmd_text(&opts, cfg, NULL) == 0;
        note = (rot_shelf_text_notice){.state = copied ? ROT_TEXT_COPIED : ROT_TEXT_FAILED};
    } else if (text->install) {
        note = (rot_shelf_text_notice){.state = ready ? ROT_TEXT_READY : ROT_TEXT_FAILED};
    }
    send(3, &note, sizeof note, MSG_NOSIGNAL);
    _exit(0);
}

void rot_shelf_text_start(rot_shelf_text *text, const rot_config *cfg) {
    if (text->fd >= 0 || (text->notice.state != ROT_TEXT_UNKNOWN && !*text->pending && !text->install)) {
        return;
    }
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fds)) {
        text->notice.state = ROT_TEXT_HIDDEN;
        text->pending[0] = 0;
        text->install = false;
        return;
    }
    pid_t pid = fork();
    if (!pid) {
        worker(cfg, text, fds[1]);
    }
    close(fds[1]);
    if (pid < 0) {
        close(fds[0]);
        text->notice.state = ROT_TEXT_HIDDEN;
    } else {
        text->fd = fds[0];
        text->pid = pid;
        if (*text->pending || text->install) {
            text->notice.state = ROT_TEXT_BUSY;
            text->notice.terms[0] = 0;
        }
    }
    text->pending[0] = 0;
    text->install = false;
}

void rot_shelf_text_receive(rot_shelf_text *text) {
    rot_shelf_text_notice note;
    ssize_t n = recv(text->fd, &note, sizeof note, MSG_DONTWAIT);
    if (n == sizeof note) {
        text->notice = note;
        return;
    }
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
        return;
    }
    if (text->notice.state == ROT_TEXT_BUSY || text->notice.state == ROT_TEXT_UNKNOWN) {
        text->notice = (rot_shelf_text_notice){.state = ROT_TEXT_FAILED};
    }
    close(text->fd);
    text->fd = -1;
    while (waitpid(text->pid, NULL, 0) < 0 && errno == EINTR) {
    }
    text->pid = 0;
}

void rot_shelf_text_close(rot_shelf_text *text) {
    if (text->fd >= 0) {
        kill(text->pid, SIGTERM);
        close(text->fd);
    }
}
