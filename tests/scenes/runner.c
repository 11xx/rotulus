#define _POSIX_C_SOURCE 200809L

#include "random_scene.h"
#include "scenes.h"
#include "score.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum {
    MAX_WORKERS = 4,
    MAX_FAIL_PRINT_PER_WORKER = 15,
};

typedef struct child_job {
    size_t scene_idx;
    pid_t pid;
    int fd;
    char line[768];
    int exit_code;
    bool done;
} child_job;

static double now_s(void) {
    struct timespec ts = {0};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void default_spill_dir(char *buf, size_t cap) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    if (xdg != NULL && xdg[0] != '\0') {
        snprintf(buf, cap, "%s/rotulus/scenes", xdg);
    } else {
        snprintf(buf, cap, "%s/.local/cache/rotulus/scenes", home != NULL ? home : ".");
    }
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
            printf("SKIP %-24s ffmpeg not found\n", sp->name);
        } else {
            printf("GEN  %-24s %4ux%-4u  %4zu frames  %7.1f ms (%.2f ms/f)\n", sp->name, sp->view_w, sp->view_h, frames,
                   ms, frames > 0U ? ms / (double)frames : 0.0);
        }
    }
    printf("total generation: %.1f ms across %zu scenes\n", total_ms, count);
    return 0;
}

static void random_worker_main(int worker_id, uint64_t count, uint64_t base_seed, double deadline,
                               const char *spill_dir, const char *pictures_dir, int out_fd) {
    FILE *out = fdopen(out_fd, "w");
    if (out == NULL) {
        _exit(2);
    }
    uint64_t ran = 0;
    uint64_t passed = 0;
    uint64_t failed = 0;
    int printed_fails = 0;
    sc_run_opts opts = {.spill_dir = spill_dir, .pictures_dir = pictures_dir, .ops = NULL};

    for (uint64_t idx = (uint64_t)worker_id; count == 0U || idx < count; idx += MAX_WORKERS) {
        if (deadline > 0.0 && now_s() >= deadline) {
            break;
        }
        uint64_t case_seed = sc_random_case_seed(base_seed, idx);
        char name[64];
        sc_scene *sc = NULL;
        if (!sc_random_open(case_seed, name, sizeof name, &sc)) {
            failed += 1U;
            ran += 1U;
            if (printed_fails < MAX_FAIL_PRINT_PER_WORKER) {
                fprintf(out, "FAIL seed=0x%016llx [failed to open]\n", (unsigned long long)case_seed);
                fflush(out);
                printed_fails += 1;
            }
            continue;
        }
        sc_result res = sc_run_scene_open(sc, &opts);
        ran += 1U;
        if (res.passed) {
            passed += 1U;
        } else {
            failed += 1U;
            if (printed_fails < MAX_FAIL_PRINT_PER_WORKER) {
                char line[768];
                sc_format_result_line(&res, line, sizeof line);
                fprintf(out, "%s seed=0x%016llx\n", line, (unsigned long long)case_seed);
                fflush(out);
                printed_fails += 1;
            }
        }
        sc_scene_close(sc);
    }
    fprintf(out, "DONE %llu %llu %llu\n", (unsigned long long)ran, (unsigned long long)passed,
            (unsigned long long)failed);
    fclose(out);
    _exit(0);
}

static int run_random_parallel(uint64_t count, uint64_t base_seed, double seconds, const char *spill_dir,
                               const char *pictures_dir) {
    double t0 = now_s();
    double deadline = seconds > 0.0 ? t0 + seconds : 0.0;
    pid_t pids[MAX_WORKERS] = {-1, -1, -1, -1};
    int fds[MAX_WORKERS] = {-1, -1, -1, -1};
    char bufs[MAX_WORKERS][4096];
    size_t blens[MAX_WORKERS] = {0};

    for (int w = 0; w < MAX_WORKERS; ++w) {
        int pfd[2] = {-1, -1};
        if (pipe(pfd) != 0) {
            return 1;
        }
        pid_t pid = fork();
        if (pid < 0) {
            close(pfd[0]);
            close(pfd[1]);
            return 1;
        }
        if (pid == 0) {
            for (int k = 0; k < w; ++k) {
                close(fds[k]);
            }
            close(pfd[0]);
            random_worker_main(w, count, base_seed, deadline, spill_dir, pictures_dir, pfd[1]);
        }
        close(pfd[1]);
        pids[w] = pid;
        fds[w] = pfd[0];
    }

    uint64_t tot_ran = 0;
    uint64_t tot_pass = 0;
    uint64_t tot_fail = 0;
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
            if (r <= 0) {
                close(fds[w]);
                fds[w] = -1;
                open_fds -= 1;
                continue;
            }
            blens[w] += (size_t)r;
            bufs[w][blens[w]] = '\0';
            char *nl = NULL;
            while ((nl = strchr(bufs[w], '\n')) != NULL) {
                *nl = '\0';
                unsigned long long rr = 0;
                unsigned long long pp = 0;
                unsigned long long ff = 0;
                if (sscanf(bufs[w], "DONE %llu %llu %llu", &rr, &pp, &ff) == 3) {
                    tot_ran += rr;
                    tot_pass += pp;
                    tot_fail += ff;
                } else {
                    puts(bufs[w]);
                }
                size_t rem = blens[w] - (size_t)(nl - bufs[w] + 1);
                memmove(bufs[w], nl + 1, rem);
                blens[w] = rem;
                bufs[w][blens[w]] = '\0';
            }
        }
    }
    int crashed = 0;
    for (int w = 0; w < MAX_WORKERS; ++w) {
        int st = 0;
        while (waitpid(pids[w], &st, 0) < 0 && errno == EINTR) {
        }
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            crashed += 1;
        }
    }
    double elapsed = now_s() - t0;
    printf("random summary: %llu passed, %llu failed of %llu cases in %.2fs (%.1f cases/s, 4 workers, seed=%llu)\n",
           (unsigned long long)tot_pass, (unsigned long long)tot_fail, (unsigned long long)tot_ran, elapsed,
           elapsed > 0.0 ? (double)tot_ran / elapsed : 0.0, (unsigned long long)base_seed);
    return (tot_fail > 0U || crashed > 0 || tot_ran == 0U) ? 1 : 0;
}

static bool spawn_scene_child(const char *self_path, const char *scene_name, const char *spill_dir,
                              const char *pictures_dir, child_job *job) {
    int pfd[2] = {-1, -1};
    if (pipe(pfd) != 0) {
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[0]);
        close(pfd[1]);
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

static void collect_child(child_job *job, int wstatus) {
    size_t pos = 0;
    while (pos + 1U < sizeof job->line) {
        ssize_t r = read(job->fd, job->line + pos, sizeof job->line - 1U - pos);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            break;
        }
        pos += (size_t)r;
    }
    job->line[pos] = '\0';
    while (pos > 0U && (job->line[pos - 1U] == '\n' || job->line[pos - 1U] == '\r')) {
        job->line[--pos] = '\0';
    }
    close(job->fd);
    job->fd = -1;
    job->exit_code = WIFEXITED(wstatus) ? WEXITSTATUS(wstatus) : 128;
    job->done = true;
}

static int run_all_parallel(const char *self_path, const char *spill_dir, const char *pictures_dir) {
    size_t count = sc_scene_spec_count();
    child_job *jobs = calloc(count, sizeof *jobs);
    if (jobs == NULL) {
        return 1;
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
            jobs[launched].scene_idx = launched;
            if (!spawn_scene_child(self_path, sp->name, spill_dir, pictures_dir, &jobs[launched])) {
                fprintf(stderr, "failed to fork scene %s\n", sp->name);
                free(jobs);
                return 1;
            }
            launched += 1U;
            active += 1U;
        }
        int st = 0;
        pid_t done_pid = waitpid(-1, &st, 0);
        if (done_pid < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        for (size_t i = 0; i < launched; ++i) {
            if (!jobs[i].done && jobs[i].pid == done_pid) {
                collect_child(&jobs[i], st);
                active -= 1U;
                break;
            }
        }
        while (next_print < launched && jobs[next_print].done) {
            puts(jobs[next_print].line);
            if (strncmp(jobs[next_print].line, "SKIP", 4) == 0) {
                skipped += 1U;
            } else if (jobs[next_print].exit_code == 0) {
                passed += 1U;
            } else {
                failed += 1U;
            }
            next_print += 1U;
        }
    }
    double elapsed = now_s() - t0;
    printf("summary: %zu passed, %zu failed, %zu skipped of %zu scenes in %.2fs (4 workers)\n", passed, failed, skipped,
           count, elapsed);
    free(jobs);
    return failed > 0U ? 1 : 0;
}

int main(int argc, char **argv) {
    const char *scene_name = NULL;
    const char *pictures_dir = NULL;
    char spill_buf[1024];
    default_spill_dir(spill_buf, sizeof spill_buf);
    const char *spill_dir = spill_buf;
    bool gen_only = false;
    bool random_mode = false;
    bool replay_mode = false;
    uint64_t random_count = 0;
    uint64_t seed = 1U;
    double seconds = 0.0;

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
        } else if (strcmp(argv[i], "--random") == 0 && i + 1 < argc) {
            random_mode = true;
            random_count = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            seconds = strtod(argv[++i], NULL);
        } else if (strcmp(argv[i], "--replay-seed") == 0 && i + 1 < argc) {
            replay_mode = true;
            seed = strtoull(argv[++i], NULL, 0);
        } else {
            fprintf(stderr,
                    "usage: %s [--list] [--gen-only] [--scene NAME] [--random N --seed S --seconds T] "
                    "[--replay-seed S] [--pictures DIR] [--spill-dir DIR]\n",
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
    if (random_mode) {
        return run_random_parallel(random_count, seed, seconds, spill_dir, pictures_dir);
    }
    if (scene_name != NULL) {
        return run_single_scene(scene_name, spill_dir, pictures_dir);
    }
    return run_all_parallel(argv[0], spill_dir, pictures_dir);
}
