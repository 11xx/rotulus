#define _GNU_SOURCE

#include "bench.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

static double clock_ms(clockid_t id) {
    struct timespec ts = {0};
    clock_gettime(id, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

/* User-space instructions of this process and the threads it starts, or -1 where the kernel refuses. */
static int open_instruction_counter(void) {
    struct perf_event_attr attr = {
        .type = PERF_TYPE_HARDWARE,
        .size = sizeof attr,
        .config = PERF_COUNT_HW_INSTRUCTIONS,
        .inherit = 1,
        .exclude_kernel = 1,
        .exclude_hv = 1,
    };
    return (int)syscall(SYS_perf_event_open, &attr, 0, -1, -1, PERF_FLAG_FD_CLOEXEC);
}

static void run_sample(const bench_row *row) {
    int counter = open_instruction_counter();
    struct rusage before = {0};
    struct rusage after = {0};
    getrusage(RUSAGE_SELF, &before);
    double cpu = clock_ms(CLOCK_PROCESS_CPUTIME_ID);
    double wall = clock_ms(CLOCK_MONOTONIC);
    uint64_t bytes = row->run(row->context);
    wall = clock_ms(CLOCK_MONOTONIC) - wall;
    cpu = clock_ms(CLOCK_PROCESS_CPUTIME_ID) - cpu;
    getrusage(RUSAGE_SELF, &after);
    uint64_t instructions = 0;
    if (counter < 0 || read(counter, &instructions, sizeof instructions) != sizeof instructions) {
        instructions = 0;
    }
    double kernel = (double)(after.ru_stime.tv_sec - before.ru_stime.tv_sec) * 1000.0 +
                    (double)(after.ru_stime.tv_usec - before.ru_stime.tv_usec) / 1000.0;
    double units = (row->units > 0U) ? (double)row->units : 1.0;
    printf("%.4f %.4f %.4f %.4f %.1f %.3f\n", wall / units, cpu / units, kernel / units,
           (double)instructions / 1e6 / units, (double)(after.ru_minflt - before.ru_minflt) / units,
           (double)bytes / 1000.0);
    fflush(stdout);
}

int bench_serve(const bench_row *rows, size_t count) {
    puts("wall_ms cpu_ms sys_ms Minstr faults kB");
    for (size_t i = 0; i < count; ++i) {
        puts(rows[i].name);
    }
    puts("");
    fflush(stdout);
    bool *prepared = calloc(count, sizeof *prepared);
    if (prepared == NULL) {
        return 1;
    }
    char line[64];
    while (fgets(line, sizeof line, stdin) != NULL) {
        unsigned long index = strtoul(line, NULL, 10);
        if (index >= count) {
            return 2;
        }
        if (!prepared[index]) {
            rows[index].prepare(rows[index].context);
            prepared[index] = true;
        }
        pid_t pid = fork();
        if (pid == 0) {
            run_sample(&rows[index]);
            _exit(0);
        }
        int status = 0;
        if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            fprintf(stderr, "bench: %s failed\n", rows[index].name);
            return 1;
        }
    }
    free(prepared);
    return 0;
}
