#ifndef ROT_TESTS_WORK_COUNT_H
#define ROT_TESTS_WORK_COUNT_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

/*
 * Counts the user-space instructions of the calling thread, which say how much work something is whatever else the
 * machine does. Needs _GNU_SOURCE. Limits are for optimized code with AVX2, so nothing is counted elsewhere.
 */
static int work_counter_open(void) {
#if defined(__OPTIMIZE__) && defined(__x86_64__) && !defined(__SANITIZE_ADDRESS__) && !defined(__clang__)
    if (__builtin_cpu_supports("avx2") == 0) {
        return -1;
    }
    struct perf_event_attr attr = {
        .type = PERF_TYPE_HARDWARE,
        .size = sizeof attr,
        .config = PERF_COUNT_HW_INSTRUCTIONS,
        .disabled = 1,
        .exclude_kernel = 1,
        .exclude_hv = 1,
    };
    return (int)syscall(SYS_perf_event_open, &attr, 0, -1, -1, PERF_FLAG_FD_CLOEXEC);
#else
    return -1;
#endif
}

static void work_start(int counter) {
    if (counter >= 0) {
        ioctl(counter, PERF_EVENT_IOC_RESET, 0);
        ioctl(counter, PERF_EVENT_IOC_ENABLE, 0);
    }
}

/* The instructions since work_start, 0 when they cannot be counted. */
static double work_stop(int counter) {
    uint64_t count = 0U;
    if (counter < 0 || ioctl(counter, PERF_EVENT_IOC_DISABLE, 0) != 0 ||
        read(counter, &count, sizeof count) != (ssize_t)sizeof count) {
        return 0.0;
    }
    return (double)count;
}

#endif
