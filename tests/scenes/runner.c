#define _POSIX_C_SOURCE 200809L

#include "random_scene.h"
#include "scenes.h"
#include "score.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum {
    MAX_WORKERS = 4,
    MAX_FAIL_PRINT_PER_WORKER = 15,
};

typedef enum fail_class {
    FAIL_FALSE_JOIN = 0,
    FAIL_PARTS,
    FAIL_PLACE,
    FAIL_LOST,
    FAIL_DIFF,
    FAIL_SEEN,
    FAIL_OTHER,
    FAIL_CLASS_COUNT,
} fail_class;

static const struct {
    const char *marker;
    const char *label;
} FAIL_CLASSES[FAIL_CLASS_COUNT] = {
    [FAIL_FALSE_JOIN] = {"[false joins ", "false joins"},
    [FAIL_PARTS] = {"[parts ", "part count"},
    [FAIL_PLACE] = {"[place err ", "placement"},
    [FAIL_LOST] = {"[lost ", "lost"},
    [FAIL_DIFF] = {"[diff ", "pixel diff"},
    [FAIL_SEEN] = {"[seen ", "seen share"},
    [FAIL_OTHER] = {"", "other"},
};

typedef struct random_totals {
    uint64_t ran;
    uint64_t passed;
    uint64_t failed;
    uint64_t classes[FAIL_CLASS_COUNT];
} random_totals;

typedef struct child_job {
    pid_t pid;
    int fd;
    char line[768];
    size_t line_len;
    int exit_code;
    bool done;
} child_job;

static double now_s(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static bool set_cloexec(int fd) {
    int flags = fcntl(fd, F_GETFD);
    return flags >= 0 && fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

static bool make_cloexec_pipe(int pfd[2]) {
    if (pipe(pfd) != 0) {
        return false;
    }
    if (!set_cloexec(pfd[0]) || !set_cloexec(pfd[1])) {
        close(pfd[0]);
        close(pfd[1]);
        pfd[0] = -1;
        pfd[1] = -1;
        return false;
    }
    return true;
}

static bool default_spill_dir(char *buf, size_t cap) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    int n = 0;
    if (xdg != NULL && xdg[0] != '\0') {
        n = snprintf(buf, cap, "%s/rotulus/scenes", xdg);
    } else {
        n = snprintf(buf, cap, "%s/.cache/rotulus/scenes", home != NULL ? home : ".");
    }
    return n > 0 && (size_t)n < cap;
}

static bool parse_u64(const char *s, uint64_t *out) {
    if (s == NULL || s[0] == '\0' || s[0] == '-') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long long val = strtoull(s, &end, 0);
    if (errno != 0 || end == s || *end != '\0') {
        return false;
    }
    *out = (uint64_t)val;
    return true;
}

static bool parse_double_val(const char *s, double *out) {
    if (s == NULL || s[0] == '\0') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    double val = strtod(s, &end);
    if (errno != 0 || end == s || *end != '\0' || val < 0.0) {
        return false;
    }
    *out = val;
    return true;
}

static int run_single_scene(const char *name, const char *spill_dir, const char *pictures_dir) {
    const sc_spec *sp = sc_scene_spec_find(name);
    if (sp == NULL) {
        fprintf(stderr, "unknown scene: %s\n", name);
        return 2;
    }
    sc_run_opts opts = {.spill_dir = spill_dir, .pictures_dir = pictures_dir, .ops = NULL};
    sc_result res = sc_run_scene(sp, &opts);
    char line[768];
    sc_format_result_line(&res, line, sizeof line);
    puts(line);
    if (res.skipped) {
        return 0;
    }
    return res.passed ? 0 : 1;
}

static int run_replay_seed(uint64_t case_seed, const char *spill_dir, const char *pictures_dir) {
    char name[64];
    sc_scene *sc = NULL;
    if (!sc_random_open(case_seed, name, sizeof name, &sc)) {
        fprintf(stderr, "failed to open random seed 0x%016llx\n", (unsigned long long)case_seed);
        return 2;
    }
    sc_run_opts opts = {.spill_dir = spill_dir, .pictures_dir = pictures_dir, .ops = NULL};
    sc_result res = sc_run_scene_open(sc, &opts);
    char line[768];
    sc_format_result_line(&res, line, sizeof line);
    printf("%s seed=0x%016llx\n", line, (unsigned long long)case_seed);
    sc_scene_close(sc);
    return res.passed ? 0 : 1;
}

static int run_gen_bench(void) {
    size_t count = sc_scene_spec_count();
    double total_ms = 0.0;
    for (size_t i = 0; i < count; ++i) {
        const sc_spec *sp = sc_scene_spec_at(i);
        size_t frames = 0;
        double ms = 0.0;
        bool skipped = false;
        if (!sc_bench_generator(sp, &frames, &ms, &skipped)) {
            fprintf(stderr, "FAIL gen %s\n", sp->name);
            return 1;
        }
        total_ms += ms;
        if (skipped) {
            printf("SKIP %-24s ffmpeg with libx264 not available\n", sp->name);
        } else {
            printf("GEN  %-24s %4ux%-4u  %4zu frames  %7.1f ms (%.2f ms/f)\n", sp->name, sp->view_w, sp->view_h, frames,
                   ms, frames > 0U ? ms / (double)frames : 0.0);
        }
    }
    printf("total generation: %.1f ms across %zu scenes\n", total_ms, count);
    return 0;
}

/* Forks one child per random scene so VmHWM measures per-scene peak RSS without cross-scene poisoning. */
static bool run_random_case_isolated(uint64_t case_seed, const char *spill_dir, const char *pictures_dir,
                                     char *fail_line, size_t fail_cap) {
    int pfd[2] = {-1, -1};
    if (!make_cloexec_pipe(pfd)) {
        snprintf(fail_line, fail_cap, "FAIL seed=0x%016llx [pipe failed]", (unsigned long long)case_seed);
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        snprintf(fail_line, fail_cap, "FAIL seed=0x%016llx [fork failed]", (unsigned long long)case_seed);
        return false;
    }
    if (pid == 0) {
        close(pfd[0]);
        char name[64];
        sc_scene *sc = NULL;
        if (!sc_random_open(case_seed, name, sizeof name, &sc)) {
            char msg[128];
            int n = snprintf(msg, sizeof msg, "FAIL seed=0x%016llx [failed to open]", (unsigned long long)case_seed);
            if (n > 0) {
                (void)write(pfd[1], msg, (size_t)n < sizeof msg ? (size_t)n : sizeof msg - 1U);
            }
            close(pfd[1]);
            _exit(1);
        }
        sc_run_opts opts = {.spill_dir = spill_dir, .pictures_dir = pictures_dir, .ops = NULL};
        sc_result res = sc_run_scene_open(sc, &opts);
        bool ok = res.passed;
        if (!ok) {
            char line[768];
            sc_format_result_line(&res, line, sizeof line);
            char msg[832];
            int n = snprintf(msg, sizeof msg, "%s seed=0x%016llx", line, (unsigned long long)case_seed);
            if (n > 0) {
                (void)write(pfd[1], msg, (size_t)n < sizeof msg ? (size_t)n : sizeof msg - 1U);
            }
        }
        sc_scene_close(sc);
        close(pfd[1]);
        _exit(ok ? 0 : 1);
    }
    close(pfd[1]);
    size_t pos = 0U;
    char discard[256];
    for (;;) {
        ssize_t r = (pos + 1U < fail_cap) ? read(pfd[0], fail_line + pos, fail_cap - 1U - pos)
                                          : read(pfd[0], discard, sizeof discard);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            break;
        }
        if (pos + 1U < fail_cap) {
            pos += (size_t)r;
        }
    }
    fail_line[pos] = '\0';
    close(pfd[0]);
    int code = sc_wait_child(pid);
    if (code == 0) {
        return true;
    }
    if (code != 1 || fail_line[0] == '\0') {
        snprintf(fail_line, fail_cap, "FAIL seed=0x%016llx [child exited abnormally]", (unsigned long long)case_seed);
    }
    return false;
}

static fail_class classify_failure(const char *line) {
    for (size_t c = 0U; c < FAIL_OTHER; ++c) {
        if (strstr(line, FAIL_CLASSES[c].marker) != NULL) {
            return (fail_class)c;
        }
    }
    return FAIL_OTHER;
}

/* Random scenes whose repeating content draws a careless matcher onto a copy one or more periods away. */
static const uint64_t JOIN_SEEDS[] = {
    UINT64_C(0xd17f5e658d235eba), UINT64_C(0x31caf5a75fef4f7e), UINT64_C(0x75fd996b6e08263b),
    UINT64_C(0x95d7c7c2cbf89bec), UINT64_C(0x0b6fc53b25a580c6), UINT64_C(0xf6a30abe993ec95a),
    UINT64_C(0x3997936d77055085), UINT64_C(0xb9a5ff76f0de74b0), UINT64_C(0xf924ea4da1920a66),
    UINT64_C(0x24e6aff2eeea5d80), UINT64_C(0xd16521f3d3cc9dbe), UINT64_C(0x6414a1e8e9c1eeb7),
    UINT64_C(0x0f6f9d4f46ddcb92), UINT64_C(0x6cc960a7ea97a108), UINT64_C(0x4cfd76585a50e09a),
    UINT64_C(0x92c20fb126f883a0), UINT64_C(0xf5d469ac65aa8727), UINT64_C(0xdea22876e077d4a7),
    UINT64_C(0x632950f036898631), UINT64_C(0xffd7d5679d74a0b6), UINT64_C(0xe17ce533c6f507b2),
    UINT64_C(0x79e93832a87c1bc8), UINT64_C(0xc3f953443f19b86f), UINT64_C(0x88976fa110b628f8),
    UINT64_C(0xca4507553195158b), UINT64_C(0x25b3ae032f86f25f), UINT64_C(0xfb9bc325bdb872d2),
    UINT64_C(0xd1ac140fd4544e67), UINT64_C(0x1d3a7a254c0fe56b), UINT64_C(0xf8e2f810a0278e45),
    UINT64_C(0x8a2aeea88cf00ebc), UINT64_C(0xa7bbd8c9ef44a5a1), UINT64_C(0x3995596841055255),
    UINT64_C(0x1898c8d6a7bb5424), UINT64_C(0x334168a204977d6b), UINT64_C(0xaf6609f928b0c728),
    UINT64_C(0x0a45b03cafe97c2d), UINT64_C(0x01f8129daa9d311a), UINT64_C(0x2be0b7c60c93abf2),
    UINT64_C(0x44a51374f6ae07db), UINT64_C(0x4977c717f45e8a4b), UINT64_C(0x323f640eef844d04),
    UINT64_C(0x8f6d16d7a06ac9b3), UINT64_C(0x5cde27751c9a676c), UINT64_C(0xfee2c63132f1f796),
    UINT64_C(0x7dc7f00da6c14551), UINT64_C(0xf0d5736048ebb7e8), UINT64_C(0x409e17fbb37dcd34),
    UINT64_C(0x56fe5f6c214bb9c0), UINT64_C(0xbe4768abf26b4854), UINT64_C(0xdba20f9c435be83c),
    UINT64_C(0xe298e97d080b83f0),
};

static int run_join_seeds(const char *spill_dir) {
    size_t count = sizeof JOIN_SEEDS / sizeof *JOIN_SEEDS;
    size_t wrong = 0U;
    for (size_t i = 0U; i < count; ++i) {
        char line[832];
        if (!run_random_case_isolated(JOIN_SEEDS[i], spill_dir, NULL, line, sizeof line)) {
            fail_class cls = classify_failure(line);
            if (cls == FAIL_FALSE_JOIN || cls == FAIL_OTHER) {
                puts(line);
                wrong += 1U;
            }
        }
    }
    printf("scenes-joins: %zu of %zu scenes without a wrong join\n", count - wrong, count);
    return wrong > 0U ? 1 : 0;
}

static void random_worker_main(int worker_id, uint64_t count, uint64_t base_seed, double deadline, bool all_failures,
                               const char *spill_dir, const char *pictures_dir, int out_fd) {
    FILE *out = fdopen(out_fd, "w");
    if (out == NULL) {
        close(out_fd);
        _exit(2);
    }
    uint64_t ran = 0;
    uint64_t passed = 0;
    uint64_t failed = 0;
    int printed_fails = 0;
    uint64_t class_counts[FAIL_CLASS_COUNT] = {0};

    for (uint64_t idx = (uint64_t)worker_id; count == 0U || idx < count; idx += MAX_WORKERS) {
        if (deadline > 0.0 && now_s() >= deadline) {
            break;
        }
        uint64_t case_seed = sc_random_case_seed(base_seed, idx);
        char fail_line[832];
        bool ok = run_random_case_isolated(case_seed, spill_dir, pictures_dir, fail_line, sizeof fail_line);
        ran += 1U;
        if (ok) {
            passed += 1U;
        } else {
            failed += 1U;
            fail_class cls = classify_failure(fail_line);
            class_counts[cls] += 1U;
            /* A wrong join puts rows where they do not belong, so it is never cut from the report. */
            if (all_failures || cls == FAIL_FALSE_JOIN || printed_fails < MAX_FAIL_PRINT_PER_WORKER) {
                fprintf(out, "%s\n", fail_line);
                fflush(out);
                printed_fails += 1;
            }
        }
    }
    fprintf(out, "DONE %llu %llu %llu", (unsigned long long)ran, (unsigned long long)passed,
            (unsigned long long)failed);
    for (size_t c = 0U; c < FAIL_CLASS_COUNT; ++c) {
        fprintf(out, " %llu", (unsigned long long)class_counts[c]);
    }
    fputc('\n', out);
    fclose(out);
    _exit(0);
}

static void cleanup_random_workers(pid_t pids[MAX_WORKERS], int fds[MAX_WORKERS], int spawned, bool kill_children) {
    for (int k = 0; k < spawned; ++k) {
        if (fds[k] >= 0) {
            close(fds[k]);
            fds[k] = -1;
        }
        if (kill_children && pids[k] > 0) {
            kill(pids[k], SIGTERM);
        }
    }
    for (int k = 0; k < spawned; ++k) {
        if (pids[k] > 0) {
            (void)sc_wait_child(pids[k]);
            pids[k] = -1;
        }
    }
}

static bool parse_worker_totals(const char *line, random_totals *totals) {
    static const char PREFIX[] = "DONE";
    if (strncmp(line, PREFIX, sizeof PREFIX - 1U) != 0) {
        return false;
    }
    uint64_t values[3U + FAIL_CLASS_COUNT] = {0};
    const char *at = line + sizeof PREFIX - 1U;
    for (size_t i = 0U; i < sizeof values / sizeof *values; ++i) {
        char *end = NULL;
        values[i] = strtoull(at, &end, 10);
        if (end == at) {
            return false;
        }
        at = end;
    }
    totals->ran += values[0];
    totals->passed += values[1];
    totals->failed += values[2];
    for (size_t c = 0U; c < FAIL_CLASS_COUNT; ++c) {
        totals->classes[c] += values[3U + c];
    }
    return true;
}

static void consume_worker_lines(char *buf, size_t *blen, random_totals *totals) {
    char *nl = NULL;
    while ((nl = strchr(buf, '\n')) != NULL) {
        *nl = '\0';
        if (!parse_worker_totals(buf, totals)) {
            puts(buf);
        }
        size_t rem = *blen - (size_t)(nl - buf + 1);
        memmove(buf, nl + 1, rem);
        *blen = rem;
        buf[*blen] = '\0';
    }
}

static int run_random_parallel(uint64_t count, uint64_t base_seed, double seconds, bool all_failures,
                               const char *spill_dir, const char *pictures_dir) {
    double t0 = now_s();
    double deadline = seconds > 0.0 ? t0 + seconds : 0.0;
    pid_t pids[MAX_WORKERS] = {-1, -1, -1, -1};
    int fds[MAX_WORKERS] = {-1, -1, -1, -1};
    char bufs[MAX_WORKERS][4096];
    size_t blens[MAX_WORKERS] = {0};

    for (int w = 0; w < MAX_WORKERS; ++w) {
        int pfd[2] = {-1, -1};
        if (!make_cloexec_pipe(pfd)) {
            cleanup_random_workers(pids, fds, w, true);
            return 1;
        }
        pid_t pid = fork();
        if (pid < 0) {
            close(pfd[0]);
            close(pfd[1]);
            cleanup_random_workers(pids, fds, w, true);
            return 1;
        }
        if (pid == 0) {
            for (int k = 0; k < w; ++k) {
                close(fds[k]);
            }
            close(pfd[0]);
            random_worker_main(w, count, base_seed, deadline, all_failures, spill_dir, pictures_dir, pfd[1]);
        }
        close(pfd[1]);
        pids[w] = pid;
        fds[w] = pfd[0];
    }

    random_totals totals = {0};
    int open_fds = MAX_WORKERS;
    while (open_fds > 0) {
        struct pollfd pfds[MAX_WORKERS];
        for (int w = 0; w < MAX_WORKERS; ++w) {
            pfds[w] = (struct pollfd){.fd = fds[w], .events = fds[w] >= 0 ? POLLIN : 0};
        }
        if (poll(pfds, MAX_WORKERS, 250) < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        for (int w = 0; w < MAX_WORKERS; ++w) {
            if (fds[w] < 0 || (pfds[w].revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
                continue;
            }
            ssize_t r = read(fds[w], bufs[w] + blens[w], sizeof bufs[w] - 1U - blens[w]);
            if (r < 0 && errno == EINTR) {
                continue;
            }
            if (r <= 0) {
                close(fds[w]);
                fds[w] = -1;
                open_fds -= 1;
                continue;
            }
            blens[w] += (size_t)r;
            bufs[w][blens[w]] = '\0';
            consume_worker_lines(bufs[w], &blens[w], &totals);
        }
    }

    int crashed = 0;
    for (int w = 0; w < MAX_WORKERS; ++w) {
        if (fds[w] >= 0) {
            close(fds[w]);
            fds[w] = -1;
        }
        if (sc_wait_child(pids[w]) != 0) {
            crashed += 1;
        }
    }
    double elapsed = now_s() - t0;
    printf("random summary: %llu passed, %llu failed of %llu cases in %.2fs (%.1f cases/s, 4 workers, seed=%llu)\n",
           (unsigned long long)totals.passed, (unsigned long long)totals.failed, (unsigned long long)totals.ran,
           elapsed, elapsed > 0.0 ? (double)totals.ran / elapsed : 0.0, (unsigned long long)base_seed);
    if (totals.failed > 0U) {
        fputs("failures by kind:", stdout);
        for (size_t c = 0U; c < FAIL_CLASS_COUNT; ++c) {
            printf("%s %s %llu", c > 0U ? "," : "", FAIL_CLASSES[c].label, (unsigned long long)totals.classes[c]);
        }
        putchar('\n');
    }
    return (totals.failed > 0U || crashed > 0 || totals.ran == 0U) ? 1 : 0;
}

static bool spawn_scene_child(const char *self_path, const char *scene_name, const char *spill_dir,
                              const char *pictures_dir, child_job *job) {
    int pfd[2] = {-1, -1};
    if (!make_cloexec_pipe(pfd)) {
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        if (pfd[1] != STDOUT_FILENO) {
            dup2(pfd[1], STDOUT_FILENO);
            close(pfd[1]);
        } else {
            (void)fcntl(STDOUT_FILENO, F_SETFD, 0);
        }
        if (pfd[0] != STDOUT_FILENO) {
            close(pfd[0]);
        }
        const char *argv[10];
        int argc = 0;
        argv[argc++] = self_path;
        argv[argc++] = "--scene";
        argv[argc++] = scene_name;
        if (spill_dir != NULL) {
            argv[argc++] = "--spill-dir";
            argv[argc++] = spill_dir;
        }
        if (pictures_dir != NULL) {
            argv[argc++] = "--pictures";
            argv[argc++] = pictures_dir;
        }
        argv[argc] = NULL;
        execv(self_path, (char *const *)(uintptr_t)argv);
        _exit(127);
    }
    close(pfd[1]);
    job->pid = pid;
    job->fd = pfd[0];
    return true;
}

static void finish_child_job(child_job *job) {
    while (job->line_len > 0U && (job->line[job->line_len - 1U] == '\n' || job->line[job->line_len - 1U] == '\r')) {
        job->line[--job->line_len] = '\0';
    }
    close(job->fd);
    job->fd = -1;
    job->exit_code = sc_wait_child(job->pid);
    job->done = true;
}

static bool drain_child_job(child_job *job) {
    char discard[256];
    ssize_t r = (job->line_len + 1U < sizeof job->line)
                    ? read(job->fd, job->line + job->line_len, sizeof job->line - 1U - job->line_len)
                    : read(job->fd, discard, sizeof discard);
    if (r < 0 && errno == EINTR) {
        return false;
    }
    if (r <= 0) {
        finish_child_job(job);
        return true;
    }
    if (job->line_len + 1U < sizeof job->line) {
        job->line_len += (size_t)r;
        job->line[job->line_len] = '\0';
    }
    return false;
}

static void abort_active_jobs(child_job *jobs, size_t launched) {
    for (size_t i = 0; i < launched; ++i) {
        if (!jobs[i].done) {
            if (jobs[i].fd >= 0) {
                close(jobs[i].fd);
                jobs[i].fd = -1;
            }
            if (jobs[i].pid > 0) {
                kill(jobs[i].pid, SIGTERM);
            }
        }
    }
    for (size_t i = 0; i < launched; ++i) {
        if (!jobs[i].done && jobs[i].pid > 0) {
            (void)sc_wait_child(jobs[i].pid);
            jobs[i].done = true;
        }
    }
}

static int run_all_parallel(const char *self_path, const char *spill_dir, const char *pictures_dir) {
    size_t count = sc_scene_spec_count();
    child_job *jobs = calloc(count, sizeof *jobs);
    if (jobs == NULL) {
        return 1;
    }
    for (size_t i = 0; i < count; ++i) {
        jobs[i].fd = -1;
    }
    double t0 = now_s();
    size_t launched = 0;
    size_t active = 0;
    size_t next_print = 0;
    size_t passed = 0;
    size_t failed = 0;
    size_t skipped = 0;

    while (launched < count || active > 0U) {
        while (launched < count && active < MAX_WORKERS) {
            const sc_spec *sp = sc_scene_spec_at(launched);
            if (!spawn_scene_child(self_path, sp->name, spill_dir, pictures_dir, &jobs[launched])) {
                fprintf(stderr, "failed to fork scene %s\n", sp->name);
                abort_active_jobs(jobs, launched);
                free(jobs);
                return 1;
            }
            launched += 1U;
            active += 1U;
        }

        struct pollfd pfds[MAX_WORKERS];
        size_t job_idx[MAX_WORKERS];
        nfds_t nfds = 0;
        for (size_t i = next_print; i < launched && nfds < MAX_WORKERS; ++i) {
            if (!jobs[i].done && jobs[i].fd >= 0) {
                pfds[nfds] = (struct pollfd){.fd = jobs[i].fd, .events = POLLIN};
                job_idx[nfds] = i;
                nfds += 1U;
            }
        }
        if (nfds == 0U) {
            break;
        }
        if (poll(pfds, nfds, 250) < 0) {
            if (errno == EINTR) {
                continue;
            }
            abort_active_jobs(jobs, launched);
            free(jobs);
            return 1;
        }
        for (nfds_t k = 0; k < nfds; ++k) {
            if ((pfds[k].revents & (POLLIN | POLLHUP | POLLERR)) != 0 && drain_child_job(&jobs[job_idx[k]])) {
                active -= 1U;
            }
        }
        while (next_print < launched && jobs[next_print].done) {
            puts(jobs[next_print].line);
            if (jobs[next_print].exit_code != 0) {
                failed += 1U;
            } else if (strncmp(jobs[next_print].line, "SKIP", 4) == 0) {
                skipped += 1U;
            } else {
                passed += 1U;
            }
            next_print += 1U;
        }
    }
    double elapsed = now_s() - t0;
    printf("summary: %zu passed, %zu failed, %zu skipped of %zu scenes in %.2fs (4 workers)\n", passed, failed, skipped,
           count, elapsed);
    free(jobs);
    return passed + skipped == count ? 0 : 1;
}

int main(int argc, char **argv) {
    /* A parent that ignores SIGCHLD passes that on, and then no child leaves a status behind. */
    signal(SIGCHLD, SIG_DFL);
    const char *scene_name = NULL;
    const char *pictures_dir = NULL;
    char spill_buf[1024];
    if (!default_spill_dir(spill_buf, sizeof spill_buf)) {
        fprintf(stderr, "spill dir path too long\n");
        return 2;
    }
    const char *spill_dir = spill_buf;
    bool gen_only = false;
    bool random_mode = false;
    bool joins_mode = false;
    bool replay_mode = false;
    uint64_t random_count = 0;
    uint64_t seed = 1U;
    double seconds = 0.0;
    bool all_failures = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--list") == 0) {
            for (size_t k = 0; k < sc_scene_spec_count(); ++k) {
                puts(sc_scene_spec_at(k)->name);
            }
            return 0;
        }
        if (strcmp(argv[i], "--gen-only") == 0) {
            gen_only = true;
        } else if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
            scene_name = argv[++i];
        } else if (strcmp(argv[i], "--pictures") == 0 && i + 1 < argc) {
            pictures_dir = argv[++i];
        } else if (strcmp(argv[i], "--spill-dir") == 0 && i + 1 < argc) {
            spill_dir = argv[++i];
        } else if (strcmp(argv[i], "--random") == 0 && i + 1 < argc && parse_u64(argv[i + 1], &random_count)) {
            random_mode = true;
            i += 1;
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc && parse_u64(argv[i + 1], &seed)) {
            i += 1;
        } else if (strcmp(argv[i], "--joins") == 0) {
            joins_mode = true;
        } else if (strcmp(argv[i], "--all-failures") == 0) {
            all_failures = true;
        } else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc && parse_double_val(argv[i + 1], &seconds)) {
            i += 1;
        } else if (strcmp(argv[i], "--replay-seed") == 0 && i + 1 < argc && parse_u64(argv[i + 1], &seed)) {
            replay_mode = true;
            i += 1;
        } else {
            fprintf(stderr,
                    "usage: %s [--list] [--gen-only] [--scene NAME] [--random N --seed S --seconds T [--all-failures]] "
                    "[--replay-seed S] [--joins] [--pictures DIR] [--spill-dir DIR]\n",
                    argv[0]);
            return 2;
        }
    }

    if (gen_only) {
        return run_gen_bench();
    }
    if (replay_mode) {
        return run_replay_seed(seed, spill_dir, pictures_dir);
    }
    if (joins_mode) {
        return run_join_seeds(spill_dir);
    }
    if (random_mode) {
        return run_random_parallel(random_count, seed, seconds, all_failures, spill_dir, pictures_dir);
    }
    if (scene_name != NULL) {
        return run_single_scene(scene_name, spill_dir, pictures_dir);
    }
    return run_all_parallel(argv[0], spill_dir, pictures_dir);
}
