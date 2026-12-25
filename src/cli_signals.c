#define _GNU_SOURCE

#include "cli_signals.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

static volatile sig_atomic_t g_finish_requested = 0;
static volatile sig_atomic_t g_cancel_requested = 0;
static int g_sig_pipe[2] = {-1, -1};

static void wake_signal_pipe(char code) {
    int fd = g_sig_pipe[1];
    if (fd >= 0) {
        int saved = errno;
        ssize_t ignored = write(fd, &code, 1U);
        (void)ignored;
        errno = saved;
    }
}

static void on_sigusr1(int sig) {
    (void)sig;
    g_finish_requested = 1;
    wake_signal_pipe('F');
}

static void on_sigterm(int sig) {
    (void)sig;
    g_cancel_requested = 1;
    wake_signal_pipe('C');
}

void rot_sig_install(void) {
    if (g_sig_pipe[0] < 0) {
        if (pipe2(g_sig_pipe, O_NONBLOCK | O_CLOEXEC) != 0) {
            g_sig_pipe[0] = -1;
            g_sig_pipe[1] = -1;
        }
    }

    struct sigaction sa_fin = {0};
    sa_fin.sa_handler = on_sigusr1;
    sigemptyset(&sa_fin.sa_mask);
    sigaction(SIGUSR1, &sa_fin, NULL);

    struct sigaction sa_can = {0};
    sa_can.sa_handler = on_sigterm;
    sigemptyset(&sa_can.sa_mask);
    sigaction(SIGTERM, &sa_can, NULL);
    sigaction(SIGINT, &sa_can, NULL);
}

void rot_sig_close(void) {
    if (g_sig_pipe[0] >= 0) {
        close(g_sig_pipe[0]);
        g_sig_pipe[0] = -1;
    }
    if (g_sig_pipe[1] >= 0) {
        close(g_sig_pipe[1]);
        g_sig_pipe[1] = -1;
    }
}

int rot_sig_fd(void) {
    return g_sig_pipe[0];
}

void rot_sig_drain(void) {
    if (g_sig_pipe[0] < 0) {
        return;
    }
    char buf[64];
    while (read(g_sig_pipe[0], buf, sizeof buf) > 0) {
    }
}

bool rot_sig_finish_requested(void) {
    return g_finish_requested != 0;
}

bool rot_sig_cancel_requested(void) {
    return g_cancel_requested != 0;
}
