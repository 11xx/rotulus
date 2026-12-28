#define _GNU_SOURCE

#include "cli_signals.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

static volatile sig_atomic_t g_finish_requested = 0;
static volatile sig_atomic_t g_cancel_requested = 0;
static int g_sig_read_fd = -1;
static volatile sig_atomic_t g_sig_write_fd = -1;

static void wake_signal_pipe(char code) {
    int fd = (int)g_sig_write_fd;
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

static void on_failed_write(int sig) {
    (void)sig;
}

void rot_sig_survive_failed_writes(void) {
    /* Unlike SIG_IGN, a handler ends with exec, so the programs started from here get the default back. */
    struct sigaction sa = {0};
    sa.sa_handler = on_failed_write;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGXFSZ, &sa, NULL);
    sigaction(SIGPIPE, &sa, NULL);
}

void rot_sig_install(void) {
    g_finish_requested = 0;
    g_cancel_requested = 0;
    if (g_sig_read_fd < 0) {
        int fds[2] = {-1, -1};
        if (pipe2(fds, O_NONBLOCK | O_CLOEXEC) == 0) {
            g_sig_read_fd = fds[0];
            g_sig_write_fd = fds[1];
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
    int wfd = (int)g_sig_write_fd;
    g_sig_write_fd = -1;

    struct sigaction sa_dfl = {0};
    sa_dfl.sa_handler = SIG_DFL;
    sigemptyset(&sa_dfl.sa_mask);
    sigaction(SIGUSR1, &sa_dfl, NULL);
    sigaction(SIGTERM, &sa_dfl, NULL);
    sigaction(SIGINT, &sa_dfl, NULL);

    if (g_sig_read_fd >= 0) {
        close(g_sig_read_fd);
        g_sig_read_fd = -1;
    }
    if (wfd >= 0) {
        close(wfd);
    }
    g_finish_requested = 0;
    g_cancel_requested = 0;
}

int rot_sig_fd(void) {
    return g_sig_read_fd;
}

void rot_sig_drain(void) {
    if (g_sig_read_fd < 0) {
        return;
    }
    char buf[64];
    while (read(g_sig_read_fd, buf, sizeof buf) > 0) {
    }
}

bool rot_sig_finish_requested(void) {
    return g_finish_requested != 0;
}

bool rot_sig_cancel_requested(void) {
    return g_cancel_requested != 0;
}
