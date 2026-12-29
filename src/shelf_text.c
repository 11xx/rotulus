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
#include "shelf_settings.h"
#include "shelf_socket.h"
#include "text_provider.h"

const char *rot_shelf_text_label(const rot_shelf_text *text) {
    switch (text->notice.state) {
    case ROT_TEXT_UNKNOWN:
    case ROT_TEXT_HIDDEN:
    case ROT_TEXT_READER:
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

static bool name_reader(provider_choice choice, rot_shelf_text_notice *note) {
    const char *id = json_string_value(json_object_get(choice.manifest, "id"));
    const char *variant = json_string_value(json_object_get(choice.offer, "variant"));
    int n = snprintf(note->pin, sizeof note->pin, "%s/%s", id, variant);
    rot_text_name(choice, note->name, sizeof note->name);
    return n > 0 && (size_t)n < sizeof note->pin;
}

static bool describe(provider_choice choice, rot_shelf_text_notice *note) {
    const char *license = json_string_value(json_object_get(choice.offer, "license"));
    json_t *size = json_object_get(choice.offer, "download_bytes");
    if (!license || !*license || !json_is_integer(size) || json_integer_value(size) < 0) {
        return false;
    }
    if (!name_reader(choice, note)) {
        return false;
    }
    char amount[64];
    if (!rot_text_download(size, NULL, amount, sizeof amount) || strlen(license) >= sizeof note->license) {
        return false;
    }
    note->bytes = json_integer_value(size);
    memcpy(note->license, license, strlen(license) + 1);
    int n = snprintf(note->terms, sizeof note->terms, "Needs a one-time %s download", amount);
    return n > 0 && (size_t)n < sizeof note->terms;
}

static void name_missing(json_t *missing, char *out, size_t cap) {
    size_t n = json_array_size(missing);
    if (n == 1) {
        snprintf(out, cap, "%s", rot_settings_language_name(json_string_value(json_array_get(missing, 0))));
    } else if (n) {
        snprintf(out, cap, "%zu languages", n);
    }
}

static void tell(void *user, provider_choice choice, bool ready, json_t *missing) {
    int fd = *(int *)user;
    rot_shelf_text_notice note = {.state = ROT_TEXT_READER};
    json_t *size = json_object_get(choice.offer, "download_bytes");
    if (!name_reader(choice, &note)) {
        return;
    }
    if (ready || !size || !rot_text_download(size, NULL, note.terms, sizeof note.terms)) {
        snprintf(note.terms, sizeof note.terms, ready ? "Installed" : "Not installed");
    }
    name_missing(missing, note.lacks, sizeof note.lacks);
    send(fd, &note, sizeof note, MSG_NOSIGNAL);
}

static bool probe_or_enable(const rot_config *cfg, const rot_shelf_text *text, int fd, rot_shelf_text_notice *note) {
    rot_text_plan plan;
    if (!rot_text_plan_make(&plan, NULL, cfg->text_languages, cfg->text_provider)) {
        return false;
    }
    rot_sig_install();
    bool ok = false;
    if (text->survey && !text->install) {
        rot_text_survey(&plan, tell, &fd);
        send(fd, &(rot_shelf_text_notice){.state = ROT_TEXT_READER}, sizeof *note, MSG_NOSIGNAL);
    }
    size_t first = rot_text_plan_ready(&plan);
    if (first < plan.count) {
        note->state = ROT_TEXT_READY;
        name_reader(plan.items[first].choice, note);
        ok = true;
    } else if (plan.count && (cfg->text_ask_download || text->survey) && describe(plan.items[0].choice, note)) {
        if (!*text->pending && !text->install) {
            note->state = ROT_TEXT_OFFER;
        } else if (rot_shelf_same_offer(note, &text->notice)) {
            ok = rot_text_enable(plan.items[0].choice, update, &fd);
        }
    }
    if (plan.count) {
        json_t *missing = rot_text_missing(plan.items[first < plan.count ? first : 0].choice, plan.wanted);
        name_missing(missing, note->lacks, sizeof note->lacks);
        json_decref(missing);
    }
    rot_text_plan_free(&plan);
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
    text->asked = *text->pending || text->install;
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
            memcpy(text->reading, text->pending, sizeof text->reading);
            text->since = rot_shelf_now();
        }
    }
    text->pending[0] = 0;
    text->install = false;
}

void rot_shelf_text_receive(rot_shelf_text *text) {
    rot_shelf_text_notice note;
    ssize_t n = recv(text->fd, &note, sizeof note, MSG_DONTWAIT);
    if (n == sizeof note) {
        if (note.state != ROT_TEXT_READER) {
            text->notice = note;
        } else if (!*note.pin) {
            memcpy(text->readers, text->heard, sizeof text->readers);
            text->reader_count = text->heard_count;
            text->heard_count = 0;
        } else if (text->heard_count < ROT_READERS) {
            rot_shelf_reader *reader = &text->heard[text->heard_count++];
            memcpy(reader->pin, note.pin, sizeof reader->pin);
            memcpy(reader->name, note.name, sizeof reader->name);
            snprintf(reader->state, sizeof reader->state, *note.lacks ? "%.20s, not %.31s" : "%.20s", note.terms,
                     note.lacks);
        }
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
    text->reading[0] = 0;
    while (waitpid(text->pid, NULL, 0) < 0 && errno == EINTR) {
    }
    text->pid = 0;
}

void rot_shelf_text_reset(rot_shelf_text *text) {
    if (text->notice.state == ROT_TEXT_BUSY || *text->pending || text->install) {
        return;
    }
    if (text->fd >= 0) {
        kill(text->pid, SIGKILL);
        close(text->fd);
        text->fd = -1;
        while (waitpid(text->pid, NULL, 0) < 0 && errno == EINTR) {
        }
        text->pid = 0;
    }
    text->notice = (rot_shelf_text_notice){0};
    text->heard_count = 0;
}

void rot_shelf_text_close(rot_shelf_text *text) {
    if (text->fd >= 0) {
        kill(text->pid, SIGTERM);
        close(text->fd);
    }
}
