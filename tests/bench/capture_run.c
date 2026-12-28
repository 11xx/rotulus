/* capture_run LOG COMMAND [ARG...]: appends the command's start, exit and cost in user space to LOG. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <linux/perf_event.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int counter(pid_t pid, uint32_t type, uint64_t config) {
    struct perf_event_attr attr = {
        .type = type,
        .size = sizeof attr,
        .config = config,
        .disabled = 1,
        .inherit = 1,
        .enable_on_exec = 1,
        .exclude_kernel = 1,
        .exclude_hv = 1,
    };
    return (int)syscall(SYS_perf_event_open, &attr, pid, -1, -1, PERF_FLAG_FD_CLOEXEC);
}

static long long count(int fd) {
    long long value = 0;
    return read(fd, &value, sizeof value) == sizeof value ? value : -1;
}

static void stamp(int log, const char *event) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    dprintf(log, "%ld%09ld run %s\n", ts.tv_sec, ts.tv_nsec, event);
}

int main(int argc, char **argv) {
    int log = argc > 2 ? open(argv[1], O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600) : -1;
    int go[2];
    if (log < 0 || pipe2(go, O_CLOEXEC)) {
        return 125;
    }
    pid_t pid = fork();
    if (pid == 0) {
        char ready;
        if (read(go[0], &ready, 1) == 1) {
            stamp(log, "start");
            execv(argv[2], argv + 2);
        }
        _exit(127);
    }
    int fds[] = {
        counter(pid, PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS),
        counter(pid, PERF_TYPE_SOFTWARE, PERF_COUNT_SW_PAGE_FAULTS),
        counter(pid, PERF_TYPE_SOFTWARE, PERF_COUNT_SW_TASK_CLOCK),
    };
    int status = 0;
    if (pid < 0 || write(go[1], "g", 1) != 1 || waitpid(pid, &status, 0) != pid) {
        return 125;
    }
    stamp(log, "exit");
    dprintf(log, "0 run cost %lld %lld %lld\n", count(fds[0]), count(fds[1]), count(fds[2]));
    return WIFEXITED(status) ? WEXITSTATUS(status) : 125;
}
