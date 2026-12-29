#define _GNU_SOURCE
#if !defined(__LP64__) && !defined(_FILE_OFFSET_BITS)
#define _FILE_OFFSET_BITS 64
#endif

#include "engine/canvas.h"

#include "engine/crew.h"
#include "engine/plane.h"

#include <assert.h>
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <lz4.h>
#include <sys/stat.h>
#include <unistd.h>

static_assert(sizeof(off_t) >= 8, "64-bit off_t required");
static_assert(FLT_RADIX == 2 && FLT_MANT_DIG == 24, "IEEE-754 binary32 float required");

enum {
    TILE_PIXELS = ROT_CANVAS_TILE * ROT_CANVAS_TILE,
    TILE_BYTES = TILE_PIXELS * 4,
    TILE_ALLOC_BYTES = TILE_BYTES + ROT_CANVAS_TILE,
    DEFAULT_MEMORY_BYTES = 24 * 1024 * 1024,
    MIN_RESIDENT_TILES = 4,
    CLEAN_VICTIM_SCAN_LIMIT = 16,
    INITIAL_HASH_CAP = 64,
    INITIAL_TILE_CAP = 32,
    FREE_SLOT_SPLIT_MIN = 4096,
    SPILL_BATCH = 16, /* tiles that are compressed together */
};

#define TILE_NONE UINT32_MAX
/* Inside a ROT_AVX2_CLONES function only inlined code is compiled for AVX2. */
#define ROT_CANVAS_INLINE static inline __attribute__((always_inline))

#ifndef ROT_HAVE_X86_AVX2
#if defined(__x86_64__) && defined(__GLIBC__) && defined(__has_attribute)
#if __has_attribute(target_clones)
#define ROT_HAVE_X86_AVX2 1
#else
#define ROT_HAVE_X86_AVX2 0
#endif
#elif defined(__x86_64__) && defined(__GLIBC__) && defined(__GNUC__) && !defined(__clang__)
#define ROT_HAVE_X86_AVX2 1
#else
#define ROT_HAVE_X86_AVX2 0
#endif
#endif

#if ROT_HAVE_X86_AVX2
#define ROT_AVX2_CLONES __attribute__((target_clones("avx2", "default")))
#else
#define ROT_AVX2_CLONES
#endif

typedef struct spill_slot {
    uint64_t offset;
    uint64_t cap;
} spill_slot;

typedef struct canvas_tile {
    int32_t tx;
    int32_t ty;
    uint8_t *pixels;
    uint8_t *row_min;
    uint64_t spill_offset;
    uint32_t spill_len;
    uint32_t spill_cap;
    uint32_t lru_prev;
    uint32_t lru_next;
    uint8_t tile_min_q;
    uint8_t tile_max_q;
    uint32_t op; /* the last one that was done with this tile */
    bool dirty;
    bool has_spill;
    bool row_min_valid;
    bool kept;
} canvas_tile;

/* What a changed tile was before, still in the spill file. */
typedef struct kept_tile {
    uint64_t spill_offset;
    uint32_t spill_len;
    uint32_t spill_cap;
    uint32_t idx;
    uint8_t tile_min_q;
    uint8_t tile_max_q;
} kept_tile;

struct rot_canvas {
    size_t max_resident;
    size_t resident_count;
    char *spill_dir;
    int spill_fd;
    uint64_t spill_file_size;

    canvas_tile *tiles;
    size_t tile_count;
    size_t tile_cap;

    uint32_t *hash_buckets;
    size_t hash_cap;

    uint32_t lru_head;
    uint32_t lru_tail;

    spill_slot *free_slots;
    size_t free_count;
    size_t free_cap;

    uint8_t *compress_buf;
    size_t compress_cap;

    uint8_t *read_scratch;
    int32_t read_scratch_tx;
    int32_t read_scratch_ty;
    bool read_scratch_valid;

    bool has_bounds;
    rot_box bounds;

    /* While changes can be taken back: the tiles that had a copy on disk, and what else there was before. */
    bool changing;
    kept_tile *kept;
    size_t kept_count;
    size_t kept_cap;
    size_t kept_tiles;
    bool kept_has_bounds;
    rot_box kept_bounds;
    uint32_t op;
    size_t evictions;
};

static inline int32_t floor_div_tile(int64_t p) {
    if (p >= 0) {
        return (int32_t)(p / ROT_CANVAS_TILE);
    }
    return (int32_t)(-(((-p - 1) / ROT_CANVAS_TILE) + 1));
}

static inline int64_t max_i64(int64_t a, int64_t b) {
    return a > b ? a : b;
}

static inline int64_t min_i64(int64_t a, int64_t b) {
    return a < b ? a : b;
}

static inline bool fits_i32(int64_t v) {
    return v >= INT32_MIN && v <= INT32_MAX;
}

static inline uint64_t hash_tile_key(int32_t tx, int32_t ty) {
    uint64_t k = ((uint64_t)(uint32_t)tx << 32) | (uint64_t)(uint32_t)ty;
    k ^= k >> 33;
    k *= UINT64_C(0xff51afd7ed558ccd);
    k ^= k >> 33;
    k *= UINT64_C(0xc4ceb9fe1a85ec53);
    k ^= k >> 33;
    return k;
}

static void bounds_include(rot_canvas *c, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    if (x0 >= x1 || y0 >= y1) {
        return;
    }
    if (!c->has_bounds) {
        c->bounds = (rot_box){
            .x0 = x0,
            .y0 = y0,
            .x1 = x1,
            .y1 = y1,
        };
        c->has_bounds = true;
        return;
    }
    if (x0 < c->bounds.x0) {
        c->bounds.x0 = x0;
    }
    if (y0 < c->bounds.y0) {
        c->bounds.y0 = y0;
    }
    if (x1 > c->bounds.x1) {
        c->bounds.x1 = x1;
    }
    if (y1 > c->bounds.y1) {
        c->bounds.y1 = y1;
    }
}

static char *dup_string(const char *s) {
    size_t len = strlen(s) + 1U;
    char *copy = malloc(len);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, s, len);
    return copy;
}

static rot_status spill_errno_status(int err) {
    return (err == ENOSPC || err == EDQUOT || err == EFBIG) ? ROT_ERR_NO_SPACE : ROT_ERR_IO;
}

static rot_status ensure_dir_exists(const char *path) {
    struct stat st;
    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? ROT_OK : ROT_ERR_IO;
    }
    if (mkdir(path, 0700) != 0 && errno != EEXIST) {
        return spill_errno_status(errno);
    }
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return ROT_ERR_IO;
    }
    return ROT_OK;
}

static rot_status mkdir_parents(const char *path) {
    size_t len = strlen(path);
    if (len == 0) {
        return ROT_ERR_IO;
    }
    char *buf = malloc(len + 1U);
    if (buf == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    memcpy(buf, path, len + 1U);

    for (size_t i = 1; i < len; ++i) {
        if (buf[i] != '/') {
            continue;
        }
        buf[i] = '\0';
        rot_status st = ensure_dir_exists(buf);
        if (st != ROT_OK) {
            free(buf);
            return st;
        }
        buf[i] = '/';
    }

    rot_status st = ensure_dir_exists(buf);
    free(buf);
    return st;
}

static rot_status resolve_spill_dir(const rot_canvas *c, char **out) {
    if (c->spill_dir != NULL) {
        char *copy = dup_string(c->spill_dir);
        if (copy == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        *out = copy;
        return ROT_OK;
    }

    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *suffix = "/rotulus";
    const char *base = (xdg != NULL && xdg[0] == '/') ? xdg : NULL;
    if (base == NULL) {
        base = getenv("HOME");
        suffix = "/.cache/rotulus";
    }
    if (base == NULL || base[0] == '\0') {
        return ROT_ERR_IO;
    }

    size_t blen = strlen(base);
    size_t slen = strlen(suffix);
    if (blen > SIZE_MAX - slen - 1U) {
        return ROT_ERR_OVERFLOW;
    }
    char *path = malloc(blen + slen + 1U);
    if (path == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    memcpy(path, base, blen);
    memcpy(path + blen, suffix, slen + 1U);
    *out = path;
    return ROT_OK;
}

static rot_status spill_open_file(rot_canvas *c) {
    if (c->spill_fd >= 0) {
        return ROT_OK;
    }
    char *dir = NULL;
    rot_status st = resolve_spill_dir(c, &dir);
    if (st != ROT_OK) {
        return st;
    }
    st = mkdir_parents(dir);
    if (st != ROT_OK) {
        free(dir);
        return st;
    }

    int fd = -1;
#ifdef O_TMPFILE
    fd = open(dir, O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0 && errno != EOPNOTSUPP && errno != EISDIR && errno != EINVAL && errno != ENOSYS && errno != EPERM) {
        st = spill_errno_status(errno);
        free(dir);
        return st;
    }
#endif
    if (fd < 0) {
        const char *tmpl_suffix = "/rotulus-canvas-XXXXXX";
        size_t dlen = strlen(dir);
        size_t tlen = strlen(tmpl_suffix);
        if (dlen > SIZE_MAX - tlen - 1U) {
            free(dir);
            return ROT_ERR_OVERFLOW;
        }
        char *tmpl = malloc(dlen + tlen + 1U);
        if (tmpl == NULL) {
            free(dir);
            return ROT_ERR_NO_MEMORY;
        }
        memcpy(tmpl, dir, dlen);
        memcpy(tmpl + dlen, tmpl_suffix, tlen + 1U);
        fd = mkostemp(tmpl, O_CLOEXEC);
        if (fd < 0) {
            st = spill_errno_status(errno);
            free(tmpl);
            free(dir);
            return st;
        }
        if (unlink(tmpl) != 0) {
            close(fd);
            free(tmpl);
            free(dir);
            return ROT_ERR_IO;
        }
        free(tmpl);
    }

    free(dir);
    c->spill_fd = fd;
    return ROT_OK;
}

static void ftruncate_retry(int fd, uint64_t size) {
    if (fd < 0 || size > (uint64_t)INT64_MAX) {
        return;
    }
    int rc;
    do {
        rc = ftruncate(fd, (off_t)size);
    } while (rc < 0 && errno == EINTR);
}

static rot_status pwrite_all(int fd, const uint8_t *buf, size_t len, uint64_t offset) {
    if (offset > (uint64_t)INT64_MAX || (uint64_t)len > (uint64_t)INT64_MAX - offset) {
        return ROT_ERR_OVERFLOW;
    }
    size_t written = 0;
    while (written < len) {
        ssize_t n = pwrite(fd, buf + written, len - written, (off_t)(offset + written));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return spill_errno_status(errno);
        }
        if (n == 0) {
            return ROT_ERR_IO;
        }
        written += (size_t)n;
    }
    return ROT_OK;
}

static rot_status pread_all(int fd, uint8_t *buf, size_t len, uint64_t offset) {
    if (offset > (uint64_t)INT64_MAX || (uint64_t)len > (uint64_t)INT64_MAX - offset) {
        return ROT_ERR_OVERFLOW;
    }
    size_t got = 0;
    while (got < len) {
        ssize_t n = pread(fd, buf + got, len - got, (off_t)(offset + got));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return ROT_ERR_IO;
        }
        if (n == 0) {
            return ROT_ERR_IO;
        }
        got += (size_t)n;
    }
    return ROT_OK;
}

static rot_status ensure_compress_buf(rot_canvas *c) {
    if (c->compress_buf != NULL) {
        return ROT_OK;
    }
    int bound = LZ4_compressBound(TILE_BYTES);
    if (bound <= 0) {
        return ROT_ERR_OVERFLOW;
    }
    uint8_t *buf = malloc((size_t)bound);
    if (buf == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    c->compress_buf = buf;
    c->compress_cap = (size_t)bound;
    return ROT_OK;
}

static rot_status ensure_read_scratch(rot_canvas *c) {
    if (c->read_scratch != NULL) {
        return ROT_OK;
    }
    uint8_t *buf = malloc(TILE_BYTES);
    if (buf == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    c->read_scratch = buf;
    c->read_scratch_valid = false;
    return ROT_OK;
}

static inline void read_scratch_invalidate_tile(rot_canvas *c, int32_t tx, int32_t ty) {
    if (c->read_scratch_valid && c->read_scratch_tx == tx && c->read_scratch_ty == ty) {
        c->read_scratch_valid = false;
    }
}

/* Makes room for one more free slot, besides those that taking back or keeping the changes frees. */
static rot_status spill_free_reserve(rot_canvas *c) {
    size_t needed = c->free_count + 1U;
    if (c->changing) {
        needed += c->kept_count + (c->tile_count - c->kept_tiles) + 1U;
    }
    if (needed <= c->free_cap) {
        return ROT_OK;
    }
    size_t cap = c->free_cap == 0 ? 16U : c->free_cap;
    while (cap < needed) {
        if (cap > SIZE_MAX / 2U) {
            return ROT_ERR_OVERFLOW;
        }
        cap *= 2U;
    }
    if (cap > SIZE_MAX / sizeof *c->free_slots) {
        return ROT_ERR_OVERFLOW;
    }
    spill_slot *next = realloc(c->free_slots, cap * sizeof *next);
    if (next == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    c->free_slots = next;
    c->free_cap = cap;
    return ROT_OK;
}

static size_t spill_free_find(const rot_canvas *c, uint32_t needed) {
    size_t best = SIZE_MAX;
    uint64_t best_cap = UINT64_MAX;
    for (size_t i = 0; i < c->free_count; ++i) {
        uint64_t cap = c->free_slots[i].cap;
        if (cap >= (uint64_t)needed && cap < best_cap) {
            best = i;
            best_cap = cap;
            if (best_cap == (uint64_t)needed) {
                break;
            }
        }
    }
    return best;
}

static void spill_free_remove(rot_canvas *c, size_t idx) {
    size_t tail = c->free_count - 1U - idx;
    if (tail > 0) {
        memmove(c->free_slots + idx, c->free_slots + idx + 1U, tail * sizeof *c->free_slots);
    }
    c->free_count -= 1U;
}

static void spill_free_trim_tail(rot_canvas *c) {
    bool trimmed = false;
    while (c->free_count > 0) {
        spill_slot *last = &c->free_slots[c->free_count - 1U];
        if (last->offset + last->cap != c->spill_file_size) {
            break;
        }
        c->spill_file_size = last->offset;
        c->free_count -= 1U;
        trimmed = true;
    }
    if (trimmed) {
        ftruncate_retry(c->spill_fd, c->spill_file_size);
    }
}

static void spill_free_insert(rot_canvas *c, uint64_t offset, uint64_t cap) {
    size_t lo = 0;
    size_t hi = c->free_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2U;
        if (c->free_slots[mid].offset < offset) {
            lo = mid + 1U;
        } else {
            hi = mid;
        }
    }

    bool merged_prev = lo > 0 && c->free_slots[lo - 1U].offset + c->free_slots[lo - 1U].cap == offset;
    bool merged_next = lo < c->free_count && offset + cap == c->free_slots[lo].offset;

    if (merged_prev && merged_next) {
        c->free_slots[lo - 1U].cap += cap + c->free_slots[lo].cap;
        spill_free_remove(c, lo);
    } else if (merged_prev) {
        c->free_slots[lo - 1U].cap += cap;
    } else if (merged_next) {
        c->free_slots[lo].offset = offset;
        c->free_slots[lo].cap += cap;
    } else {
        assert(c->free_count < c->free_cap);
        size_t tail = c->free_count - lo;
        if (tail > 0) {
            memmove(c->free_slots + lo + 1U, c->free_slots + lo, tail * sizeof *c->free_slots);
        }
        c->free_slots[lo] = (spill_slot){
            .offset = offset,
            .cap = cap,
        };
        c->free_count += 1U;
    }
    spill_free_trim_tail(c);
}

static void lru_unlink(rot_canvas *c, uint32_t idx) {
    canvas_tile *t = &c->tiles[idx];
    if (t->lru_prev != TILE_NONE) {
        c->tiles[t->lru_prev].lru_next = t->lru_next;
    } else {
        c->lru_head = t->lru_next;
    }
    if (t->lru_next != TILE_NONE) {
        c->tiles[t->lru_next].lru_prev = t->lru_prev;
    } else {
        c->lru_tail = t->lru_prev;
    }
    t->lru_prev = TILE_NONE;
    t->lru_next = TILE_NONE;
}

static void lru_push_front(rot_canvas *c, uint32_t idx) {
    canvas_tile *t = &c->tiles[idx];
    t->lru_prev = TILE_NONE;
    t->lru_next = c->lru_head;
    if (c->lru_head != TILE_NONE) {
        c->tiles[c->lru_head].lru_prev = idx;
    } else {
        c->lru_tail = idx;
    }
    c->lru_head = idx;
}

static void lru_touch(rot_canvas *c, uint32_t idx) {
    if (c->lru_head == idx) {
        return;
    }
    lru_unlink(c, idx);
    lru_push_front(c, idx);
}

static uint32_t find_clean_victim(const rot_canvas *c) {
    uint32_t idx = c->lru_tail;
    for (size_t scanned = 0; idx != TILE_NONE && scanned < CLEAN_VICTIM_SCAN_LIMIT; ++scanned) {
        const canvas_tile *t = &c->tiles[idx];
        if (!t->dirty && t->has_spill) {
            return idx;
        }
        idx = t->lru_prev;
    }
    return TILE_NONE;
}

/* The size of a tile compressed into out, which holds the most that a tile can take, or 0. */
static uint32_t tile_compress(const canvas_tile *t, uint8_t *out) {
    int size = LZ4_compress_default((const char *)t->pixels, (char *)out, TILE_BYTES, LZ4_compressBound(TILE_BYTES));
    return size > 0 ? (uint32_t)size : 0U;
}

/* Writes what a tile was compressed to, after which the tile is no longer dirty. */
static rot_status tile_spill_store(rot_canvas *c, canvas_tile *t, const uint8_t *compressed, uint32_t needed) {
    if (needed == 0U) {
        return ROT_ERR_IO;
    }
    rot_status st = spill_open_file(c);
    if (st != ROT_OK) {
        return st;
    }

    if (t->has_spill && needed <= t->spill_cap) {
        st = pwrite_all(c->spill_fd, compressed, needed, t->spill_offset);
        if (st != ROT_OK) {
            return st;
        }
        t->spill_len = needed;
        t->dirty = false;
        read_scratch_invalidate_tile(c, t->tx, t->ty);
        return ROT_OK;
    }

    /* Reserve room for the replaced slot before writing so committing cannot fail. */
    if (t->has_spill) {
        st = spill_free_reserve(c);
        if (st != ROT_OK) {
            return st;
        }
    }

    size_t best = spill_free_find(c, needed);
    uint64_t new_off = best != SIZE_MAX ? c->free_slots[best].offset : c->spill_file_size;
    uint64_t slot_cap = best != SIZE_MAX ? c->free_slots[best].cap : (uint64_t)needed;
    bool split = best != SIZE_MAX && (slot_cap - (uint64_t)needed >= (uint64_t)FREE_SLOT_SPLIT_MIN);
    uint32_t new_cap = split ? needed : (uint32_t)slot_cap;

    st = pwrite_all(c->spill_fd, compressed, needed, new_off);
    if (st != ROT_OK) {
        if (best == SIZE_MAX) {
            ftruncate_retry(c->spill_fd, c->spill_file_size);
        }
        return st;
    }

    if (best != SIZE_MAX) {
        if (split) {
            c->free_slots[best].offset += needed;
            c->free_slots[best].cap -= needed;
        } else {
            spill_free_remove(c, best);
        }
    } else {
        c->spill_file_size = new_off + (uint64_t)new_cap;
    }

    uint64_t old_off = t->spill_offset;
    uint32_t old_cap = t->spill_cap;
    bool had_spill = t->has_spill;

    t->spill_offset = new_off;
    t->spill_len = needed;
    t->spill_cap = new_cap;
    t->has_spill = true;
    t->dirty = false;
    read_scratch_invalidate_tile(c, t->tx, t->ty);

    if (had_spill) {
        spill_free_insert(c, old_off, (uint64_t)old_cap);
    }
    return ROT_OK;
}

static rot_status tile_spill_write(rot_canvas *c, canvas_tile *t) {
    if (!t->dirty && t->has_spill) {
        return ROT_OK;
    }
    rot_status st = ensure_compress_buf(c);
    return st == ROT_OK ? tile_spill_store(c, t, c->compress_buf, tile_compress(t, c->compress_buf)) : st;
}

typedef struct spill_job {
    rot_canvas *canvas;
    uint8_t *room;
    size_t each;
    uint32_t count;
    uint32_t tiles[SPILL_BATCH];
    uint32_t sizes[SPILL_BATCH];
} spill_job;

static void compress_part(void *context, uint32_t part) {
    spill_job *job = context;
    job->sizes[part] = tile_compress(&job->canvas->tiles[job->tiles[part]], job->room + part * job->each);
}

/* Writes the tiles that count new ones are about to push out of memory, so that several are compressed at a time. */
static rot_status write_next_victims(rot_canvas *c, size_t count) {
    size_t room = c->max_resident > c->resident_count ? c->max_resident - c->resident_count : 0U;
    size_t wanted = count > room ? count - room : 0U;
    spill_job job = {.canvas = c, .each = (size_t)LZ4_compressBound(TILE_BYTES)};
    uint32_t idx = c->lru_tail;
    for (size_t i = 0U; i < wanted && i < SPILL_BATCH && idx != TILE_NONE; ++i, idx = c->tiles[idx].lru_prev) {
        if (c->tiles[idx].dirty) {
            job.tiles[job.count++] = idx;
        }
    }
    if (job.count < 2U) {
        return ROT_OK;
    }
    job.room = malloc(job.count * job.each);
    if (job.room == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    rot_crew_run(job.count, compress_part, &job);
    rot_status st = ROT_OK;
    for (uint32_t i = 0U; i < job.count && st == ROT_OK; ++i) {
        st = tile_spill_store(c, &c->tiles[job.tiles[i]], job.room + i * job.each, job.sizes[i]);
    }
    free(job.room);
    return st;
}

static rot_status evict_excess_tiles(rot_canvas *c, size_t target_max) {
    while (c->resident_count > target_max) {
        uint32_t victim_idx = find_clean_victim(c);
        if (victim_idx == TILE_NONE) {
            victim_idx = c->lru_tail;
        }
        assert(victim_idx != TILE_NONE);
        canvas_tile *victim = &c->tiles[victim_idx];
        rot_status st = tile_spill_write(c, victim);
        if (st != ROT_OK) {
            return st;
        }
        read_scratch_invalidate_tile(c, victim->tx, victim->ty);
        lru_unlink(c, victim_idx);
        c->resident_count -= 1U;
        c->evictions += 1U;
        free(victim->pixels);
        victim->pixels = NULL;
        victim->row_min = NULL;
    }
    return ROT_OK;
}

static rot_status acquire_pixel_buffer(rot_canvas *c, uint8_t **out_buf, uint8_t **out_row_min) {
    if (c->resident_count < c->max_resident || (c->max_resident == 0 && c->resident_count == 0)) {
        uint8_t *buf = malloc(TILE_ALLOC_BYTES);
        if (buf == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        *out_buf = buf;
        *out_row_min = buf + TILE_BYTES;
        return ROT_OK;
    }
    uint32_t victim_idx = find_clean_victim(c);
    if (victim_idx == TILE_NONE) {
        victim_idx = c->lru_tail;
    }
    assert(victim_idx != TILE_NONE);
    canvas_tile *victim = &c->tiles[victim_idx];
    rot_status st = tile_spill_write(c, victim);
    if (st != ROT_OK) {
        return st;
    }
    read_scratch_invalidate_tile(c, victim->tx, victim->ty);
    lru_unlink(c, victim_idx);
    c->resident_count -= 1U;
    c->evictions += 1U;
    uint8_t *buf = victim->pixels;
    uint8_t *rmq = victim->row_min;
    victim->pixels = NULL;
    victim->row_min = NULL;
    *out_buf = buf;
    *out_row_min = rmq;
    return ROT_OK;
}

static uint32_t tile_lookup(const rot_canvas *c, int32_t tx, int32_t ty) {
    if (c->hash_cap == 0) {
        return TILE_NONE;
    }
    size_t mask = c->hash_cap - 1U;
    size_t pos = (size_t)(hash_tile_key(tx, ty) & mask);
    for (;;) {
        uint32_t entry = c->hash_buckets[pos];
        if (entry == 0) {
            return TILE_NONE;
        }
        uint32_t idx = entry - 1U;
        if (c->tiles[idx].tx == tx && c->tiles[idx].ty == ty) {
            return idx;
        }
        pos = (pos + 1U) & mask;
    }
}

static rot_status tile_hash_reserve(rot_canvas *c, size_t next_count) {
    if (c->hash_cap != 0 && next_count * 2U <= c->hash_cap) {
        return ROT_OK;
    }
    size_t new_cap = c->hash_cap == 0 ? INITIAL_HASH_CAP : c->hash_cap;
    while (next_count * 2U > new_cap) {
        if (new_cap > SIZE_MAX / 2U) {
            return ROT_ERR_OVERFLOW;
        }
        new_cap *= 2U;
    }
    if (new_cap > SIZE_MAX / sizeof *c->hash_buckets) {
        return ROT_ERR_OVERFLOW;
    }
    uint32_t *buckets = calloc(new_cap, sizeof *buckets);
    if (buckets == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    size_t mask = new_cap - 1U;
    for (size_t i = 0; i < c->tile_count; ++i) {
        size_t pos = (size_t)(hash_tile_key(c->tiles[i].tx, c->tiles[i].ty) & mask);
        while (buckets[pos] != 0) {
            pos = (pos + 1U) & mask;
        }
        buckets[pos] = (uint32_t)(i + 1U);
    }
    free(c->hash_buckets);
    c->hash_buckets = buckets;
    c->hash_cap = new_cap;
    return ROT_OK;
}

static rot_status tile_array_reserve(rot_canvas *c, size_t next_count) {
    if (next_count <= c->tile_cap) {
        return ROT_OK;
    }
    if (next_count > (size_t)TILE_NONE - 1U) {
        return ROT_ERR_OVERFLOW;
    }
    size_t new_cap = c->tile_cap == 0 ? INITIAL_TILE_CAP : c->tile_cap;
    while (new_cap < next_count) {
        if (new_cap > SIZE_MAX / 2U) {
            return ROT_ERR_OVERFLOW;
        }
        new_cap *= 2U;
    }
    if (new_cap > SIZE_MAX / sizeof *c->tiles) {
        return ROT_ERR_OVERFLOW;
    }
    canvas_tile *next = realloc(c->tiles, new_cap * sizeof *next);
    if (next == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    c->tiles = next;
    c->tile_cap = new_cap;
    return ROT_OK;
}

ROT_AVX2_CLONES static uint8_t scan_row_min_q(const uint8_t *row_rgba) {
    uint8_t m = 255;
    for (size_t i = 0; i < ROT_CANVAS_TILE; ++i) {
        uint8_t q = row_rgba[i * 4 + 3];
        if (q < m) {
            m = q;
        }
    }
    return m;
}

static void ensure_row_min_q(canvas_tile *t) {
    if (t->row_min_valid) {
        return;
    }
    uint8_t *rmq = t->row_min;
    if (t->tile_min_q == 255) {
        memset(rmq, 255, ROT_CANVAS_TILE);
        t->row_min_valid = true;
        return;
    }
    for (size_t ly = 0; ly < ROT_CANVAS_TILE; ++ly) {
        rmq[ly] = scan_row_min_q(t->pixels + ly * ROT_CANVAS_TILE * 4U);
    }
    t->row_min_valid = true;
}

static rot_status tile_ensure_resident(rot_canvas *c, uint32_t idx) {
    canvas_tile *t = &c->tiles[idx];
    if (t->pixels != NULL) {
        lru_touch(c, idx);
        return ROT_OK;
    }
    assert(t->has_spill);

    /* When no dirty victim needs compress_buf, read from spill before evicting or allocating. */
    bool victim_clean = c->resident_count < c->max_resident || (c->max_resident == 0 && c->resident_count == 0) ||
                        find_clean_victim(c) != TILE_NONE;
    uint8_t *buf = NULL;
    uint8_t *rmq = NULL;
    rot_status st = ROT_OK;

    if (victim_clean) {
        st = ensure_compress_buf(c);
        if (st == ROT_OK) {
            st = pread_all(c->spill_fd, c->compress_buf, t->spill_len, t->spill_offset);
        }
        if (st == ROT_OK) {
            st = acquire_pixel_buffer(c, &buf, &rmq);
        }
        if (st != ROT_OK) {
            return st;
        }
    } else {
        st = acquire_pixel_buffer(c, &buf, &rmq);
        if (st != ROT_OK) {
            return st;
        }
        st = ensure_compress_buf(c);
        if (st == ROT_OK) {
            st = pread_all(c->spill_fd, c->compress_buf, t->spill_len, t->spill_offset);
        }
        if (st != ROT_OK) {
            free(buf);
            return st;
        }
    }

    int dec = LZ4_decompress_safe((const char *)c->compress_buf, (char *)buf, (int)t->spill_len, TILE_BYTES);
    if (dec != TILE_BYTES) {
        free(buf);
        return ROT_ERR_IO;
    }
    t->pixels = buf;
    t->row_min = rmq;
    t->dirty = false;
    t->row_min_valid = false;
    c->resident_count += 1U;
    lru_push_front(c, idx);
    read_scratch_invalidate_tile(c, t->tx, t->ty);
    return ROT_OK;
}

static rot_status tile_read_pixels(rot_canvas *c, uint32_t idx, const uint8_t **out_pixels,
                                   const uint8_t **out_row_min) {
    canvas_tile *t = &c->tiles[idx];
    if (t->pixels != NULL) {
        lru_touch(c, idx);
        *out_pixels = t->pixels;
        *out_row_min = t->row_min_valid ? t->row_min : NULL;
        return ROT_OK;
    }
    assert(t->has_spill);

    if (c->read_scratch_valid && c->read_scratch_tx == t->tx && c->read_scratch_ty == t->ty) {
        *out_pixels = c->read_scratch;
        *out_row_min = NULL;
        return ROT_OK;
    }

    bool can_load_clean =
        c->max_resident > 0 && (c->resident_count < c->max_resident || find_clean_victim(c) != TILE_NONE);
    if (can_load_clean) {
        rot_status st = tile_ensure_resident(c, idx);
        if (st != ROT_OK) {
            return st;
        }
        t = &c->tiles[idx];
        *out_pixels = t->pixels;
        *out_row_min = t->row_min_valid ? t->row_min : NULL;
        return ROT_OK;
    }

    rot_status st = ensure_compress_buf(c);
    if (st == ROT_OK) {
        st = ensure_read_scratch(c);
    }
    if (st == ROT_OK) {
        st = pread_all(c->spill_fd, c->compress_buf, t->spill_len, t->spill_offset);
    }
    if (st != ROT_OK) {
        return st;
    }

    c->read_scratch_valid = false;
    int dec =
        LZ4_decompress_safe((const char *)c->compress_buf, (char *)c->read_scratch, (int)t->spill_len, TILE_BYTES);
    if (dec != TILE_BYTES) {
        return ROT_ERR_IO;
    }
    c->read_scratch_tx = t->tx;
    c->read_scratch_ty = t->ty;
    c->read_scratch_valid = true;
    *out_pixels = c->read_scratch;
    *out_row_min = NULL;
    return ROT_OK;
}

static void tile_clear(canvas_tile *t) {
    memset(t->pixels, 0, TILE_BYTES);
    memset(t->row_min, 0, ROT_CANVAS_TILE);
}

/* The memory of the tile holds anything. */
static rot_status tile_create(rot_canvas *c, int32_t tx, int32_t ty, uint32_t *out_idx) {
    rot_status st = tile_array_reserve(c, c->tile_count + 1U);
    if (st != ROT_OK) {
        return st;
    }
    st = tile_hash_reserve(c, c->tile_count + 1U);
    if (st != ROT_OK) {
        return st;
    }
    st = spill_free_reserve(c);
    if (st != ROT_OK) {
        return st;
    }
    uint8_t *buf = NULL;
    uint8_t *rmq = NULL;
    st = acquire_pixel_buffer(c, &buf, &rmq);
    if (st != ROT_OK) {
        return st;
    }
    uint32_t idx = (uint32_t)c->tile_count++;
    c->tiles[idx] = (canvas_tile){
        .tx = tx,
        .ty = ty,
        .pixels = buf,
        .row_min = rmq,
        .lru_prev = TILE_NONE,
        .lru_next = TILE_NONE,
        .dirty = true,
        .row_min_valid = true,
    };

    size_t mask = c->hash_cap - 1U;
    size_t pos = (size_t)(hash_tile_key(tx, ty) & mask);
    while (c->hash_buckets[pos] != 0) {
        pos = (pos + 1U) & mask;
    }
    c->hash_buckets[pos] = idx + 1U;
    c->resident_count += 1U;
    lru_push_front(c, idx);
    read_scratch_invalidate_tile(c, tx, ty);
    *out_idx = idx;
    return ROT_OK;
}

/* Every change to a canvas can be taken back: until it is final, the former state of a changed tile stays in the spill
 * file, and the changed tile goes to a slot of its own. */
static void changes_open(rot_canvas *c) {
    assert(!c->changing && c->kept_count == 0);
    c->changing = true;
    c->kept_tiles = c->tile_count;
    c->kept_has_bounds = c->has_bounds;
    c->kept_bounds = c->bounds;
}

/* Whether what this tile was before the changes would be lost by changing it. */
static bool tile_only_in_memory(const rot_canvas *c, uint32_t idx) {
    const canvas_tile *t = &c->tiles[idx];
    return idx < c->kept_tiles && !t->kept && t->dirty;
}

/* Goes before the first change of a resident tile. */
static rot_status tile_keep(rot_canvas *c, uint32_t idx) {
    canvas_tile *t = &c->tiles[idx];
    if (idx >= c->kept_tiles || t->kept || t->dirty) {
        return ROT_OK;
    }
    rot_status st = spill_free_reserve(c);
    if (st != ROT_OK) {
        return st;
    }
    if (c->kept_count == c->kept_cap) {
        size_t cap = c->kept_cap == 0 ? INITIAL_TILE_CAP : c->kept_cap * 2U;
        if (cap > SIZE_MAX / sizeof *c->kept) {
            return ROT_ERR_OVERFLOW;
        }
        kept_tile *next = realloc(c->kept, cap * sizeof *next);
        if (next == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        c->kept = next;
        c->kept_cap = cap;
    }
    c->kept[c->kept_count++] = (kept_tile){
        .spill_offset = t->spill_offset,
        .spill_len = t->spill_len,
        .spill_cap = t->spill_cap,
        .idx = idx,
        .tile_min_q = t->tile_min_q,
        .tile_max_q = t->tile_max_q,
    };
    t->kept = true;
    t->has_spill = false;
    return ROT_OK;
}

static void tile_return_slot(canvas_tile *t, const kept_tile *k) {
    t->spill_offset = k->spill_offset;
    t->spill_len = k->spill_len;
    t->spill_cap = k->spill_cap;
    t->has_spill = true;
    t->kept = false;
}

/* Goes after tile_keep when the tile did not change, before any tile is evicted. */
static void tile_unkeep(rot_canvas *c, uint32_t idx) {
    canvas_tile *t = &c->tiles[idx];
    if (!t->kept || t->dirty || t->has_spill) {
        return;
    }
    size_t at = c->kept_count - 1U;
    while (c->kept[at].idx != idx) {
        assert(at > 0U);
        at -= 1U;
    }
    tile_return_slot(t, &c->kept[at]);
    c->kept_count -= 1U;
    c->kept[at] = c->kept[c->kept_count];
}

static void tile_forget(rot_canvas *c, uint32_t idx) {
    canvas_tile *t = &c->tiles[idx];
    if (t->pixels != NULL) {
        lru_unlink(c, idx);
        c->resident_count -= 1U;
        free(t->pixels);
        t->pixels = NULL;
        t->row_min = NULL;
    }
    if (t->has_spill) {
        spill_free_insert(c, t->spill_offset, (uint64_t)t->spill_cap);
        t->has_spill = false;
    }
    t->dirty = false;
    read_scratch_invalidate_tile(c, t->tx, t->ty);
}

static void changes_close(rot_canvas *c, bool final) {
    assert(c->changing);
    for (size_t i = 0; i < c->kept_count; ++i) {
        const kept_tile *k = &c->kept[i];
        canvas_tile *t = &c->tiles[k->idx];
        if (!final) {
            tile_forget(c, k->idx);
            t->tile_min_q = k->tile_min_q;
            t->tile_max_q = k->tile_max_q;
        }
        if (t->has_spill) {
            spill_free_insert(c, k->spill_offset, (uint64_t)k->spill_cap);
            t->kept = false;
        } else {
            tile_return_slot(t, k);
        }
    }
    c->kept_count = 0;
    c->changing = false;
    if (final) {
        return;
    }
    /* The newest entry of the hash table can go without breaking the search for an older one. */
    while (c->tile_count > c->kept_tiles) {
        uint32_t idx = (uint32_t)c->tile_count - 1U;
        tile_forget(c, idx);
        size_t mask = c->hash_cap - 1U;
        size_t pos = (size_t)(hash_tile_key(c->tiles[idx].tx, c->tiles[idx].ty) & mask);
        while (c->hash_buckets[pos] != idx + 1U) {
            pos = (pos + 1U) & mask;
        }
        c->hash_buckets[pos] = 0;
        c->tile_count -= 1U;
    }
    c->has_bounds = c->kept_has_bounds;
    c->bounds = c->kept_bounds;
}

/* The part of a tile that an operation covers. */
typedef struct tile_area {
    int32_t tx;
    int32_t ty;
    int64_t x0;
    int64_t y0;
    size_t cols;
    size_t rows;
} tile_area;

typedef struct tile_change {
    const void *job;
    /* Whether the tile, which may be TILE_NONE, has to be looked at. out_covers: all of its pixels will be written. */
    bool (*wanted)(const rot_canvas *c, const void *job, const tile_area *a, uint32_t idx, bool *out_covers);
    /* Changes the pixels of a resident tile. Tiles are changed side by side, so nothing else of the canvas may change.
     * Returns whether there was a change and what it adds to the bounds. */
    bool (*apply)(canvas_tile *t, const void *job, const tile_area *a, rot_box *out_grown);
} tile_change;

enum {
    TILE_BATCH = 128,
};

typedef struct pending_tile {
    tile_area area;
    uint32_t idx;
    bool blank; /* its memory is still to be cleared */
    bool changed;
    rot_box grown;
} pending_tile;

/* Resident tiles that wait to be changed together. */
typedef struct tile_batch {
    rot_canvas *canvas;
    const tile_change *change;
    uint32_t count;
    pending_tile tiles[TILE_BATCH];
} tile_batch;

static void apply_to_tile(void *context, uint32_t part) {
    tile_batch *batch = context;
    pending_tile *p = &batch->tiles[part];
    if (p->blank) {
        tile_clear(&batch->canvas->tiles[p->idx]);
    }
    p->changed = batch->change->apply(&batch->canvas->tiles[p->idx], batch->change->job, &p->area, &p->grown);
}

/* Goes before any tile is evicted, since one that waits could be it. */
static void change_pending(tile_batch *batch) {
    rot_canvas *c = batch->canvas;
    rot_crew_run(batch->count, apply_to_tile, batch);
    for (uint32_t i = 0U; i < batch->count; ++i) {
        const pending_tile *p = &batch->tiles[i];
        if (p->changed) {
            c->tiles[p->idx].dirty = true;
            read_scratch_invalidate_tile(c, p->area.tx, p->area.ty);
            bounds_include(c, p->grown.x0, p->grown.y0, p->grown.x1, p->grown.y1);
        }
        tile_unkeep(c, p->idx);
    }
    batch->count = 0U;
}

/* Whether giving this tile, which may be TILE_NONE, a place in memory takes it from another one. */
static bool tile_needs_place(const rot_canvas *c, uint32_t idx) {
    return (idx == TILE_NONE || c->tiles[idx].pixels == NULL) && c->resident_count >= c->max_resident;
}

static rot_status change_one_tile(tile_batch *batch, const tile_area *a, uint32_t idx, bool covers) {
    rot_canvas *c = batch->canvas;
    if (batch->count == TILE_BATCH || tile_needs_place(c, idx)) {
        change_pending(batch);
    }
    rot_status st = ROT_OK;
    bool blank = idx == TILE_NONE && !covers;
    if (idx == TILE_NONE) {
        st = tile_create(c, a->tx, a->ty, &idx);
    } else {
        st = tile_ensure_resident(c, idx);
        if (st == ROT_OK) {
            st = tile_keep(c, idx);
        }
    }
    if (st != ROT_OK) {
        return st;
    }
    batch->tiles[batch->count++] = (pending_tile){.area = *a, .idx = idx, .blank = blank};
    c->tiles[idx].op = c->op;
    if (c->max_resident == 0) {
        change_pending(batch);
        return evict_excess_tiles(c, 0);
    }
    return ROT_OK;
}

/* How many tiles of a range are not in memory. */
static size_t count_absent_tiles(const rot_canvas *c, int32_t tx0, int32_t ty0, int32_t tx1, int32_t ty1) {
    size_t absent = 0U;
    for (int32_t ty = ty0; ty <= ty1; ++ty) {
        for (int32_t tx = tx0; tx <= tx1; ++tx) {
            uint32_t idx = tile_lookup(c, tx, ty);
            absent += idx == TILE_NONE || c->tiles[idx].pixels == NULL ? 1U : 0U;
        }
    }
    return absent;
}

/* Changes the tiles under a box, all or none. A tile that is only in memory waits until every other one is done: then
 * nothing has to be read or written any more, so its change is never taken back. */
static rot_status change_tiles(rot_canvas *c, int64_t x0, int64_t y0, int64_t x1, int64_t y1,
                               const tile_change *change) {
    int32_t tx0 = floor_div_tile(x0);
    int32_t tx1 = floor_div_tile(x1 - 1);
    int32_t ty0 = floor_div_tile(y0);
    int32_t ty1 = floor_div_tile(y1 - 1);
    bool own = !c->changing;
    if (own) {
        rot_status st = write_next_victims(c, count_absent_tiles(c, tx0, ty0, tx1, ty1));
        if (st != ROT_OK) {
            return st;
        }
        changes_open(c);
    }
    c->op += 1U;
    tile_batch batch;
    batch.canvas = c;
    batch.change = change;
    batch.count = 0U;

    rot_status st = ROT_OK;
    bool waiting = true;
    bool last = false;
    while (waiting && st == ROT_OK) {
        waiting = false;
        size_t evictions = c->evictions;
        for (int32_t ty = ty0; ty <= ty1 && st == ROT_OK; ++ty) {
            int64_t tile_y0 = (int64_t)ty * ROT_CANVAS_TILE;
            int64_t oy0 = max_i64(y0, tile_y0);
            int64_t oy1 = min_i64(y1, tile_y0 + ROT_CANVAS_TILE);
            for (int32_t tx = tx0; tx <= tx1 && st == ROT_OK; ++tx) {
                uint32_t idx = tile_lookup(c, tx, ty);
                if (idx != TILE_NONE && c->tiles[idx].op == c->op) {
                    continue;
                }
                int64_t tile_x0 = (int64_t)tx * ROT_CANVAS_TILE;
                int64_t ox0 = max_i64(x0, tile_x0);
                int64_t ox1 = min_i64(x1, tile_x0 + ROT_CANVAS_TILE);
                tile_area a = {tx, ty, ox0, oy0, (size_t)(ox1 - ox0), (size_t)(oy1 - oy0)};
                bool covers = false;
                if (!change->wanted(c, change->job, &a, idx, &covers)) {
                    if (idx != TILE_NONE) {
                        c->tiles[idx].op = c->op;
                    }
                } else if (!last && idx != TILE_NONE && tile_only_in_memory(c, idx)) {
                    waiting = true;
                } else {
                    st = change_one_tile(&batch, &a, idx, covers);
                }
            }
        }
        last = c->evictions == evictions;
    }
    change_pending(&batch);
    if (own) {
        changes_close(c, st == ROT_OK);
    }
    return st;
}

ROT_AVX2_CLONES static uint8_t scan_bytes_min(const uint8_t *buf, size_t len) {
    uint8_t m = 255;
    for (size_t i = 0; i < len; ++i) {
        if (buf[i] < m) {
            m = buf[i];
        }
    }
    return m;
}

ROT_AVX2_CLONES static uint8_t scan_bytes_max(const uint8_t *buf, size_t len) {
    uint8_t m = 0;
    for (size_t i = 0; i < len; ++i) {
        if (buf[i] > m) {
            m = buf[i];
        }
    }
    return m;
}

ROT_AVX2_CLONES static void fill_row_quality(uint8_t *restrict dst_q, const uint8_t *restrict col_q, uint8_t rq,
                                             size_t len) {
    for (size_t i = 0; i < len; ++i) {
        uint8_t cq = col_q[i];
        dst_q[i] = cq < rq ? cq : rq;
    }
}

static void apply_fixed_row(uint8_t *dst_q, const uint8_t *fixed_row, size_t vx0, size_t len) {
    size_t c0 = vx0 / ROT_FIXED_CELL;
    size_t c1 = (vx0 + len - 1U) / ROT_FIXED_CELL;
    for (size_t cx = c0; cx <= c1; ++cx) {
        if (fixed_row[cx] == 0) {
            continue;
        }
        size_t px0 = cx * ROT_FIXED_CELL;
        size_t px1 = px0 + ROT_FIXED_CELL;
        size_t s0 = px0 > vx0 ? px0 - vx0 : 0U;
        size_t s1 = px1 < vx0 + len ? px1 - vx0 : len;
        for (size_t i = s0; i < s1; ++i) {
            if (dst_q[i] > 1U) {
                dst_q[i] = 1U;
            }
        }
    }
}

/* A page pixel is R, G, B and its quality, so a little-endian word holds the quality in its top byte. */
ROT_CANVAS_INLINE uint32_t page_pixel(const uint8_t *src, size_t i, bool bgr, uint32_t q) {
    uint32_t px;
    memcpy(&px, src + i * 4U, sizeof px);
    return (bgr ? rot_pixel_swap(px) : px & 0x00FFFFFFU) | (q << 24);
}

ROT_CANVAS_INLINE void paint_blank_pixels(uint8_t *restrict dst, const uint8_t *restrict src,
                                          const uint8_t *restrict src_q, size_t len, bool bgr, uint8_t *out_min_q,
                                          uint8_t *out_max_q) {
    uint32_t min_q = 255U;
    uint32_t max_q = 0U;
    for (size_t i = 0; i < len; ++i) {
        uint32_t q = src_q[i];
        uint32_t px = q != 0U ? page_pixel(src, i, bgr, q) : 0U;
        memcpy(dst + i * 4U, &px, sizeof px);
        min_q = q < min_q ? q : min_q;
        max_q = q > max_q ? q : max_q;
    }
    *out_min_q = (uint8_t)min_q;
    *out_max_q = (uint8_t)max_q;
}

ROT_CANVAS_INLINE bool paint_better_pixels(uint8_t *restrict dst, const uint8_t *restrict src,
                                           const uint8_t *restrict src_q, size_t len, bool bgr, uint8_t *out_min_q) {
    uint32_t any = 0U;
    uint32_t min_q = 255U;
    for (size_t i = 0; i < len; ++i) {
        uint32_t old;
        memcpy(&old, dst + i * 4U, sizeof old);
        uint32_t q = src_q[i];
        uint32_t new = page_pixel(src, i, bgr, q);
        uint32_t take = q > old >> 24 ? UINT32_MAX : 0U;
        uint32_t px = (new & take) | (old & ~take);
        memcpy(dst + i * 4U, &px, sizeof px);
        any |= take;
        min_q = px >> 24 < min_q ? px >> 24 : min_q;
    }
    *out_min_q = (uint8_t)min_q;
    return any != 0U;
}

ROT_AVX2_CLONES static void paint_row_blank(uint8_t *restrict dst, const uint8_t *restrict src,
                                            const uint8_t *restrict src_q, size_t len, bool bgr, uint8_t *out_min_q,
                                            uint8_t *out_max_q) {
    if (bgr) {
        paint_blank_pixels(dst, src, src_q, len, true, out_min_q, out_max_q);
    } else {
        paint_blank_pixels(dst, src, src_q, len, false, out_min_q, out_max_q);
    }
}

/* Takes each pixel of src that has a higher quality than the page. Returns whether there was one. */
ROT_AVX2_CLONES static bool paint_row_better(uint8_t *restrict dst, const uint8_t *restrict src,
                                             const uint8_t *restrict src_q, size_t len, bool bgr, uint8_t *out_min_q) {
    return bgr ? paint_better_pixels(dst, src, src_q, len, true, out_min_q)
               : paint_better_pixels(dst, src, src_q, len, false, out_min_q);
}

ROT_AVX2_CLONES static void read_row_rgba(uint8_t *restrict out, const uint8_t *restrict src, size_t len,
                                          uint8_t row_min_q) {
    if (row_min_q > 0) {
        for (size_t i = 0; i < len; ++i) {
            out[i * 4 + 0] = src[i * 4 + 0];
            out[i * 4 + 1] = src[i * 4 + 1];
            out[i * 4 + 2] = src[i * 4 + 2];
            out[i * 4 + 3] = 255;
        }
        return;
    }
    for (size_t i = 0; i < len; ++i) {
        uint8_t seen = src[i * 4 + 3] != 0 ? 255U : 0U;
        out[i * 4 + 0] = seen ? src[i * 4 + 0] : 0;
        out[i * 4 + 1] = seen ? src[i * 4 + 1] : 0;
        out[i * 4 + 2] = seen ? src[i * 4 + 2] : 0;
        out[i * 4 + 3] = seen;
    }
}

ROT_AVX2_CLONES static void read_row_luma_only(uint8_t *restrict luma, const uint8_t *restrict src, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        uint32_t px;
        memcpy(&px, src + i * 4U, sizeof px);
        luma[i] = (uint8_t)rot_pixel_luma(px, false);
    }
}

ROT_AVX2_CLONES static void read_row_luma_qual(uint8_t *restrict luma, uint8_t *restrict qual,
                                               const uint8_t *restrict src, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        uint32_t px;
        memcpy(&px, src + i * 4U, sizeof px);
        luma[i] = (uint8_t)rot_pixel_luma(px, false);
        qual[i] = (uint8_t)(px >> 24);
    }
}

static bool validate_frame_and_quality(const rot_frame *view, const rot_view_quality *quality) {
    if (view == NULL || quality == NULL || quality->row == NULL || quality->column == NULL) {
        return false;
    }
    if (view->width == 0 || view->height == 0) {
        return true;
    }
    if (view->pixels == NULL) {
        return false;
    }
    if ((uint64_t)view->stride < (uint64_t)view->width * 4U) {
        return false;
    }
    return true;
}

static bool tile_can_improve_paint(const canvas_tile *t, const rot_view_quality *quality, size_t vy0, size_t ly0,
                                   size_t rows, uint8_t col_max_q) {
    if (col_max_q <= t->tile_min_q) {
        return false;
    }
    if (t->pixels == NULL || !t->row_min_valid) {
        uint8_t row_max = scan_bytes_max(quality->row + vy0, rows);
        uint8_t best = row_max < col_max_q ? row_max : col_max_q;
        return best > t->tile_min_q;
    }
    const uint8_t *rmq = t->row_min;
    for (size_t r = 0; r < rows; ++r) {
        uint8_t rq = quality->row[vy0 + r];
        uint8_t best = rq < col_max_q ? rq : col_max_q;
        if (best > rmq[ly0 + r]) {
            return true;
        }
    }
    return false;
}

static void find_nonzero_span(const uint8_t *buf, size_t len, size_t *out_start, size_t *out_end) {
    if (len == 0) {
        *out_start = 0;
        *out_end = 0;
        return;
    }
    if (buf[0] != 0 && buf[len - 1U] != 0) {
        *out_start = 0;
        *out_end = len;
        return;
    }
    size_t s = 0;
    while (s < len && buf[s] == 0) {
        ++s;
    }
    size_t e = len;
    while (e > s && buf[e - 1U] == 0) {
        --e;
    }
    *out_start = s;
    *out_end = e;
}

typedef struct view_job {
    const rot_frame *view;
    const rot_view_quality *quality;
    int64_t x;
    int64_t y;
    size_t cell_cols;
} view_job;

typedef struct paint_tile_span {
    size_t vx0;
    size_t vy0;
    size_t lx0;
    size_t ly0;
    size_t cols;
    size_t rows;
    uint8_t col_max_q;
} paint_tile_span;

static paint_tile_span paint_span(const view_job *job, const tile_area *a) {
    size_t vx0 = (size_t)(a->x0 - job->x);
    return (paint_tile_span){
        .vx0 = vx0,
        .vy0 = (size_t)(a->y0 - job->y),
        .lx0 = (size_t)(a->x0 - (int64_t)a->tx * ROT_CANVAS_TILE),
        .ly0 = (size_t)(a->y0 - (int64_t)a->ty * ROT_CANVAS_TILE),
        .cols = a->cols,
        .rows = a->rows,
        .col_max_q = scan_bytes_max(job->quality->column + vx0, a->cols),
    };
}

static bool paint_tile_blank(canvas_tile *t, const rot_frame *view, const rot_view_quality *quality,
                             const paint_tile_span *sp, size_t cell_cols, size_t *out_min_ry, size_t *out_max_ry) {
    uint8_t *rmq = t->row_min;
    uint8_t row_q[ROT_CANVAS_TILE];
    bool full_row = (sp->lx0 == 0 && sp->cols == ROT_CANVAS_TILE);
    bool tile_changed = false;
    uint8_t tile_max = 0;
    size_t min_ry = sp->rows;
    size_t max_ry = 0;

    for (size_t r = 0; r < sp->rows; ++r) {
        size_t vy = sp->vy0 + r;
        size_t ly = sp->ly0 + r;
        uint8_t rq = quality->row[vy];
        if (rq == 0) {
            if (full_row) {
                rmq[ly] = 0;
            }
            continue;
        }
        fill_row_quality(row_q, quality->column + sp->vx0, rq, sp->cols);
        if (quality->fixed != NULL) {
            const uint8_t *frow = quality->fixed + (vy / ROT_FIXED_CELL) * cell_cols;
            apply_fixed_row(row_q, frow, sp->vx0, sp->cols);
        }

        uint8_t *dst_row = t->pixels + (ly * ROT_CANVAS_TILE + sp->lx0) * 4U;
        const uint8_t *src_row = view->pixels + vy * view->stride + sp->vx0 * 4U;
        uint8_t span_min = 255;
        uint8_t span_max = 0;
        paint_row_blank(dst_row, src_row, row_q, sp->cols, view->bgr, &span_min, &span_max);
        if (span_max == 0) {
            continue;
        }
        tile_changed = true;
        if (span_max > tile_max) {
            tile_max = span_max;
        }
        rmq[ly] = full_row ? span_min : 0U;
        if (r < min_ry) {
            min_ry = r;
        }
        max_ry = r + 1U;
    }

    if (tile_changed) {
        t->tile_max_q = tile_max;
    }
    *out_min_ry = min_ry;
    *out_max_ry = max_ry;
    return tile_changed;
}

static bool paint_tile_existing(canvas_tile *t, const rot_frame *view, const rot_view_quality *quality,
                                const paint_tile_span *sp, size_t cell_cols, size_t *out_min_ry, size_t *out_max_ry) {
    uint8_t *rmq = t->row_min;
    uint8_t row_q[ROT_CANVAS_TILE];
    bool tile_changed = false;
    bool full_row = (sp->lx0 == 0 && sp->cols == ROT_CANVAS_TILE);
    size_t min_ry = sp->rows;
    size_t max_ry = 0;

    for (size_t r = 0; r < sp->rows; ++r) {
        size_t vy = sp->vy0 + r;
        size_t ly = sp->ly0 + r;
        uint8_t rq = quality->row[vy];
        uint8_t best = rq < sp->col_max_q ? rq : sp->col_max_q;
        if (best <= rmq[ly]) {
            continue;
        }
        fill_row_quality(row_q, quality->column + sp->vx0, rq, sp->cols);
        if (quality->fixed != NULL) {
            const uint8_t *frow = quality->fixed + (vy / ROT_FIXED_CELL) * cell_cols;
            apply_fixed_row(row_q, frow, sp->vx0, sp->cols);
        }

        uint8_t *dst_row = t->pixels + (ly * ROT_CANVAS_TILE + sp->lx0) * 4U;
        const uint8_t *src_row = view->pixels + vy * view->stride + sp->vx0 * 4U;
        uint8_t span_min = 255;
        if (!paint_row_better(dst_row, src_row, row_q, sp->cols, view->bgr, &span_min)) {
            continue;
        }
        tile_changed = true;
        if (best > t->tile_max_q) {
            t->tile_max_q = best;
        }
        rmq[ly] = full_row ? span_min : scan_row_min_q(t->pixels + ly * ROT_CANVAS_TILE * 4U);
        if (r < min_ry) {
            min_ry = r;
        }
        max_ry = r + 1U;
    }

    *out_min_ry = min_ry;
    *out_max_ry = max_ry;
    return tile_changed;
}

static bool paint_wanted(const rot_canvas *c, const void *context, const tile_area *a, uint32_t idx, bool *out_covers) {
    const view_job *job = context;
    const rot_view_quality *quality = job->quality;
    paint_tile_span sp = paint_span(job, a);
    if (sp.col_max_q == 0) {
        return false;
    }
    if (idx != TILE_NONE) {
        return tile_can_improve_paint(&c->tiles[idx], quality, sp.vy0, sp.ly0, sp.rows, sp.col_max_q);
    }
    if (scan_bytes_max(quality->row + sp.vy0, sp.rows) == 0) {
        return false;
    }
    *out_covers = sp.cols == ROT_CANVAS_TILE && sp.rows == ROT_CANVAS_TILE &&
                  scan_bytes_min(quality->column + sp.vx0, sp.cols) > 0 &&
                  scan_bytes_min(quality->row + sp.vy0, sp.rows) > 0;
    return true;
}

static bool paint_apply(canvas_tile *t, const void *context, const tile_area *a, rot_box *out_grown) {
    const view_job *job = context;
    const rot_view_quality *quality = job->quality;
    paint_tile_span sp = paint_span(job, a);
    ensure_row_min_q(t);
    size_t min_ry = sp.rows;
    size_t max_ry = 0;
    bool tile_changed = t->tile_max_q == 0
                            ? paint_tile_blank(t, job->view, quality, &sp, job->cell_cols, &min_ry, &max_ry)
                            : paint_tile_existing(t, job->view, quality, &sp, job->cell_cols, &min_ry, &max_ry);
    if (!tile_changed) {
        return false;
    }
    t->tile_min_q = scan_bytes_min(t->row_min, ROT_CANVAS_TILE);
    size_t min_rx = 0;
    size_t max_rx = 0;
    find_nonzero_span(quality->column + sp.vx0, sp.cols, &min_rx, &max_rx);
    *out_grown = (rot_box){(int32_t)(a->x0 + (int64_t)min_rx), (int32_t)(a->y0 + (int64_t)min_ry),
                           (int32_t)(a->x0 + (int64_t)max_rx), (int32_t)(a->y0 + (int64_t)max_ry)};
    return true;
}

static inline void catmull_rom_weights(double t, float w[4]) {
    double t2 = t * t;
    double t3 = t2 * t;
    w[0] = (float)(0.5 * (-t + 2.0 * t2 - t3));
    w[1] = (float)(0.5 * (2.0 - 5.0 * t2 + 3.0 * t3));
    w[2] = (float)(0.5 * (t + 4.0 * t2 - 3.0 * t3));
    w[3] = (float)(0.5 * (-t2 + t3));
}

static inline float clamp_channel(float v) {
    v = v > 0.0f ? v : 0.0f;
    return v < 255.0f ? v : 255.0f;
}

/* Branchless IEEE-754 round-half-to-even in [0, 255] via the 2^23 magic bias. */
static inline uint32_t round_u8_fast(float v) {
    return (uint32_t)(int32_t)((clamp_channel(v) + 8388608.0f) - 8388608.0f);
}

/* A view that lies between pixels; its x and y are the first whole ones. */
typedef struct blend_job {
    view_job at;
    float wx[4];
    float wy[4];
    size_t q_dx;
    size_t q_dy;
} blend_job;

/* How the pixels of one row are mixed: page * old + view * fresh, times scale. */
typedef struct blend_mix {
    float old[ROT_CANVAS_TILE];
    float fresh[ROT_CANVAS_TILE];
    float scale[ROT_CANVAS_TILE];
    uint32_t take[ROT_CANVAS_TILE]; /* all ones where the pixel is written */
    uint32_t quality[ROT_CANVAS_TILE]; /* afterwards */
} blend_mix;

static inline uint32_t load_pixel(const uint8_t *src, size_t i) {
    uint32_t px;
    memcpy(&px, src + i * 4U, sizeof px);
    return px;
}

ROT_AVX2_CLONES static bool weigh_blend_row(const uint8_t *restrict dst, const uint8_t *restrict row_q, size_t len,
                                            blend_mix *restrict mix, uint8_t *out_min_q, uint8_t *out_max_q) {
    uint32_t any = 0U;
    uint32_t min_q = 255U;
    uint32_t max_q = 0U;
    for (size_t i = 0; i < len; ++i) {
        uint32_t sq = row_q[i];
        uint32_t w = load_pixel(dst, i) >> 24;
        uint32_t clean = sq >= 2U ? UINT32_MAX : 0U;
        uint32_t first = (sq == 1U ? UINT32_MAX : 0U) & (w == 0U ? UINT32_MAX : 0U);
        uint32_t dw = (sq + 15U) >> 4;
        dw = dw < 2U ? 2U : dw;
        dw = (dw & clean) | (1U & ~clean);
        uint32_t old = (w >= 2U ? w : 0U) & clean;
        uint32_t sum = old + dw;
        float share = 1.0f / (float)(int32_t)sum;
        float weight = (float)(int32_t)dw;
        mix->old[i] = (float)(int32_t)old;
        mix->fresh[i] = old == 0U ? 1.0f : weight;
        mix->scale[i] = old == 0U ? 1.0f : share;
        uint32_t take = clean | first;
        uint32_t quality = sum > 255U ? 255U : sum;
        quality = (quality & take) | (w & ~take);
        mix->take[i] = take;
        mix->quality[i] = quality;
    }
    for (size_t i = 0; i < len; ++i) {
        any |= mix->take[i];
        min_q = mix->quality[i] < min_q ? mix->quality[i] : min_q;
        max_q = mix->quality[i] > max_q ? mix->quality[i] : max_q;
    }
    *out_min_q = (uint8_t)min_q;
    *out_max_q = (uint8_t)max_q;
    return any != 0U;
}

/* Mixes one channel, at dst_shift in the page and src_shift in the view, into out. */
ROT_AVX2_CLONES static void blend_channel(const uint8_t *restrict dst, const uint8_t *const src_rows[4], size_t base,
                                          size_t len, const float wx[4], const float wy[4], uint32_t dst_shift,
                                          uint32_t src_shift, const blend_mix *restrict mix, uint32_t *restrict out) {
    const uint8_t *restrict s0 = src_rows[0] + base;
    const uint8_t *restrict s1 = src_rows[1] + base;
    const uint8_t *restrict s2 = src_rows[2] + base;
    const uint8_t *restrict s3 = src_rows[3] + base;
    const float x0 = wx[0];
    const float x1 = wx[1];
    const float x2 = wx[2];
    const float x3 = wx[3];
    const float y0 = wy[0];
    const float y1 = wy[1];
    const float y2 = wy[2];
    const float y3 = wy[3];
    float v[ROT_CANVAS_TILE + 3];
    for (size_t k = 0; k < len + 3U; ++k) {
        v[k] = y0 * (float)(int32_t)((load_pixel(s0, k) >> src_shift) & 0xFFU) +
               y1 * (float)(int32_t)((load_pixel(s1, k) >> src_shift) & 0xFFU) +
               y2 * (float)(int32_t)((load_pixel(s2, k) >> src_shift) & 0xFFU) +
               y3 * (float)(int32_t)((load_pixel(s3, k) >> src_shift) & 0xFFU);
    }
    for (size_t i = 0; i < len; ++i) {
        float seen = clamp_channel(x0 * v[i] + x1 * v[i + 1] + x2 * v[i + 2] + x3 * v[i + 3]);
        float page = (float)(int32_t)((load_pixel(dst, i) >> dst_shift) & 0xFFU);
        out[i] |= round_u8_fast((page * mix->old[i] + seen * mix->fresh[i]) * mix->scale[i]) << dst_shift;
    }
}

ROT_AVX2_CLONES static void store_blend_row(uint8_t *restrict dst, const uint32_t *restrict colour, size_t len,
                                            const blend_mix *restrict mix) {
    for (size_t i = 0; i < len; ++i) {
        uint32_t px = load_pixel(dst, i) & 0x00FFFFFFU;
        px = (colour[i] & mix->take[i]) | (px & ~mix->take[i]) | (mix->quality[i] << 24);
        memcpy(dst + i * 4U, &px, sizeof px);
    }
}

static bool blend_row_pixels(uint8_t *restrict dst, const uint8_t *const src_rows[4], size_t ix0, size_t len,
                             const uint8_t *restrict row_q, const float wx[4], const float wy[4], bool bgr,
                             uint8_t *out_min_q, uint8_t *out_max_q) {
    blend_mix mix;
    if (!weigh_blend_row(dst, row_q, len, &mix, out_min_q, out_max_q)) {
        return false;
    }
    uint32_t colour[ROT_CANVAS_TILE] = {0};
    for (uint32_t shift = 0U; shift <= 16U; shift += 8U) {
        blend_channel(dst, src_rows, (ix0 - 1U) * 4U, len, wx, wy, shift, bgr ? 16U - shift : shift, &mix, colour);
    }
    store_blend_row(dst, colour, len, &mix);
    return true;
}

static bool blend_wanted(const rot_canvas *c, const void *context, const tile_area *a, uint32_t idx, bool *out_covers) {
    (void)c;
    (void)idx;
    (void)out_covers;
    const blend_job *job = context;
    const rot_view_quality *quality = job->at.quality;
    return scan_bytes_max(quality->column + (size_t)(a->x0 - job->at.x) + job->q_dx, a->cols) != 0 &&
           scan_bytes_max(quality->row + (size_t)(a->y0 - job->at.y) + job->q_dy, a->rows) != 0;
}

static bool blend_apply(canvas_tile *t, const void *context, const tile_area *a, rot_box *out_grown) {
    const blend_job *job = context;
    const rot_frame *view = job->at.view;
    const rot_view_quality *quality = job->at.quality;
    const size_t cols = a->cols;
    const size_t rows = a->rows;
    size_t ix0 = (size_t)(a->x0 - job->at.x);
    size_t iy0 = (size_t)(a->y0 - job->at.y);
    ensure_row_min_q(t);
    uint8_t *rmq = t->row_min;
    size_t lx0 = (size_t)(a->x0 - (int64_t)a->tx * ROT_CANVAS_TILE);
    size_t ly0 = (size_t)(a->y0 - (int64_t)a->ty * ROT_CANVAS_TILE);
    bool full_row = (lx0 == 0 && cols == ROT_CANVAS_TILE);
    uint8_t row_q[ROT_CANVAS_TILE];
    bool tile_changed = false;
    size_t min_ry = rows;
    size_t max_ry = 0;

    for (size_t r = 0; r < rows; ++r) {
        size_t iy = iy0 + r;
        size_t ly = ly0 + r;
        size_t qvy = iy + job->q_dy;
        size_t qvx0 = ix0 + job->q_dx;
        fill_row_quality(row_q, quality->column + qvx0, quality->row[qvy], cols);
        if (quality->fixed != NULL) {
            const uint8_t *frow = quality->fixed + (qvy / ROT_FIXED_CELL) * job->at.cell_cols;
            apply_fixed_row(row_q, frow, qvx0, cols);
        }

        const uint8_t *src_rows[4] = {
            view->pixels + (iy - 1U) * view->stride,
            view->pixels + iy * view->stride,
            view->pixels + (iy + 1U) * view->stride,
            view->pixels + (iy + 2U) * view->stride,
        };
        uint8_t *dst_row = t->pixels + (ly * ROT_CANVAS_TILE + lx0) * 4U;
        uint8_t span_min = 255;
        uint8_t span_max = 0;
        if (blend_row_pixels(dst_row, src_rows, ix0, cols, row_q, job->wx, job->wy, view->bgr, &span_min, &span_max)) {
            tile_changed = true;
            if (span_max > t->tile_max_q) {
                t->tile_max_q = span_max;
            }
            rmq[ly] = full_row ? span_min : scan_row_min_q(t->pixels + ly * ROT_CANVAS_TILE * 4U);
            if (r < min_ry) {
                min_ry = r;
            }
            max_ry = r + 1U;
        }
    }

    if (!tile_changed) {
        return false;
    }
    t->tile_min_q = scan_bytes_min(rmq, ROT_CANVAS_TILE);
    size_t min_rx = 0;
    size_t max_rx = 0;
    find_nonzero_span(quality->column + ix0 + job->q_dx, cols, &min_rx, &max_rx);
    *out_grown = (rot_box){(int32_t)(a->x0 + (int64_t)min_rx), (int32_t)(a->y0 + (int64_t)min_ry),
                           (int32_t)(a->x0 + (int64_t)max_rx), (int32_t)(a->y0 + (int64_t)max_ry)};
    return true;
}

static bool subrect_has_seen(const uint8_t *src_pixels, uint8_t src_min_q, size_t slx0, size_t sly0, size_t cols,
                             size_t rows) {
    if (src_min_q > 0) {
        return true;
    }
    for (size_t r = 0; r < rows; ++r) {
        const uint8_t *row = src_pixels + ((sly0 + r) * ROT_CANVAS_TILE + slx0) * 4U;
        for (size_t i = 0; i < cols; ++i) {
            if (row[i * 4 + 3] != 0) {
                return true;
            }
        }
    }
    return false;
}

static rot_status merge_tile_overlap(rot_canvas *dst, const uint8_t *src_pixels, uint8_t src_min_q, int32_t dtx,
                                     int32_t dty, int64_t ox0, int64_t oy0, size_t slx0, size_t sly0, size_t cols,
                                     size_t rows) {
    if (!subrect_has_seen(src_pixels, src_min_q, slx0, sly0, cols, rows)) {
        return ROT_OK;
    }
    uint32_t didx = tile_lookup(dst, dtx, dty);
    rot_status status = ROT_OK;
    if (didx == TILE_NONE) {
        status = tile_create(dst, dtx, dty, &didx);
        if (status == ROT_OK) {
            tile_clear(&dst->tiles[didx]);
        }
    } else {
        status = tile_ensure_resident(dst, didx);
        if (status == ROT_OK) {
            status = tile_keep(dst, didx);
        }
    }
    if (status != ROT_OK) {
        return status;
    }
    canvas_tile *dt = &dst->tiles[didx];
    ensure_row_min_q(dt);
    size_t dlx0 = (size_t)(ox0 - (int64_t)dtx * ROT_CANVAS_TILE);
    size_t dly0 = (size_t)(oy0 - (int64_t)dty * ROT_CANVAS_TILE);
    bool tile_changed = false;
    size_t min_x = cols;
    size_t max_x = 0;
    size_t min_y = rows;
    size_t max_y = 0;

    for (size_t r = 0; r < rows; ++r) {
        const uint8_t *srow = src_pixels + ((sly0 + r) * ROT_CANVAS_TILE + slx0) * 4U;
        uint8_t *drow = dt->pixels + ((dly0 + r) * ROT_CANVAS_TILE + dlx0) * 4U;
        bool row_changed = false;
        for (size_t i = 0; i < cols; ++i) {
            uint8_t sq = srow[i * 4 + 3];
            if (sq == 0) {
                continue;
            }
            if (i < min_x) {
                min_x = i;
            }
            if (i + 1U > max_x) {
                max_x = i + 1U;
            }
            if (r < min_y) {
                min_y = r;
            }
            if (r + 1U > max_y) {
                max_y = r + 1U;
            }
            if (sq > drow[i * 4 + 3]) {
                memcpy(drow + i * 4, srow + i * 4, 4U);
                if (sq > dt->tile_max_q) {
                    dt->tile_max_q = sq;
                }
                row_changed = true;
            }
        }
        if (row_changed) {
            tile_changed = true;
            dt->row_min[dly0 + r] = scan_row_min_q(dt->pixels + (dly0 + r) * ROT_CANVAS_TILE * 4U);
        }
    }

    if (tile_changed) {
        dt->dirty = true;
        dt->tile_min_q = scan_bytes_min(dt->row_min, ROT_CANVAS_TILE);
        read_scratch_invalidate_tile(dst, dtx, dty);
    }
    tile_unkeep(dst, didx);
    if (min_x < max_x && min_y < max_y) {
        bounds_include(dst, (int32_t)(ox0 + (int64_t)min_x), (int32_t)(oy0 + (int64_t)min_y),
                       (int32_t)(ox0 + (int64_t)max_x), (int32_t)(oy0 + (int64_t)max_y));
    }
    if (dst->max_resident == 0) {
        return evict_excess_tiles(dst, 0);
    }
    return ROT_OK;
}

rot_status rot_canvas_open(const rot_canvas_config *cfg, rot_canvas **out) {
    if (out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (cfg != NULL && cfg->spill_dir != NULL && cfg->spill_dir[0] == '\0') {
        return ROT_ERR_INVALID_ARG;
    }

    rot_canvas *c = calloc(1, sizeof *c);
    if (c == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    c->spill_fd = -1;
    c->lru_head = TILE_NONE;
    c->lru_tail = TILE_NONE;

    size_t budget = (cfg != NULL && cfg->memory_bytes != 0) ? cfg->memory_bytes : (size_t)DEFAULT_MEMORY_BYTES;
    size_t max_res = budget / (size_t)TILE_BYTES;
    if (max_res < MIN_RESIDENT_TILES) {
        max_res = MIN_RESIDENT_TILES;
    }
    c->max_resident = max_res;

    if (cfg != NULL && cfg->spill_dir != NULL) {
        c->spill_dir = dup_string(cfg->spill_dir);
        if (c->spill_dir == NULL) {
            rot_canvas_close(c);
            return ROT_ERR_NO_MEMORY;
        }
    }

    *out = c;
    return ROT_OK;
}

void rot_canvas_close(rot_canvas *canvas) {
    if (canvas == NULL) {
        return;
    }
    for (size_t i = 0; i < canvas->tile_count; ++i) {
        free(canvas->tiles[i].pixels);
    }
    free(canvas->tiles);
    free(canvas->hash_buckets);
    free(canvas->free_slots);
    free(canvas->kept);
    free(canvas->compress_buf);
    free(canvas->read_scratch);
    free(canvas->spill_dir);
    if (canvas->spill_fd >= 0) {
        close(canvas->spill_fd);
    }
    free(canvas);
}

rot_status rot_canvas_set_memory_budget(rot_canvas *canvas, size_t memory_bytes) {
    if (canvas == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    size_t target_max = 0;
    if (memory_bytes > 0) {
        target_max = memory_bytes / (size_t)TILE_BYTES;
        if (target_max == 0) {
            target_max = 1U;
        }
    }
    rot_status st = evict_excess_tiles(canvas, target_max);
    if (st != ROT_OK) {
        return st;
    }
    canvas->max_resident = target_max;
    if (target_max == 0) {
        free(canvas->read_scratch);
        canvas->read_scratch = NULL;
        canvas->read_scratch_valid = false;
        free(canvas->compress_buf);
        canvas->compress_buf = NULL;
        canvas->compress_cap = 0;
    }
    return ROT_OK;
}

static rot_status write_changed_tiles(rot_canvas *c) {
    rot_status st = ROT_OK;
    for (uint32_t i = c->lru_head; st == ROT_OK && i != TILE_NONE; i = c->tiles[i].lru_next) {
        st = tile_spill_write(c, &c->tiles[i]);
    }
    return st;
}

rot_status rot_canvas_write_resident(rot_canvas *canvas) {
    if (canvas == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (canvas->resident_count == canvas->tile_count) {
        return ROT_OK;
    }
    return write_changed_tiles(canvas);
}

rot_status rot_canvas_begin(rot_canvas *canvas) {
    if (canvas == NULL || canvas->changing) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_status st = write_changed_tiles(canvas);
    if (st == ROT_OK) {
        changes_open(canvas);
    }
    return st;
}

void rot_canvas_end(rot_canvas *canvas, bool keep) {
    changes_close(canvas, keep);
}

bool rot_canvas_bounds(const rot_canvas *canvas, rot_box *out) {
    if (canvas == NULL || !canvas->has_bounds) {
        return false;
    }
    if (out != NULL) {
        *out = canvas->bounds;
    }
    return true;
}

rot_canvas_stats rot_canvas_statistics(const rot_canvas *canvas) {
    if (canvas == NULL) {
        return (rot_canvas_stats){0};
    }
    size_t mem = canvas->resident_count * (size_t)TILE_ALLOC_BYTES;
    mem += canvas->tile_cap * sizeof *canvas->tiles;
    mem += canvas->hash_cap * sizeof *canvas->hash_buckets;
    mem += canvas->free_cap * sizeof *canvas->free_slots;
    mem += canvas->kept_cap * sizeof *canvas->kept;
    mem += canvas->compress_cap;
    if (canvas->read_scratch != NULL) {
        mem += (size_t)TILE_BYTES;
    }
    return (rot_canvas_stats){
        .tiles = canvas->tile_count,
        .memory_bytes = mem,
        .spilled_bytes = canvas->spill_file_size,
    };
}

rot_status rot_canvas_paint(rot_canvas *canvas, const rot_frame *view, int32_t x, int32_t y,
                            const rot_view_quality *quality) {
    if (canvas == NULL || !validate_frame_and_quality(view, quality)) {
        return ROT_ERR_INVALID_ARG;
    }
    if (view->width == 0 || view->height == 0) {
        return ROT_OK;
    }

    int64_t x0 = (int64_t)x;
    int64_t y0 = (int64_t)y;
    int64_t x1 = x0 + (int64_t)view->width;
    int64_t y1 = y0 + (int64_t)view->height;
    if (!fits_i32(x1) || !fits_i32(y1)) {
        return ROT_ERR_OVERFLOW;
    }

    const view_job job = {
        .view = view,
        .quality = quality,
        .x = x0,
        .y = y0,
        .cell_cols = ((size_t)view->width + ROT_FIXED_CELL - 1U) / ROT_FIXED_CELL,
    };
    return change_tiles(canvas, x0, y0, x1, y1,
                        &(tile_change){.job = &job, .wanted = paint_wanted, .apply = paint_apply});
}

rot_status rot_canvas_blend(rot_canvas *canvas, const rot_frame *view, double x, double y,
                            const rot_view_quality *quality) {
    if (canvas == NULL || !validate_frame_and_quality(view, quality) || !isfinite(x) || !isfinite(y)) {
        return ROT_ERR_INVALID_ARG;
    }
    if (view->width < 5 || view->height < 5) {
        return ROT_OK;
    }
    if (x < (double)INT32_MIN || x > (double)INT32_MAX || y < (double)INT32_MIN || y > (double)INT32_MAX) {
        return ROT_ERR_OVERFLOW;
    }

    int64_t x_ceil = (int64_t)ceil(x);
    int64_t y_ceil = (int64_t)ceil(y);
    double fx = (double)x_ceil - x;
    double fy = (double)y_ceil - y;
    if (fx < 0.0) {
        fx = 0.0;
    } else if (fx >= 1.0) {
        fx = 0.0;
        x_ceil -= 1;
    }
    if (fy < 0.0) {
        fy = 0.0;
    } else if (fy >= 1.0) {
        fy = 0.0;
        y_ceil -= 1;
    }

    int64_t x0 = x_ceil + 2;
    int64_t y0 = y_ceil + 2;
    int64_t x1 = x_ceil + (int64_t)view->width - 2;
    int64_t y1 = y_ceil + (int64_t)view->height - 2;
    if (!fits_i32(x0) || !fits_i32(y0) || !fits_i32(x1) || !fits_i32(y1)) {
        return ROT_ERR_OVERFLOW;
    }

    blend_job job = {
        .at = {.view = view,
               .quality = quality,
               .x = x_ceil,
               .y = y_ceil,
               .cell_cols = ((size_t)view->width + ROT_FIXED_CELL - 1U) / ROT_FIXED_CELL},
        .q_dx = fx >= 0.5 ? 1U : 0U,
        .q_dy = fy >= 0.5 ? 1U : 0U,
    };
    catmull_rom_weights(fx, job.wx);
    catmull_rom_weights(fy, job.wy);
    return change_tiles(canvas, x0, y0, x1, y1,
                        &(tile_change){.job = &job, .wanted = blend_wanted, .apply = blend_apply});
}

/* Lowers every quality above 1 to 1. Returns whether there was one. */
ROT_AVX2_CLONES static bool distrust_row(uint8_t *row, size_t len) {
    uint32_t any = 0U;
    for (size_t i = 0; i < len; ++i) {
        uint32_t px;
        memcpy(&px, row + i * 4U, sizeof px);
        uint32_t trusted = px >> 24 > 1U ? UINT32_MAX : 0U;
        px = (((px & 0x00FFFFFFU) | (1U << 24)) & trusted) | (px & ~trusted);
        memcpy(row + i * 4U, &px, sizeof px);
        any |= trusted;
    }
    return any != 0U;
}

static rot_status distrust_one_tile(rot_canvas *canvas, uint32_t idx, int64_t x0, int64_t y0, int64_t x1, int64_t y1) {
    rot_status st = tile_ensure_resident(canvas, idx);
    if (st != ROT_OK) {
        return st;
    }
    canvas_tile *t = &canvas->tiles[idx];
    ensure_row_min_q(t);
    int64_t tile_x0 = (int64_t)t->tx * ROT_CANVAS_TILE;
    int64_t tile_y0 = (int64_t)t->ty * ROT_CANVAS_TILE;
    size_t lx0 = (size_t)(max_i64(x0, tile_x0) - tile_x0);
    size_t lx1 = (size_t)(min_i64(x1, tile_x0 + ROT_CANVAS_TILE) - tile_x0);
    size_t ly0 = (size_t)(max_i64(y0, tile_y0) - tile_y0);
    size_t ly1 = (size_t)(min_i64(y1, tile_y0 + ROT_CANVAS_TILE) - tile_y0);
    bool tile_changed = false;

    for (size_t ly = ly0; ly < ly1; ++ly) {
        uint8_t *row = t->pixels + (ly * ROT_CANVAS_TILE + lx0) * 4U;
        if (distrust_row(row, lx1 - lx0)) {
            tile_changed = true;
            if (t->row_min[ly] > 1U) {
                t->row_min[ly] = 1U;
            }
        }
    }
    if (tile_changed) {
        t->dirty = true;
        t->tile_min_q = scan_bytes_min(t->row_min, ROT_CANVAS_TILE);
        read_scratch_invalidate_tile(canvas, t->tx, t->ty);
    }
    if (canvas->max_resident == 0) {
        return evict_excess_tiles(canvas, 0);
    }
    return ROT_OK;
}

rot_status rot_canvas_distrust(rot_canvas *canvas, rot_box box) {
    if (canvas == NULL || canvas->changing || box.x1 < box.x0 || box.y1 < box.y0) {
        return ROT_ERR_INVALID_ARG;
    }
    if (box.x1 == box.x0 || box.y1 == box.y0 || !canvas->has_bounds) {
        return ROT_OK;
    }

    int64_t x0 = max_i64(box.x0, canvas->bounds.x0);
    int64_t y0 = max_i64(box.y0, canvas->bounds.y0);
    int64_t x1 = min_i64(box.x1, canvas->bounds.x1);
    int64_t y1 = min_i64(box.y1, canvas->bounds.y1);
    if (x0 >= x1 || y0 >= y1) {
        return ROT_OK;
    }

    int32_t tx0 = floor_div_tile(x0);
    int32_t tx1 = floor_div_tile(x1 - 1);
    int32_t ty0 = floor_div_tile(y0);
    int32_t ty1 = floor_div_tile(y1 - 1);
    uint64_t grid_w = (uint64_t)((int64_t)tx1 - (int64_t)tx0 + 1);
    uint64_t grid_h = (uint64_t)((int64_t)ty1 - (int64_t)ty0 + 1);

    if (grid_w > canvas->tile_count || grid_h > canvas->tile_count || grid_w * grid_h > canvas->tile_count) {
        for (size_t i = 0; i < canvas->tile_count; ++i) {
            const canvas_tile *t = &canvas->tiles[i];
            if (t->tx < tx0 || t->tx > tx1 || t->ty < ty0 || t->ty > ty1) {
                continue;
            }
            rot_status st = distrust_one_tile(canvas, (uint32_t)i, x0, y0, x1, y1);
            if (st != ROT_OK) {
                return st;
            }
        }
        return ROT_OK;
    }

    for (int32_t ty = ty0; ty <= ty1; ++ty) {
        for (int32_t tx = tx0; tx <= tx1; ++tx) {
            uint32_t idx = tile_lookup(canvas, tx, ty);
            if (idx == TILE_NONE) {
                continue;
            }
            rot_status st = distrust_one_tile(canvas, idx, x0, y0, x1, y1);
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    return ROT_OK;
}

static rot_status merge_tiles(rot_canvas *dst, rot_canvas *src, int32_t dx, int32_t dy) {
    for (size_t si = 0; si < src->tile_count; ++si) {
        const uint8_t *src_pixels = NULL;
        const uint8_t *src_rmq = NULL;
        rot_status status = tile_read_pixels(src, (uint32_t)si, &src_pixels, &src_rmq);
        if (status != ROT_OK) {
            return status;
        }
        (void)src_rmq;
        const canvas_tile *st = &src->tiles[si];
        int64_t sx0 = (int64_t)st->tx * ROT_CANVAS_TILE + dx;
        int64_t sy0 = (int64_t)st->ty * ROT_CANVAS_TILE + dy;
        int64_t sx1 = sx0 + ROT_CANVAS_TILE;
        int64_t sy1 = sy0 + ROT_CANVAS_TILE;
        int32_t dtx0 = floor_div_tile(sx0);
        int32_t dtx1 = floor_div_tile(sx1 - 1);
        int32_t dty0 = floor_div_tile(sy0);
        int32_t dty1 = floor_div_tile(sy1 - 1);

        for (int32_t dty = dty0; dty <= dty1; ++dty) {
            int64_t dt_y0 = (int64_t)dty * ROT_CANVAS_TILE;
            int64_t oy0 = max_i64(sy0, dt_y0);
            int64_t oy1 = min_i64(sy1, dt_y0 + ROT_CANVAS_TILE);
            for (int32_t dtx = dtx0; dtx <= dtx1; ++dtx) {
                int64_t dt_x0 = (int64_t)dtx * ROT_CANVAS_TILE;
                int64_t ox0 = max_i64(sx0, dt_x0);
                int64_t ox1 = min_i64(sx1, dt_x0 + ROT_CANVAS_TILE);
                status = merge_tile_overlap(dst, src_pixels, st->tile_min_q, dtx, dty, ox0, oy0, (size_t)(ox0 - sx0),
                                            (size_t)(oy0 - sy0), (size_t)(ox1 - ox0), (size_t)(oy1 - oy0));
                if (status != ROT_OK) {
                    return status;
                }
            }
        }
    }
    return ROT_OK;
}

rot_status rot_canvas_merge(rot_canvas *dst, rot_canvas *src, int32_t dx, int32_t dy) {
    if (dst == NULL || src == NULL || dst == src) {
        return ROT_ERR_INVALID_ARG;
    }
    if (!src->has_bounds) {
        return ROT_OK;
    }
    if (!fits_i32((int64_t)src->bounds.x0 + dx) || !fits_i32((int64_t)src->bounds.x1 + dx) ||
        !fits_i32((int64_t)src->bounds.y0 + dy) || !fits_i32((int64_t)src->bounds.y1 + dy)) {
        return ROT_ERR_OVERFLOW;
    }

    bool own = !dst->changing;
    rot_status st = own ? rot_canvas_begin(dst) : ROT_OK;
    if (st != ROT_OK) {
        return st;
    }
    st = merge_tiles(dst, src, dx, dy);
    if (own) {
        rot_canvas_end(dst, st == ROT_OK);
    }
    return st;
}

rot_status rot_canvas_read(rot_canvas *canvas, rot_box box, uint8_t *rgba, size_t stride) {
    if (canvas == NULL || box.x1 < box.x0 || box.y1 < box.y0) {
        return ROT_ERR_INVALID_ARG;
    }
    if (box.x1 == box.x0 || box.y1 == box.y0) {
        return ROT_OK;
    }
    int64_t x0 = box.x0;
    int64_t y0 = box.y0;
    int64_t x1 = box.x1;
    int64_t y1 = box.y1;
    uint64_t width = (uint64_t)(x1 - x0);
    if (rgba == NULL || (uint64_t)stride < width * 4U) {
        return ROT_ERR_INVALID_ARG;
    }

    int32_t tx0 = floor_div_tile(x0);
    int32_t tx1 = floor_div_tile(x1 - 1);
    int32_t ty0 = floor_div_tile(y0);
    int32_t ty1 = floor_div_tile(y1 - 1);

    for (int32_t ty = ty0; ty <= ty1; ++ty) {
        int64_t tile_y0 = (int64_t)ty * ROT_CANVAS_TILE;
        int64_t oy0 = max_i64(y0, tile_y0);
        int64_t oy1 = min_i64(y1, tile_y0 + ROT_CANVAS_TILE);
        size_t ly0 = (size_t)(oy0 - tile_y0);
        size_t rows = (size_t)(oy1 - oy0);
        size_t dy0 = (size_t)(oy0 - y0);

        for (int32_t tx = tx0; tx <= tx1; ++tx) {
            int64_t tile_x0 = (int64_t)tx * ROT_CANVAS_TILE;
            int64_t ox0 = max_i64(x0, tile_x0);
            int64_t ox1 = min_i64(x1, tile_x0 + ROT_CANVAS_TILE);
            size_t lx0 = (size_t)(ox0 - tile_x0);
            size_t cols = (size_t)(ox1 - ox0);
            size_t dx0 = (size_t)(ox0 - x0);

            uint32_t idx = tile_lookup(canvas, tx, ty);
            if (idx == TILE_NONE) {
                for (size_t r = 0; r < rows; ++r) {
                    memset(rgba + (dy0 + r) * stride + dx0 * 4U, 0, cols * 4U);
                }
                continue;
            }
            const uint8_t *pixels = NULL;
            const uint8_t *rmq = NULL;
            rot_status st = tile_read_pixels(canvas, idx, &pixels, &rmq);
            if (st != ROT_OK) {
                return st;
            }
            uint8_t tile_min_q = canvas->tiles[idx].tile_min_q;
            for (size_t r = 0; r < rows; ++r) {
                const uint8_t *src = pixels + ((ly0 + r) * ROT_CANVAS_TILE + lx0) * 4U;
                uint8_t *dst = rgba + (dy0 + r) * stride + dx0 * 4U;
                uint8_t rmin = tile_min_q > 0 ? tile_min_q : (rmq != NULL ? rmq[ly0 + r] : 0U);
                read_row_rgba(dst, src, cols, rmin);
            }
        }
    }
    return ROT_OK;
}

/* What one tile gives to a view. */
typedef struct luma_read {
    const uint8_t *src; /* NULL where the page was never seen */
    uint8_t *luma;
    uint8_t *quality; /* or NULL */
    size_t cols;
    size_t rows;
} luma_read;

typedef struct luma_batch {
    size_t stride;
    uint32_t count;
    luma_read reads[TILE_BATCH];
} luma_batch;

static void read_tile_luma(void *context, uint32_t part) {
    const luma_batch *batch = context;
    const luma_read *read = &batch->reads[part];
    for (size_t r = 0; r < read->rows; ++r) {
        const uint8_t *src = read->src != NULL ? read->src + r * ROT_CANVAS_TILE * 4U : NULL;
        uint8_t *luma = read->luma + r * batch->stride;
        uint8_t *quality = read->quality != NULL ? read->quality + r * batch->stride : NULL;
        if (src == NULL) {
            memset(luma, 0, read->cols);
            if (quality != NULL) {
                memset(quality, 0, read->cols);
            }
        } else if (quality != NULL) {
            read_row_luma_qual(luma, quality, src, read->cols);
        } else {
            read_row_luma_only(luma, src, read->cols);
        }
    }
}

static void read_pending(luma_batch *batch) {
    rot_crew_run(batch->count, read_tile_luma, batch);
    batch->count = 0U;
}

rot_status rot_canvas_read_luma(rot_canvas *canvas, rot_box box, uint8_t *luma, uint8_t *quality, size_t stride) {
    if (canvas == NULL || box.x1 < box.x0 || box.y1 < box.y0) {
        return ROT_ERR_INVALID_ARG;
    }
    if (box.x1 == box.x0 || box.y1 == box.y0) {
        return ROT_OK;
    }
    int64_t x0 = box.x0;
    int64_t y0 = box.y0;
    int64_t x1 = box.x1;
    int64_t y1 = box.y1;
    uint64_t width = (uint64_t)(x1 - x0);
    if (luma == NULL || (uint64_t)stride < width) {
        return ROT_ERR_INVALID_ARG;
    }

    int32_t tx0 = floor_div_tile(x0);
    int32_t tx1 = floor_div_tile(x1 - 1);
    int32_t ty0 = floor_div_tile(y0);
    int32_t ty1 = floor_div_tile(y1 - 1);
    luma_batch batch;
    batch.stride = stride;
    batch.count = 0U;

    for (int32_t ty = ty0; ty <= ty1; ++ty) {
        int64_t tile_y0 = (int64_t)ty * ROT_CANVAS_TILE;
        int64_t oy0 = max_i64(y0, tile_y0);
        int64_t oy1 = min_i64(y1, tile_y0 + ROT_CANVAS_TILE);
        size_t ly0 = (size_t)(oy0 - tile_y0);
        size_t rows = (size_t)(oy1 - oy0);
        size_t dy0 = (size_t)(oy0 - y0);

        for (int32_t tx = tx0; tx <= tx1; ++tx) {
            int64_t tile_x0 = (int64_t)tx * ROT_CANVAS_TILE;
            int64_t ox0 = max_i64(x0, tile_x0);
            int64_t ox1 = min_i64(x1, tile_x0 + ROT_CANVAS_TILE);
            size_t lx0 = (size_t)(ox0 - tile_x0);
            size_t cols = (size_t)(ox1 - ox0);
            size_t dx0 = (size_t)(ox0 - x0);

            uint32_t idx = tile_lookup(canvas, tx, ty);
            bool resident = idx == TILE_NONE || canvas->tiles[idx].pixels != NULL;
            /* Reading a tile from disk may take the memory of one that waits. */
            if (batch.count == TILE_BATCH || !resident) {
                read_pending(&batch);
            }
            const uint8_t *pixels = NULL;
            const uint8_t *rmq = NULL;
            rot_status st = idx != TILE_NONE ? tile_read_pixels(canvas, idx, &pixels, &rmq) : ROT_OK;
            if (st != ROT_OK) {
                return st;
            }
            size_t at = dy0 * stride + dx0;
            batch.reads[batch.count++] = (luma_read){
                .src = pixels != NULL ? pixels + (ly0 * ROT_CANVAS_TILE + lx0) * 4U : NULL,
                .luma = luma + at,
                .quality = quality != NULL ? quality + at : NULL,
                .cols = cols,
                .rows = rows,
            };
            if (!resident) {
                read_pending(&batch);
            }
        }
    }
    read_pending(&batch);
    return ROT_OK;
}
