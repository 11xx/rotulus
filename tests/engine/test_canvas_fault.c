#define _GNU_SOURCE

#include "engine/canvas.h"

#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dirent.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

enum {
    TILE_BYTES = ROT_CANVAS_TILE * ROT_CANVAS_TILE * 4,
};

typedef enum io_fail_mode {
    IO_FAIL_NONE = 0,
    IO_FAIL_ERRNO,
    IO_FAIL_ZERO,
    IO_FAIL_SHORT_THEN_ERRNO,
} io_fail_mode;

typedef struct fault_state {
    int alloc_countdown;
    bool alloc_triggered;

    int pwrite_countdown;
    io_fail_mode pwrite_mode;
    int pwrite_errno;
    bool pwrite_triggered;
    size_t pwrite_max_chunk;
    int pwrite_calls;
    int last_pwrite_fd;

    int pread_calls;
    int pread_countdown;
    io_fail_mode pread_mode;
    int pread_errno;
    bool pread_triggered;
    size_t pread_max_chunk;
    bool pread_corrupt;

    int eintr_every;
    int eintr_counter;

    int reject_otmpfile_errno;
    int otmpfile_rejected;
    int fail_mkostemp_errno;
    int mkostemp_calls;
    int fail_mkdir_errno;
} fault_state;

static fault_state fault;

void *__real_malloc(size_t size);
void *__real_calloc(size_t nmemb, size_t size);
void *__real_realloc(void *ptr, size_t size);
ssize_t __real_pwrite(int fd, const void *buf, size_t count, off_t offset);
ssize_t __real_pread(int fd, void *buf, size_t count, off_t offset);
int __real_open(const char *path, int flags, ...);
int __real_mkostemp(char *tmpl, int flags);
int __real_mkdir(const char *path, mode_t mode);

void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t nmemb, size_t size);
void *__wrap_realloc(void *ptr, size_t size);
ssize_t __wrap_pwrite(int fd, const void *buf, size_t count, off_t offset);
ssize_t __wrap_pread(int fd, void *buf, size_t count, off_t offset);
int __wrap_open(const char *path, int flags, ...);
int __wrap_mkostemp(char *tmpl, int flags);
int __wrap_mkdir(const char *path, mode_t mode);

static bool should_fail_alloc(void) {
    if (fault.alloc_countdown > 0) {
        fault.alloc_countdown -= 1;
        if (fault.alloc_countdown == 0) {
            fault.alloc_triggered = true;
            errno = ENOMEM;
            return true;
        }
    }
    return false;
}

void *__wrap_malloc(size_t size) {
    if (should_fail_alloc()) {
        return NULL;
    }
    return __real_malloc(size);
}

void *__wrap_calloc(size_t nmemb, size_t size) {
    if (should_fail_alloc()) {
        return NULL;
    }
    return __real_calloc(nmemb, size);
}

void *__wrap_realloc(void *ptr, size_t size) {
    if (should_fail_alloc()) {
        return NULL;
    }
    return __real_realloc(ptr, size);
}

ssize_t __wrap_pwrite(int fd, const void *buf, size_t count, off_t offset) {
    fault.pwrite_calls += 1;
    fault.last_pwrite_fd = fd;
    if (fault.eintr_every > 0 && (++fault.eintr_counter % fault.eintr_every) == 0) {
        errno = EINTR;
        return -1;
    }
    if (fault.pwrite_countdown > 0) {
        fault.pwrite_countdown -= 1;
        if (fault.pwrite_countdown == 0) {
            fault.pwrite_triggered = true;
            if (fault.pwrite_mode == IO_FAIL_ERRNO) {
                errno = fault.pwrite_errno;
                return -1;
            }
            if (fault.pwrite_mode == IO_FAIL_ZERO) {
                return 0;
            }
            if (fault.pwrite_mode == IO_FAIL_SHORT_THEN_ERRNO) {
                size_t part = count > 1U ? count / 2U : 1U;
                fault.pwrite_mode = IO_FAIL_ERRNO;
                fault.pwrite_countdown = 1;
                return __real_pwrite(fd, buf, part, offset);
            }
        }
    }
    if (fault.pwrite_max_chunk > 0 && count > fault.pwrite_max_chunk) {
        count = fault.pwrite_max_chunk;
    }
    return __real_pwrite(fd, buf, count, offset);
}

ssize_t __wrap_pread(int fd, void *buf, size_t count, off_t offset) {
    fault.pread_calls += 1;
    if (fault.pread_corrupt) {
        fault.pread_triggered = true;
        memset(buf, 0xFF, count);
        return (ssize_t)count;
    }
    if (fault.eintr_every > 0 && (++fault.eintr_counter % fault.eintr_every) == 0) {
        errno = EINTR;
        return -1;
    }
    if (fault.pread_countdown > 0) {
        fault.pread_countdown -= 1;
        if (fault.pread_countdown == 0) {
            fault.pread_triggered = true;
            if (fault.pread_mode == IO_FAIL_ERRNO) {
                errno = fault.pread_errno;
                return -1;
            }
            if (fault.pread_mode == IO_FAIL_ZERO) {
                return 0;
            }
            if (fault.pread_mode == IO_FAIL_SHORT_THEN_ERRNO) {
                size_t part = count > 1U ? count / 2U : 1U;
                fault.pread_mode = IO_FAIL_ERRNO;
                fault.pread_countdown = 1;
                return __real_pread(fd, buf, part, offset);
            }
        }
    }
    if (fault.pread_max_chunk > 0 && count > fault.pread_max_chunk) {
        count = fault.pread_max_chunk;
    }
    return __real_pread(fd, buf, count, offset);
}

int __wrap_open(const char *path, int flags, ...) {
    mode_t mode = 0;
    bool has_mode = (flags & O_CREAT) != 0;
#ifdef O_TMPFILE
    if ((flags & O_TMPFILE) == O_TMPFILE) {
        has_mode = true;
        if (fault.reject_otmpfile_errno != 0) {
            fault.otmpfile_rejected += 1;
            errno = fault.reject_otmpfile_errno;
            return -1;
        }
    }
#endif
    if (has_mode) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
        return __real_open(path, flags, mode);
    }
    return __real_open(path, flags);
}

int __wrap_mkostemp(char *tmpl, int flags) {
    fault.mkostemp_calls += 1;
    if (fault.fail_mkostemp_errno != 0) {
        errno = fault.fail_mkostemp_errno;
        return -1;
    }
    return __real_mkostemp(tmpl, flags);
}

int __wrap_mkdir(const char *path, mode_t mode) {
    if (fault.fail_mkdir_errno != 0) {
        errno = fault.fail_mkdir_errno;
        return -1;
    }
    return __real_mkdir(path, mode);
}

static void fault_reset(void) {
    fault = (fault_state){0};
}

static void arm_alloc(int fail_at) {
    fault_reset();
    fault.alloc_countdown = fail_at;
}

static void arm_pwrite(int fail_at, io_fail_mode mode, int err) {
    fault_reset();
    fault.pwrite_countdown = fail_at;
    fault.pwrite_mode = mode;
    fault.pwrite_errno = err;
}

static void arm_pread(int fail_at, io_fail_mode mode, int err) {
    fault_reset();
    fault.pread_countdown = fail_at;
    fault.pread_mode = mode;
    fault.pread_errno = err;
}

static void make_test_root(char *buf, size_t cap) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    int n = 0;
    if (xdg != NULL && xdg[0] != '\0') {
        n = snprintf(buf, cap, "%s/rotulus/canvas-fault-%ld", xdg, (long)getpid());
    } else {
        const char *home = getenv("HOME");
        assert(home != NULL && home[0] != '\0');
        n = snprintf(buf, cap, "%s/.cache/rotulus/canvas-fault-%ld", home, (long)getpid());
    }
    assert(n > 0 && (size_t)n < cap);
}

static void fill_tile_gen(uint8_t *buf, int32_t tx, uint8_t tag, bool noisy) {
    if (noisy) {
        uint32_t s = (uint32_t)(tx + 17) * 2654435761U ^ ((uint32_t)tag * 2246822519U);
        for (size_t i = 0; i < TILE_BYTES; i += 4U) {
            s ^= s << 13;
            s ^= s >> 17;
            s ^= s << 5;
            buf[i + 0] = (uint8_t)(s & 255U);
            buf[i + 1] = (uint8_t)((s >> 8) & 255U);
            buf[i + 2] = (uint8_t)((s >> 16) & 255U);
            buf[i + 3] = 255U;
        }
        return;
    }
    for (uint32_t y = 0; y < ROT_CANVAS_TILE; ++y) {
        uint8_t *row = buf + (size_t)y * ROT_CANVAS_TILE * 4U;
        for (uint32_t x = 0; x < ROT_CANVAS_TILE; ++x) {
            row[x * 4 + 0] = (uint8_t)((uint32_t)(tx * 29 + (int32_t)tag * 13 + (int32_t)(x >> 3)) & 255U);
            row[x * 4 + 1] = (uint8_t)((uint32_t)(tx * 11 + (int32_t)(y >> 2)) & 255U);
            row[x * 4 + 2] = (uint8_t)((x + y + tag) & 255U);
            row[x * 4 + 3] = 255U;
        }
    }
}

static void fill_two_tile_view(uint8_t *view, int32_t tx0, uint8_t tag, uint8_t *scratch) {
    fill_tile_gen(scratch, tx0, tag, false);
    for (uint32_t y = 0; y < ROT_CANVAS_TILE; ++y) {
        memcpy(view + (size_t)y * 512 * 4U, scratch + (size_t)y * 256 * 4U, 256 * 4U);
    }
    fill_tile_gen(scratch, tx0 + 1, tag, false);
    for (uint32_t y = 0; y < ROT_CANVAS_TILE; ++y) {
        memcpy(view + (size_t)y * 512 * 4U + 256 * 4U, scratch + (size_t)y * 256 * 4U, 256 * 4U);
    }
}

static void verify_tile_exact(rot_canvas *c, int32_t tx, uint8_t tag, bool noisy, uint8_t *exp, uint8_t *got) {
    fill_tile_gen(exp, tx, tag, noisy);
    rot_box bx = {tx * ROT_CANVAS_TILE, 0, (tx + 1) * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
    assert(rot_canvas_read(c, bx, got, ROT_CANVAS_TILE * 4U) == ROT_OK);
    assert(memcmp(got, exp, TILE_BYTES) == 0);
}

static void paint_tile_row(rot_canvas *c, int32_t tx0, int32_t count, uint8_t tag, uint8_t qval, bool noisy) {
    uint8_t *pix = malloc(TILE_BYTES);
    uint8_t q[ROT_CANVAS_TILE];
    assert(pix != NULL);
    memset(q, qval, sizeof q);
    rot_view_quality vq = {.row = q, .column = q};
    rot_frame fr = {ROT_CANVAS_TILE, ROT_CANVAS_TILE, ROT_CANVAS_TILE * 4U, pix, false};
    for (int32_t i = 0; i < count; ++i) {
        fill_tile_gen(pix, tx0 + i, tag, noisy);
        assert(rot_canvas_paint(c, &fr, (tx0 + i) * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
    }
    free(pix);
}

static rot_canvas *open_budget4(const char *spill_dir) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = spill_dir};
    rot_canvas *c = NULL;
    assert(rot_canvas_open(&cfg, &c) == ROT_OK);
    return c;
}

static size_t count_dir_entries(const char *dir) {
    DIR *dp = opendir(dir);
    assert(dp != NULL);
    size_t count = 0;
    struct dirent *ent = NULL;
    while ((ent = readdir(dp)) != NULL) {
        if (strcmp(ent->d_name, ".") != 0 && strcmp(ent->d_name, "..") != 0) {
            count += 1U;
        }
    }
    closedir(dp);
    return count;
}

static void test_mkostemp_fallback(const char *root) {
    char dir[512];
    assert(snprintf(dir, sizeof dir, "%s/mkostemp", root) > 0);
    uint8_t *exp = malloc(TILE_BYTES);
    uint8_t *got = malloc(TILE_BYTES);
    assert(exp != NULL && got != NULL);

    /* Force O_TMPFILE rejection with EOPNOTSUPP and EINVAL, verify mkostemp + unlink. */
    int errnos[2] = {EOPNOTSUPP, EINVAL};
    for (size_t k = 0; k < 2; ++k) {
        rot_canvas *c = open_budget4(dir);
        fault_reset();
        fault.reject_otmpfile_errno = errnos[k];
        paint_tile_row(c, 0, 10, 1, 100, false);
        assert(fault.otmpfile_rejected == 1);
        assert(fault.mkostemp_calls == 1);
        fault_reset();

        assert(count_dir_entries(dir) == 0);
        for (int32_t tx = 0; tx < 10; ++tx) {
            verify_tile_exact(c, tx, 1, false, exp, got);
        }
        rot_canvas_close(c);
    }

    /* Inject mkostemp failure: earlier 4 resident tiles remain readable and recovery succeeds. */
    rot_canvas *c = open_budget4(dir);
    paint_tile_row(c, 0, 4, 2, 100, false);
    uint8_t q[ROT_CANVAS_TILE];
    memset(q, 100, sizeof q);
    rot_view_quality vq = {.row = q, .column = q};
    fill_tile_gen(exp, 4, 2, false);
    rot_frame fr = {ROT_CANVAS_TILE, ROT_CANVAS_TILE, ROT_CANVAS_TILE * 4U, exp, false};

    fault_reset();
    fault.reject_otmpfile_errno = EOPNOTSUPP;
    fault.fail_mkostemp_errno = EACCES;
    assert(rot_canvas_paint(c, &fr, 4 * ROT_CANVAS_TILE, 0, &vq) == ROT_ERR_IO);
    assert(fault.mkostemp_calls == 1);
    fault_reset();

    for (int32_t tx = 0; tx < 4; ++tx) {
        verify_tile_exact(c, tx, 2, false, exp, got);
    }
    fill_tile_gen(exp, 4, 2, false);
    fault.reject_otmpfile_errno = EOPNOTSUPP;
    assert(rot_canvas_paint(c, &fr, 4 * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
    assert(fault.mkostemp_calls == 1);
    fault_reset();
    for (int32_t tx = 0; tx < 5; ++tx) {
        verify_tile_exact(c, tx, 2, false, exp, got);
    }

    rot_canvas_close(c);
    free(exp);
    free(got);
    rmdir(dir);
}

static void test_short_io_and_eintr(const char *root) {
    rot_canvas *a = open_budget4(root);
    rot_canvas *b = open_budget4(root);
    uint8_t *exp = malloc(TILE_BYTES);
    uint8_t *got = malloc(TILE_BYTES);
    assert(exp != NULL && got != NULL);

    fault_reset();
    fault.pwrite_max_chunk = 1024;
    fault.pread_max_chunk = 1024;
    fault.eintr_every = 5;

    paint_tile_row(a, 0, 8, 3, 120, false);
    paint_tile_row(b, 0, 6, 4, 200, false);
    assert(rot_canvas_distrust(a, (rot_box){0, 0, 512, 256}) == ROT_OK);
    assert(rot_canvas_merge(a, b, 100, 0) == ROT_OK);

    rot_box bx = {0, 0, 256, 256};
    assert(rot_canvas_read(a, bx, got, ROT_CANVAS_TILE * 4U) == ROT_OK);
    uint8_t *luma = malloc(ROT_CANVAS_TILE * ROT_CANVAS_TILE);
    uint8_t *qual = malloc(ROT_CANVAS_TILE * ROT_CANVAS_TILE);
    assert(luma != NULL && qual != NULL);
    assert(rot_canvas_read_luma(a, bx, luma, qual, ROT_CANVAS_TILE) == ROT_OK);
    fault_reset();

    for (int32_t tx = 0; tx < 6; ++tx) {
        verify_tile_exact(b, tx, 4, false, exp, got);
    }
    free(luma);
    free(qual);
    free(exp);
    free(got);
    rot_canvas_close(b);
    rot_canvas_close(a);
}

static void test_alloc_faults_open(const char *root) {
    rot_canvas_config cfg = {.memory_bytes = 4U * TILE_BYTES, .spill_dir = root};
    int hits = 0;
    for (int fail_at = 1; fail_at <= 32; ++fail_at) {
        rot_canvas *c = (rot_canvas *)(uintptr_t)0x1;
        arm_alloc(fail_at);
        rot_status st = rot_canvas_open(&cfg, &c);
        bool triggered = fault.alloc_triggered;
        fault_reset();
        if (!triggered) {
            assert(st == ROT_OK && c != NULL);
            rot_canvas_close(c);
            break;
        }
        assert(st == ROT_ERR_NO_MEMORY);
        assert(c == (rot_canvas *)(uintptr_t)0x1);
        hits += 1;
    }
    assert(hits >= 2);
}

static void test_alloc_faults_paint(const char *root) {
    uint8_t *exp = malloc(TILE_BYTES);
    uint8_t *got = malloc(TILE_BYTES);
    uint8_t *view = malloc((size_t)TILE_BYTES * 2U);
    uint8_t q[512];
    assert(exp != NULL && got != NULL && view != NULL);
    memset(q, 180, sizeof q);
    rot_view_quality vq = {.row = q, .column = q};
    rot_frame fr = {512, 256, 512 * 4U, view, false};

    /* Three regimes: cold tiles (0), first spill (4), growth past 32 tiles + free-slot resize. */
    int32_t setups[3] = {0, 4, 32};
    for (size_t s = 0; s < 3; ++s) {
        int32_t base_n = setups[s];
        int hits = 0;
        for (int fail_at = 1; fail_at <= 64; ++fail_at) {
            rot_canvas *c = open_budget4(root);
            if (base_n > 0) {
                paint_tile_row(c, 0, base_n, 1, 100, false);
            }
            if (s == 2) {
                /* Make one tile dirty with noisy larger content so eviction hits spill_free_reserve. */
                paint_tile_row(c, 0, 1, 2, 150, true);
            }
            fill_two_tile_view(view, base_n, 5, exp);

            arm_alloc(fail_at);
            if (s == 1) {
                fault.reject_otmpfile_errno = EOPNOTSUPP;
            }
            rot_status st = rot_canvas_paint(c, &fr, base_n * ROT_CANVAS_TILE, 0, &vq);
            bool triggered = fault.alloc_triggered;
            fault_reset();

            if (!triggered) {
                assert(st == ROT_OK);
                rot_canvas_close(c);
                break;
            }
            assert(st == ROT_ERR_NO_MEMORY);
            hits += 1;

            /* All previously painted tiles remain intact. */
            for (int32_t tx = 0; tx < base_n; ++tx) {
                bool is_noisy = (s == 2 && tx == 0);
                verify_tile_exact(c, tx, is_noisy ? 2 : 1, is_noisy, exp, got);
            }
            /* Retrying after the fault clears succeeds and produces exact pixels. */
            assert(rot_canvas_paint(c, &fr, base_n * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
            verify_tile_exact(c, base_n, 5, false, exp, got);
            verify_tile_exact(c, base_n + 1, 5, false, exp, got);
            rot_canvas_close(c);
        }
        assert(hits > 0);
    }

    free(view);
    free(exp);
    free(got);
}

static void test_alloc_faults_blend(const char *root) {
    uint8_t *exp = malloc(TILE_BYTES);
    uint8_t *got = malloc(TILE_BYTES);
    uint8_t *view = malloc((size_t)300 * 100 * 4U);
    uint8_t q[300];
    assert(exp != NULL && got != NULL && view != NULL);
    memset(q, 200, sizeof q);
    memset(view, 140, (size_t)300 * 100 * 4U);
    rot_view_quality vq = {.row = q, .column = q};
    rot_frame bfr = {300, 100, 300 * 4U, view, false};

    int hits = 0;
    for (int fail_at = 1; fail_at <= 64; ++fail_at) {
        rot_canvas *c = open_budget4(root);
        paint_tile_row(c, 0, 4, 1, 100, false);
        arm_alloc(fail_at);
        rot_status st = rot_canvas_blend(c, &bfr, (double)(4 * ROT_CANVAS_TILE) + 0.25, 0.5, &vq);
        bool triggered = fault.alloc_triggered;
        fault_reset();
        if (!triggered) {
            assert(st == ROT_OK);
            rot_canvas_close(c);
            break;
        }
        assert(st == ROT_ERR_NO_MEMORY);
        hits += 1;
        for (int32_t tx = 0; tx < 4; ++tx) {
            verify_tile_exact(c, tx, 1, false, exp, got);
        }
        assert(rot_canvas_blend(c, &bfr, (double)(4 * ROT_CANVAS_TILE) + 0.25, 0.5, &vq) == ROT_OK);
        rot_canvas_close(c);
    }
    assert(hits > 0);
    free(view);
    free(exp);
    free(got);
}

static void test_alloc_faults_merge(const char *root) {
    uint8_t *exp = malloc(TILE_BYTES);
    uint8_t *got = malloc(TILE_BYTES);
    assert(exp != NULL && got != NULL);

    /* Two regimes: empty dst (cold allocs + first spill) and 32-tile dst (table/hash growth). */
    int32_t dst_counts[2] = {0, 32};
    for (size_t k = 0; k < 2; ++k) {
        int32_t dn = dst_counts[k];
        int hits = 0;
        for (int fail_at = 1; fail_at <= 64; ++fail_at) {
            rot_canvas *dst = open_budget4(root);
            rot_canvas *src = open_budget4(root);
            if (dn > 0) {
                paint_tile_row(dst, 0, dn, 1, 100, false);
            }
            paint_tile_row(src, 0, 6, 2, 200, false);
            arm_alloc(fail_at);
            rot_status st = rot_canvas_merge(dst, src, dn * ROT_CANVAS_TILE + 50, 0);
            bool triggered = fault.alloc_triggered;
            fault_reset();
            if (!triggered) {
                assert(st == ROT_OK);
                rot_canvas_close(src);
                rot_canvas_close(dst);
                break;
            }
            assert(st == ROT_ERR_NO_MEMORY);
            hits += 1;
            for (int32_t tx = 0; tx < dn; ++tx) {
                verify_tile_exact(dst, tx, 1, false, exp, got);
            }
            for (int32_t tx = 0; tx < 6; ++tx) {
                verify_tile_exact(src, tx, 2, false, exp, got);
            }
            assert(rot_canvas_merge(dst, src, dn * ROT_CANVAS_TILE + 50, 0) == ROT_OK);
            rot_canvas_close(src);
            rot_canvas_close(dst);
        }
        assert(hits > 0);
    }
    free(exp);
    free(got);
}

static void test_alloc_faults_distrust_read(const char *root) {
    uint8_t *exp = malloc(TILE_BYTES);
    uint8_t *got = malloc(TILE_BYTES);
    assert(exp != NULL && got != NULL);

    /* Distrust faults reload allocation; read/read_luma fault lazy read_scratch allocation. */
    int hits = 0;
    for (int op = 0; op < 3; ++op) {
        for (int fail_at = 1; fail_at <= 16; ++fail_at) {
            rot_canvas *c = open_budget4(root);
            paint_tile_row(c, 0, 6, 1, 100, false);
            if (op == 0) {
                arm_pread(1, IO_FAIL_ERRNO, EIO);
                assert(rot_canvas_distrust(c, (rot_box){0, 0, 256, 256}) == ROT_ERR_IO);
                fault_reset();
            }

            arm_alloc(fail_at);
            rot_status st = ROT_OK;
            if (op == 0) {
                st = rot_canvas_distrust(c, (rot_box){0, 0, 256, 256});
            } else if (op == 1) {
                st = rot_canvas_read(c, (rot_box){0, 0, 256, 256}, got, ROT_CANVAS_TILE * 4U);
            } else {
                uint8_t *lu = __real_malloc(ROT_CANVAS_TILE * ROT_CANVAS_TILE);
                st = rot_canvas_read_luma(c, (rot_box){0, 0, 256, 256}, lu, NULL, ROT_CANVAS_TILE);
                free(lu);
            }
            bool triggered = fault.alloc_triggered;
            fault_reset();
            if (!triggered) {
                assert(st == ROT_OK);
                rot_canvas_close(c);
                break;
            }
            assert(st == ROT_ERR_NO_MEMORY);
            hits += 1;
            for (int32_t tx = 0; tx < 6; ++tx) {
                verify_tile_exact(c, tx, 1, false, exp, got);
            }
            rot_canvas_close(c);
        }
    }
    assert(hits >= 3);
    free(exp);
    free(got);
}

static void prep_pwrite_op_state(rot_canvas *c, int op, uint8_t *got) {
    paint_tile_row(c, 0, 6, 1, 100, false);
    if (op == 1) {
        /* Make tile 0 dirty (same size) and move it to LRU tail so eviction reuses its own slot. */
        paint_tile_row(c, 0, 1, 2, 150, false);
        for (int32_t tx = 3; tx <= 5; ++tx) {
            rot_box bx = {tx * ROT_CANVAS_TILE, 0, (tx + 1) * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
            assert(rot_canvas_read(c, bx, got, ROT_CANVAS_TILE * 4U) == ROT_OK);
        }
    } else if (op == 6) {
        /* Grow tile 0 to noisy so its old slot enters free_slots, then dirty tile 2 (fits free slot) at tail. */
        paint_tile_row(c, 0, 1, 2, 150, true);
        for (int32_t tx = 3; tx <= 5; ++tx) {
            rot_box bx = {tx * ROT_CANVAS_TILE, 0, (tx + 1) * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
            assert(rot_canvas_read(c, bx, got, ROT_CANVAS_TILE * 4U) == ROT_OK);
        }
        rot_box b1 = {1 * ROT_CANVAS_TILE, 0, 2 * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
        assert(rot_canvas_read(c, b1, got, ROT_CANVAS_TILE * 4U) == ROT_OK);
        paint_tile_row(c, 2, 1, 3, 160, false);
        for (int32_t tx = 4; tx <= 5; ++tx) {
            rot_box bx = {tx * ROT_CANVAS_TILE, 0, (tx + 1) * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
            assert(rot_canvas_read(c, bx, got, ROT_CANVAS_TILE * 4U) == ROT_OK);
        }
        assert(rot_canvas_read(c, b1, got, ROT_CANVAS_TILE * 4U) == ROT_OK);
    }
}

static void run_pwrite_fault_op(const char *root, int op, io_fail_mode mode, int err) {
    uint8_t *exp = malloc(TILE_BYTES);
    uint8_t *got = malloc(TILE_BYTES);
    uint8_t *view = malloc((size_t)512 * 256 * 4U);
    uint8_t q[512];
    assert(exp != NULL && got != NULL && view != NULL);
    memset(q, 200, sizeof q);
    rot_view_quality vq = {.row = q, .column = q};
    fill_two_tile_view(view, 6, 7, exp);
    rot_frame fr = {512, 256, 512 * 4U, view, false};

    int hits = 0;
    for (int fail_at = 1; fail_at <= 32; ++fail_at) {
        rot_canvas *c = open_budget4(root);
        rot_canvas *src = NULL;
        prep_pwrite_op_state(c, op, got);
        if (op == 3) {
            src = open_budget4(root);
            paint_tile_row(src, 0, 6, 8, 220, false);
        }

        arm_pwrite(fail_at, mode, err);
        rot_status st = ROT_OK;
        if (op == 0 || op == 1 || op == 6) {
            st = rot_canvas_paint(c, &fr, 6 * ROT_CANVAS_TILE, 0, &vq);
        } else if (op == 2) {
            st = rot_canvas_blend(c, &fr, (double)(6 * ROT_CANVAS_TILE) + 0.3, 0.4, &vq);
        } else if (op == 3) {
            st = rot_canvas_merge(c, src, 6 * ROT_CANVAS_TILE + 37, 0);
        } else if (op == 4) {
            st = rot_canvas_distrust(c, (rot_box){0, 0, 512, 256});
        } else {
            st = rot_canvas_set_memory_budget(c, 0);
        }
        bool triggered = fault.pwrite_triggered;
        fault_reset();

        if (!triggered) {
            assert(st == ROT_OK);
            rot_canvas_close(src);
            rot_canvas_close(c);
            break;
        }
        assert(st == (err == ENOSPC ? ROT_ERR_NO_SPACE : ROT_ERR_IO));
        hits += 1;

        for (int32_t tx = 0; tx < 6; ++tx) {
            bool noisy = (op == 6 && tx == 0);
            uint8_t tag = (op == 1 && tx == 0) ? 2 : (op == 6 && tx == 0) ? 2 : (op == 6 && tx == 2) ? 3 : 1;
            verify_tile_exact(c, tx, tag, noisy, exp, got);
        }
        if (op == 0 || op == 1 || op == 6) {
            assert(rot_canvas_paint(c, &fr, 6 * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
            verify_tile_exact(c, 6, 7, false, exp, got);
            verify_tile_exact(c, 7, 7, false, exp, got);
        } else if (op == 2) {
            assert(rot_canvas_blend(c, &fr, (double)(6 * ROT_CANVAS_TILE) + 0.3, 0.4, &vq) == ROT_OK);
        } else if (op == 3) {
            assert(rot_canvas_merge(c, src, 6 * ROT_CANVAS_TILE + 37, 0) == ROT_OK);
        } else if (op == 4) {
            assert(rot_canvas_distrust(c, (rot_box){0, 0, 512, 256}) == ROT_OK);
        } else {
            assert(rot_canvas_set_memory_budget(c, 0) == ROT_OK);
        }
        rot_canvas_close(src);
        rot_canvas_close(c);
    }
    assert(hits > 0);
    free(view);
    free(exp);
    free(got);
}

static void test_pwrite_faults_all_ops(const char *root) {
    /* Modes: ENOSPC, EIO, short pwrite + ENOSPC, short pwrite + EIO, pwrite returning 0. */
    const io_fail_mode modes[5] = {
        IO_FAIL_ERRNO, IO_FAIL_ERRNO, IO_FAIL_SHORT_THEN_ERRNO, IO_FAIL_SHORT_THEN_ERRNO, IO_FAIL_ZERO,
    };
    const int errs[5] = {ENOSPC, EIO, ENOSPC, EIO, 0};
    for (int op = 0; op < 7; ++op) {
        for (size_t m = 0; m < 5; ++m) {
            run_pwrite_fault_op(root, op, modes[m], errs[m]);
        }
    }
}

static void run_pread_fault_op(const char *root, int op, io_fail_mode mode, int err) {
    uint8_t *exp = malloc(TILE_BYTES);
    uint8_t *got = malloc(TILE_BYTES);
    uint8_t *view = malloc((size_t)512 * 256 * 4U);
    uint8_t q[512];
    assert(exp != NULL && got != NULL && view != NULL);
    memset(q, 200, sizeof q);
    rot_view_quality vq = {.row = q, .column = q};

    int hits = 0;
    for (int fail_at = 1; fail_at <= 32; ++fail_at) {
        rot_canvas *c = open_budget4(root);
        rot_canvas *src = NULL;
        paint_tile_row(c, 0, 8, 1, 100, false);

        fill_two_tile_view(view, 0, 9, exp);
        rot_frame fr = {512, 256, 512 * 4U, view, false};
        if (op == 2) {
            src = open_budget4(root);
            paint_tile_row(src, 0, 6, 5, 220, false);
        }

        arm_pread(fail_at, mode, err);
        rot_status st = ROT_OK;
        if (op == 0) {
            st = rot_canvas_paint(c, &fr, 0, 0, &vq);
        } else if (op == 1) {
            st = rot_canvas_blend(c, &fr, 0.25, 0.25, &vq);
        } else if (op == 2) {
            st = rot_canvas_merge(c, src, 8 * ROT_CANVAS_TILE + 41, 0);
        } else if (op == 3) {
            st = rot_canvas_distrust(c, (rot_box){0, 0, 512, 256});
        } else if (op == 4) {
            st = rot_canvas_read(c, (rot_box){0, 0, 512, 256}, view, 512 * 4U);
        } else {
            uint8_t *lu = __real_malloc(512U * 256U);
            st = rot_canvas_read_luma(c, (rot_box){0, 0, 512, 256}, lu, NULL, 512);
            free(lu);
        }
        bool triggered = fault.pread_triggered;
        fault_reset();

        if (!triggered) {
            assert(st == ROT_OK);
            rot_canvas_close(src);
            rot_canvas_close(c);
            break;
        }
        assert(st == ROT_ERR_IO);
        hits += 1;

        for (int32_t tx = 0; tx < 8; ++tx) {
            verify_tile_exact(c, tx, 1, false, exp, got);
        }
        if (op == 0) {
            assert(rot_canvas_paint(c, &fr, 0, 0, &vq) == ROT_OK);
            verify_tile_exact(c, 0, 9, false, exp, got);
            verify_tile_exact(c, 1, 9, false, exp, got);
        } else if (op == 1) {
            assert(rot_canvas_blend(c, &fr, 0.25, 0.25, &vq) == ROT_OK);
        } else if (op == 2) {
            assert(rot_canvas_merge(c, src, 8 * ROT_CANVAS_TILE + 41, 0) == ROT_OK);
        } else if (op == 3) {
            assert(rot_canvas_distrust(c, (rot_box){0, 0, 512, 256}) == ROT_OK);
        }
        rot_canvas_close(src);
        rot_canvas_close(c);
    }
    assert(hits > 0);
    free(view);
    free(exp);
    free(got);
}

static void test_pread_faults_all_ops(const char *root) {
    const io_fail_mode modes[3] = {IO_FAIL_ERRNO, IO_FAIL_SHORT_THEN_ERRNO, IO_FAIL_ZERO};
    const int errs[3] = {EIO, EIO, 0};
    for (int op = 0; op < 6; ++op) {
        for (size_t m = 0; m < 3; ++m) {
            run_pread_fault_op(root, op, modes[m], errs[m]);
        }
    }
}

static void test_spill_folder_on_full_disk(const char *root) {
    char dir[512];
    assert(snprintf(dir, sizeof dir, "%s/absent/folder", root) > 0);
    rot_canvas *c = open_budget4(dir);
    paint_tile_row(c, 0, 4, 1, 100, false);
    fault_reset();
    fault.fail_mkdir_errno = ENOSPC;
    assert(rot_canvas_set_memory_budget(c, 0) == ROT_ERR_NO_SPACE);
    fault.fail_mkdir_errno = EACCES;
    assert(rot_canvas_set_memory_budget(c, 0) == ROT_ERR_IO);
    fault_reset();
    rot_canvas_close(c);
}

enum {
    SOAK_FROM = -300,
    SOAK_SIDE = 1100,
    SOAK_VIEW = 420,
    SOAK_STEPS = 400,
};

static uint32_t soak_random(uint32_t *state, uint32_t below) {
    *state ^= *state << 13;
    *state ^= *state >> 17;
    *state ^= *state << 5;
    return *state % below;
}

typedef struct soak_change {
    uint32_t kind;
    int32_t x;
    int32_t y;
    rot_frame view;
    rot_view_quality quality;
    rot_canvas *part;
} soak_change;

static rot_status soak_apply(rot_canvas *c, const soak_change *ch) {
    if (ch->kind == 0) {
        return rot_canvas_paint(c, &ch->view, ch->x, ch->y, &ch->quality);
    }
    if (ch->kind == 1) {
        return rot_canvas_blend(c, &ch->view, ch->x + 0.25, ch->y + 0.5, &ch->quality);
    }
    if (ch->kind == 2) {
        return rot_canvas_merge(c, ch->part, ch->x, ch->y);
    }
    rot_status st = rot_canvas_begin(c);
    if (st != ROT_OK) {
        return st;
    }
    st = rot_canvas_merge(c, ch->part, ch->x, ch->y);
    if (st == ROT_OK) {
        st = rot_canvas_paint(c, &ch->view, ch->y, ch->x, &ch->quality);
    }
    rot_canvas_end(c, st == ROT_OK);
    return st;
}

static void soak_arm(uint32_t *rng) {
    int nth = 1 + (int)soak_random(rng, 24);
    switch (soak_random(rng, 5)) {
    case 0:
        arm_pwrite(nth, IO_FAIL_ERRNO, ENOSPC);
        break;
    case 1:
        arm_pwrite(nth, IO_FAIL_SHORT_THEN_ERRNO, ENOSPC);
        break;
    case 2:
        arm_pread(nth, IO_FAIL_ERRNO, EIO);
        break;
    case 3:
        arm_alloc(nth);
        break;
    default:
        fault_reset();
        break;
    }
}

static void assert_same_canvas(rot_canvas *a, rot_canvas *b, uint8_t *pa, uint8_t *pb) {
    rot_box ba = {0};
    rot_box bb = {0};
    assert(rot_canvas_bounds(a, &ba) == rot_canvas_bounds(b, &bb));
    assert(memcmp(&ba, &bb, sizeof ba) == 0);
    const rot_box all = {SOAK_FROM, SOAK_FROM, SOAK_FROM + SOAK_SIDE, SOAK_FROM + SOAK_SIDE};
    const size_t pixels = (size_t)SOAK_SIDE * SOAK_SIDE;
    assert(rot_canvas_read(a, all, pa, SOAK_SIDE * 4U) == ROT_OK);
    assert(rot_canvas_read(b, all, pb, SOAK_SIDE * 4U) == ROT_OK);
    assert(memcmp(pa, pb, pixels * 4U) == 0);
    assert(rot_canvas_read_luma(a, all, pa, pa + pixels, SOAK_SIDE) == ROT_OK);
    assert(rot_canvas_read_luma(b, all, pb, pb + pixels, SOAK_SIDE) == ROT_OK);
    assert(memcmp(pa, pb, pixels * 2U) == 0);
}

/* A change that fails anywhere leaves nothing behind: the canvas equals one that never saw it. */
static void test_refused_changes_leave_no_trace(const char *root) {
    const size_t bytes = (size_t)SOAK_SIDE * SOAK_SIDE * 4U;
    uint8_t *pa = malloc(bytes);
    uint8_t *pb = malloc(bytes);
    uint8_t *pix = malloc((size_t)SOAK_VIEW * SOAK_VIEW * 4U);
    assert(pa != NULL && pb != NULL && pix != NULL);
    uint8_t row[SOAK_VIEW];
    uint8_t col[SOAK_VIEW];
    uint32_t rng = 838U;

    rot_canvas *c = open_budget4(root);
    rot_canvas *same = NULL;
    assert(rot_canvas_open(&(rot_canvas_config){.memory_bytes = 64U * TILE_BYTES, .spill_dir = root}, &same) == ROT_OK);
    size_t refused = 0;
    for (int step = 0; step < SOAK_STEPS; ++step) {
        uint32_t tint = soak_random(&rng, 200U);
        for (uint32_t i = 0; i < SOAK_VIEW * SOAK_VIEW; ++i) {
            uint32_t v =
                tint + (i % SOAK_VIEW >> 3) + (i / SOAK_VIEW >> 2) + (step % 5 == 0 ? soak_random(&rng, 50U) : 0U);
            memset(pix + i * 4U, (int)(v & 255U), 4U);
        }
        for (uint32_t i = 0; i < SOAK_VIEW; ++i) {
            uint32_t edge = i < SOAK_VIEW - i ? i : SOAK_VIEW - i;
            row[i] = (uint8_t)(edge * (1U + (uint32_t)step % 4U) / 4U);
            col[i] = (uint8_t)(1U + edge / 2U + tint / 8U);
        }
        soak_change ch = {
            .kind = soak_random(&rng, 4),
            .x = (int32_t)soak_random(&rng, 500U) - 200,
            .y = (int32_t)soak_random(&rng, 500U) - 200,
            .view = {SOAK_VIEW, SOAK_VIEW, SOAK_VIEW * 4U, pix, false},
            .quality = {.row = row, .column = col},
        };
        if (ch.kind >= 2) {
            ch.part = open_budget4(root);
            assert(rot_canvas_paint(ch.part, &ch.view, -30, 40, &ch.quality) == ROT_OK);
        }
        if (step % 60 == 59) {
            fault_reset();
            assert(rot_canvas_set_memory_budget(c, 0) == ROT_OK);
        } else if (step % 60 == 5) {
            assert(rot_canvas_set_memory_budget(c, 4U * TILE_BYTES) == ROT_OK);
        }
        soak_arm(&rng);
        rot_status st = soak_apply(c, &ch);
        fault_reset();
        if (st == ROT_OK) {
            assert(soak_apply(same, &ch) == ROT_OK);
        } else {
            refused += 1U;
        }
        if (st != ROT_OK || step % 8 == 0) {
            assert_same_canvas(c, same, pa, pb);
        }
        rot_canvas_close(ch.part);
    }
    assert(refused > SOAK_STEPS / 10 && refused < SOAK_STEPS / 2);
    rot_canvas_close(same);
    rot_canvas_close(c);
    free(pix);
    free(pb);
    free(pa);
}

static void test_rlimit_fsize(const char *root) {
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        signal(SIGXFSZ, SIG_IGN);
        struct rlimit orig;
        assert(getrlimit(RLIMIT_FSIZE, &orig) == 0);
        struct rlimit tight = {.rlim_cur = 300U * 1024U, .rlim_max = orig.rlim_max};
        assert(setrlimit(RLIMIT_FSIZE, &tight) == 0);

        rot_canvas *c = open_budget4(root);
        uint8_t *pix = malloc(TILE_BYTES);
        uint8_t *got = malloc(TILE_BYTES);
        uint8_t q[ROT_CANVAS_TILE];
        assert(pix != NULL && got != NULL);
        memset(q, 180, sizeof q);
        rot_view_quality vq = {.row = q, .column = q};
        rot_frame fr = {ROT_CANVAS_TILE, ROT_CANVAS_TILE, ROT_CANVAS_TILE * 4U, pix, false};

        /* High-entropy tiles (~263 KiB each) spill 1 tile, then fail with real EFBIG on the 2nd spill. */
        int32_t painted = 0;
        rot_status st = ROT_OK;
        for (int32_t tx = 0; tx < 12; ++tx) {
            fill_tile_gen(pix, tx, 11, true);
            st = rot_canvas_paint(c, &fr, tx * ROT_CANVAS_TILE, 0, &vq);
            if (st != ROT_OK) {
                break;
            }
            painted += 1;
        }
        assert(st == ROT_ERR_NO_SPACE);
        assert(painted >= 5 && painted < 12);

        /* Keep RLIMIT_FSIZE active: reading ALL painted tiles (spilled + dirty) must succeed with zero pwrites. */
        uint8_t *luma = malloc(ROT_CANVAS_TILE * ROT_CANVAS_TILE);
        uint8_t *qual = malloc(ROT_CANVAS_TILE * ROT_CANVAS_TILE);
        assert(luma != NULL && qual != NULL);
        fault_reset();
        for (int32_t tx = 0; tx < painted; ++tx) {
            verify_tile_exact(c, tx, 11, true, pix, got);
            rot_box bx = {tx * ROT_CANVAS_TILE, 0, (tx + 1) * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
            assert(rot_canvas_read_luma(c, bx, luma, qual, ROT_CANVAS_TILE) == ROT_OK);
            for (size_t i = 0; i < (size_t)ROT_CANVAS_TILE * ROT_CANVAS_TILE; ++i) {
                uint8_t exp_y = (uint8_t)((77U * pix[i * 4 + 0] + 150U * pix[i * 4 + 1] + 29U * pix[i * 4 + 2]) >> 8);
                assert(luma[i] == exp_y && qual[i] == 180U);
            }
        }
        assert(fault.pwrite_calls == 0);
        free(qual);
        free(luma);

        /* Lift limit and continue painting after recovery. */
        assert(setrlimit(RLIMIT_FSIZE, &orig) == 0);
        for (int32_t tx = painted; tx < 10; ++tx) {
            fill_tile_gen(pix, tx, 11, true);
            assert(rot_canvas_paint(c, &fr, tx * ROT_CANVAS_TILE, 0, &vq) == ROT_OK);
        }
        for (int32_t tx = 0; tx < 10; ++tx) {
            verify_tile_exact(c, tx, 11, true, pix, got);
        }

        free(got);
        free(pix);
        rot_canvas_close(c);
        _exit(0);
    }

    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void test_zero_pwrite_read_under_enospc(const char *root) {
    rot_canvas *c = open_budget4(root);
    paint_tile_row(c, 0, 8, 1, 120, false);

    uint8_t *exp = malloc(TILE_BYTES);
    uint8_t *got = malloc(TILE_BYTES);
    uint8_t *luma = malloc(ROT_CANVAS_TILE * ROT_CANVAS_TILE);
    uint8_t *qual = malloc(ROT_CANVAS_TILE * ROT_CANVAS_TILE);
    assert(exp != NULL && got != NULL && luma != NULL && qual != NULL);

    /* Arm pwrite to fail on the very first call; reads of spilled + resident tiles must never pwrite. */
    arm_pwrite(1, IO_FAIL_ERRNO, ENOSPC);
    for (int32_t tx = 0; tx < 8; ++tx) {
        verify_tile_exact(c, tx, 1, false, exp, got);
        rot_box bx = {tx * ROT_CANVAS_TILE, 0, (tx + 1) * ROT_CANVAS_TILE, ROT_CANVAS_TILE};
        assert(rot_canvas_read_luma(c, bx, luma, qual, ROT_CANVAS_TILE) == ROT_OK);
        assert(qual[0] == 120U);
    }
    assert(fault.pwrite_calls == 0 && !fault.pwrite_triggered);
    fault_reset();

    free(qual);
    free(luma);
    free(got);
    free(exp);
    rot_canvas_close(c);
}

/* Reading a page wider than one tile in narrow bands fetches each tile once, whatever was resident before. */
static void test_band_reads_fetch_once(const char *root) {
    enum { TILES = 12, ACROSS = 3, BAND = 50 };
    rot_canvas *c = open_budget4(root);
    paint_tile_row(c, 0, TILES, 1, 120, true);
    size_t stride = (size_t)ACROSS * ROT_CANVAS_TILE * 4U;
    uint8_t *exp = malloc(TILE_BYTES);
    uint8_t *got = malloc(stride * BAND);
    assert(exp != NULL && got != NULL);

    for (int failing = 1; failing >= 0; --failing) {
        fault_reset();
        if (failing == 1) {
            arm_pwrite(1, IO_FAIL_ERRNO, ENOSPC);
        }
        assert(rot_canvas_write_resident(c) == (failing == 1 ? ROT_ERR_NO_SPACE : ROT_OK));
        fault_reset();
        for (int32_t tx = 0; tx < TILES; tx += ACROSS) {
            for (int32_t y = 0; y < ROT_CANVAS_TILE; y += BAND) {
                int32_t end = y + BAND < ROT_CANVAS_TILE ? y + BAND : ROT_CANVAS_TILE;
                rot_box box = {tx * ROT_CANVAS_TILE, y, (tx + ACROSS) * ROT_CANVAS_TILE, end};
                assert(rot_canvas_read(c, box, got, stride) == ROT_OK);
                for (int32_t k = 0; k < ACROSS; ++k) {
                    fill_tile_gen(exp, tx + k, 1, true);
                    for (int32_t r = 0; r < end - y; ++r) {
                        assert(memcmp(got + (size_t)r * stride + (size_t)k * ROT_CANVAS_TILE * 4U,
                                      exp + (size_t)(y + r) * ROT_CANVAS_TILE * 4U, ROT_CANVAS_TILE * 4U) == 0);
                    }
                }
            }
        }
        assert(fault.pwrite_calls == 0);
        assert(failing == 1 || fault.pread_calls <= TILES);
    }
    free(got);
    free(exp);
    rot_canvas_close(c);
}

static void test_corrupt_lz4_payload(const char *root) {
    rot_canvas *c = open_budget4(root);
    paint_tile_row(c, 0, 6, 1, 100, false);

    uint8_t *exp = malloc(TILE_BYTES);
    uint8_t *got = malloc(TILE_BYTES);
    uint8_t *luma = malloc(ROT_CANVAS_TILE * ROT_CANVAS_TILE);
    assert(exp != NULL && got != NULL && luma != NULL);
    rot_box b0 = {0, 0, ROT_CANVAS_TILE, ROT_CANVAS_TILE};

    /* Corrupt LZ4 payload on read-bypass path (read + read_luma). */
    fault_reset();
    fault.pread_corrupt = true;
    assert(rot_canvas_read(c, b0, got, ROT_CANVAS_TILE * 4U) == ROT_ERR_IO);
    assert(fault.pread_triggered);
    fault.pread_triggered = false;
    assert(rot_canvas_read_luma(c, b0, luma, NULL, ROT_CANVAS_TILE) == ROT_ERR_IO);
    assert(fault.pread_triggered);

    /* Corrupt LZ4 payload on residency load path (distrust). */
    fault.pread_triggered = false;
    assert(rot_canvas_distrust(c, b0) == ROT_ERR_IO);
    assert(fault.pread_triggered);
    fault_reset();

    /* After corruption clears, all 6 tiles read back exact without stale read_scratch. */
    for (int32_t tx = 0; tx < 6; ++tx) {
        verify_tile_exact(c, tx, 1, false, exp, got);
    }

    free(luma);
    free(got);
    free(exp);
    rot_canvas_close(c);
}

static void test_append_ftruncate_rollback(const char *root) {
    rot_canvas *c = open_budget4(root);
    paint_tile_row(c, 0, 5, 1, 100, true);
    uint64_t spill_before = rot_canvas_statistics(c).spilled_bytes;
    assert(spill_before > 0);

    uint8_t *pix = malloc(TILE_BYTES);
    uint8_t q[ROT_CANVAS_TILE];
    assert(pix != NULL);
    memset(q, 100, sizeof q);
    rot_view_quality vq = {.row = q, .column = q};
    fill_tile_gen(pix, 5, 1, true);
    rot_frame fr = {ROT_CANVAS_TILE, ROT_CANVAS_TILE, ROT_CANVAS_TILE * 4U, pix, false};

    arm_pwrite(1, IO_FAIL_SHORT_THEN_ERRNO, ENOSPC);
    assert(rot_canvas_paint(c, &fr, 5 * ROT_CANVAS_TILE, 0, &vq) == ROT_ERR_NO_SPACE);
    int fd = fault.last_pwrite_fd;
    assert(fault.pwrite_triggered && fd >= 0);
    fault_reset();

    struct stat st;
    assert(fstat(fd, &st) == 0);
    assert((uint64_t)st.st_size == spill_before);
    assert(rot_canvas_statistics(c).spilled_bytes == spill_before);

    free(pix);
    rot_canvas_close(c);
}

int main(void) {
    char root[512];
    make_test_root(root, sizeof root);

    test_mkostemp_fallback(root);
    test_short_io_and_eintr(root);
    test_alloc_faults_open(root);
    test_alloc_faults_paint(root);
    test_alloc_faults_blend(root);
    test_alloc_faults_merge(root);
    test_alloc_faults_distrust_read(root);
    test_pwrite_faults_all_ops(root);
    test_pread_faults_all_ops(root);
    test_spill_folder_on_full_disk(root);
    test_refused_changes_leave_no_trace(root);
    test_rlimit_fsize(root);
    test_zero_pwrite_read_under_enospc(root);
    test_band_reads_fetch_once(root);
    test_corrupt_lz4_payload(root);
    test_append_ftruncate_rollback(root);

    rmdir(root);
    printf("test_canvas_fault: all fault-injection tests passed\n");
    return 0;
}
