#define _GNU_SOURCE

#include "engine/canvas.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <lz4.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    TILE_PIXELS = ROT_CANVAS_TILE * ROT_CANVAS_TILE,
    TILE_BYTES = TILE_PIXELS * 4,
    DEFAULT_MEMORY_BYTES = 24 * 1024 * 1024,
    MIN_RESIDENT_TILES = 4,
    INITIAL_HASH_CAP = 64,
    INITIAL_TILE_CAP = 32,
    FREE_SLOT_SPLIT_MIN = 4096,
};

#define TILE_NONE UINT32_MAX

#if defined(__x86_64__) && defined(__GNUC__) && !defined(__clang__)
#define ROT_AVX2_CLONES __attribute__((target_clones("avx2", "default")))
#else
#define ROT_AVX2_CLONES
#endif

typedef struct spill_slot {
    uint64_t offset;
    uint32_t cap;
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
    bool dirty;
    bool has_spill;
    bool row_min_valid;
} canvas_tile;

static inline uint8_t *tile_row_min_q(canvas_tile *t) {
    return t->row_min;
}

static inline const uint8_t *tile_row_min_q_const(const canvas_tile *t) {
    return t->row_min;
}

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

    bool has_bounds;
    rot_box bounds;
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
        if (mkdir(buf, 0700) != 0 && errno != EEXIST) {
            free(buf);
            return ROT_ERR_IO;
        }
        struct stat st;
        if (stat(buf, &st) != 0 || !S_ISDIR(st.st_mode)) {
            free(buf);
            return ROT_ERR_IO;
        }
        buf[i] = '/';
    }

    if (mkdir(buf, 0700) != 0 && errno != EEXIST) {
        free(buf);
        return ROT_ERR_IO;
    }
    struct stat st;
    if (stat(buf, &st) != 0 || !S_ISDIR(st.st_mode)) {
        free(buf);
        return ROT_ERR_IO;
    }
    free(buf);
    return ROT_OK;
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
    const char *base = xdg;
    if (base == NULL || base[0] == '\0') {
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
    if (fd < 0 && errno != EOPNOTSUPP && errno != EISDIR && errno != EINVAL && errno != ENOSYS) {
        free(dir);
        return ROT_ERR_IO;
    }
#endif
    if (fd < 0) {
        const char *tmpl_suffix = "/rotulus-canvas-XXXXXX";
        size_t dlen = strlen(dir);
        size_t tlen = strlen(tmpl_suffix);
        char *tmpl = malloc(dlen + tlen + 1U);
        if (tmpl == NULL) {
            free(dir);
            return ROT_ERR_NO_MEMORY;
        }
        memcpy(tmpl, dir, dlen);
        memcpy(tmpl + dlen, tmpl_suffix, tlen + 1U);
        fd = mkostemp(tmpl, O_CLOEXEC);
        if (fd < 0) {
            free(tmpl);
            free(dir);
            return ROT_ERR_IO;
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

static rot_status pwrite_all(int fd, const uint8_t *buf, size_t len, uint64_t offset) {
    if (offset > (uint64_t)INT64_MAX) {
        return ROT_ERR_OVERFLOW;
    }
    size_t written = 0;
    while (written < len) {
        ssize_t n = pwrite(fd, buf + written, len - written, (off_t)(offset + written));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return ROT_ERR_IO;
        }
        if (n == 0) {
            return ROT_ERR_IO;
        }
        written += (size_t)n;
    }
    return ROT_OK;
}

static rot_status pread_all(int fd, uint8_t *buf, size_t len, uint64_t offset) {
    if (offset > (uint64_t)INT64_MAX) {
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

static rot_status spill_free_reserve(rot_canvas *c, size_t needed) {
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
    uint32_t best_cap = UINT32_MAX;
    for (size_t i = 0; i < c->free_count; ++i) {
        uint32_t cap = c->free_slots[i].cap;
        if (cap >= needed && cap < best_cap) {
            best = i;
            best_cap = cap;
            if (best_cap == needed) {
                break;
            }
        }
    }
    return best;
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

static rot_status tile_spill_write(rot_canvas *c, canvas_tile *t) {
    if (!t->dirty && t->has_spill) {
        return ROT_OK;
    }
    rot_status st = ensure_compress_buf(c);
    if (st != ROT_OK) {
        return st;
    }
    int csize =
        LZ4_compress_default((const char *)t->pixels, (char *)c->compress_buf, TILE_BYTES, (int)c->compress_cap);
    if (csize <= 0) {
        return ROT_ERR_IO;
    }
    uint32_t needed = (uint32_t)csize;

    st = spill_open_file(c);
    if (st != ROT_OK) {
        return st;
    }

    if (t->has_spill && needed <= t->spill_cap) {
        st = pwrite_all(c->spill_fd, c->compress_buf, needed, t->spill_offset);
        if (st != ROT_OK) {
            return st;
        }
        t->spill_len = needed;
        t->dirty = false;
        return ROT_OK;
    }

    /* Reserve room for the replaced slot before writing so committing cannot fail. */
    if (t->has_spill) {
        st = spill_free_reserve(c, c->free_count + 1U);
        if (st != ROT_OK) {
            return st;
        }
    }

    size_t best = spill_free_find(c, needed);
    uint64_t new_off = best != SIZE_MAX ? c->free_slots[best].offset : c->spill_file_size;
    uint32_t new_cap = best != SIZE_MAX ? c->free_slots[best].cap : needed;
    bool split = best != SIZE_MAX && (new_cap - needed >= FREE_SLOT_SPLIT_MIN);
    if (split) {
        new_cap = needed;
    }

    st = pwrite_all(c->spill_fd, c->compress_buf, needed, new_off);
    if (st != ROT_OK) {
        return st;
    }

    if (best != SIZE_MAX) {
        if (split) {
            c->free_slots[best].offset += needed;
            c->free_slots[best].cap -= needed;
        } else {
            c->free_slots[best] = c->free_slots[--c->free_count];
        }
    } else {
        c->spill_file_size = new_off + (uint64_t)new_cap;
    }

    if (t->has_spill) {
        c->free_slots[c->free_count++] = (spill_slot){
            .offset = t->spill_offset,
            .cap = t->spill_cap,
        };
    }

    t->spill_offset = new_off;
    t->spill_len = needed;
    t->spill_cap = new_cap;
    t->has_spill = true;
    t->dirty = false;
    return ROT_OK;
}

static rot_status acquire_pixel_buffer(rot_canvas *c, uint8_t **out_buf, uint8_t **out_row_min) {
    if (c->resident_count < c->max_resident) {
        uint8_t *buf = malloc(TILE_BYTES);
        if (buf == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        uint8_t *rmq = malloc(ROT_CANVAS_TILE);
        if (rmq == NULL) {
            free(buf);
            return ROT_ERR_NO_MEMORY;
        }
        *out_buf = buf;
        *out_row_min = rmq;
        return ROT_OK;
    }
    uint32_t victim_idx = c->lru_tail;
    assert(victim_idx != TILE_NONE);
    canvas_tile *victim = &c->tiles[victim_idx];
    rot_status st = tile_spill_write(c, victim);
    if (st != ROT_OK) {
        return st;
    }
    lru_unlink(c, victim_idx);
    c->resident_count -= 1U;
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
    uint8_t *rmq = tile_row_min_q(t);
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
    bool victim_clean = c->resident_count < c->max_resident ||
                        (c->lru_tail != TILE_NONE && !c->tiles[c->lru_tail].dirty && c->tiles[c->lru_tail].has_spill);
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
            free(rmq);
            return st;
        }
    }

    int dec = LZ4_decompress_safe((const char *)c->compress_buf, (char *)buf, (int)t->spill_len, TILE_BYTES);
    if (dec != TILE_BYTES) {
        free(buf);
        free(rmq);
        return ROT_ERR_IO;
    }
    t->pixels = buf;
    t->row_min = rmq;
    t->dirty = false;
    t->row_min_valid = false;
    c->resident_count += 1U;
    lru_push_front(c, idx);
    return ROT_OK;
}

static rot_status tile_get_or_create(rot_canvas *c, int32_t tx, int32_t ty, uint32_t *out_idx) {
    uint32_t idx = tile_lookup(c, tx, ty);
    if (idx != TILE_NONE) {
        rot_status st = tile_ensure_resident(c, idx);
        if (st != ROT_OK) {
            return st;
        }
        *out_idx = idx;
        return ROT_OK;
    }

    rot_status st = tile_array_reserve(c, c->tile_count + 1U);
    if (st != ROT_OK) {
        return st;
    }
    st = tile_hash_reserve(c, c->tile_count + 1U);
    if (st != ROT_OK) {
        return st;
    }
    uint8_t *buf = NULL;
    uint8_t *rmq = NULL;
    st = acquire_pixel_buffer(c, &buf, &rmq);
    if (st != ROT_OK) {
        return st;
    }
    memset(buf, 0, TILE_BYTES);
    memset(rmq, 0, ROT_CANVAS_TILE);

    idx = (uint32_t)c->tile_count++;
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
    *out_idx = idx;
    return ROT_OK;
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

ROT_AVX2_CLONES static bool paint_row_rgbx(uint8_t *restrict dst, const uint8_t *restrict src,
                                           const uint8_t *restrict src_q, size_t len, uint8_t *out_min_q) {
    uint8_t any = 0;
    for (size_t i = 0; i < len; ++i) {
        any |= (uint8_t)(src_q[i] > dst[i * 4 + 3]);
    }
    if (any == 0) {
        return false;
    }
    uint8_t min_q = 255;
    for (size_t i = 0; i < len; ++i) {
        uint8_t sq = src_q[i];
        uint8_t dq = dst[i * 4 + 3];
        uint8_t take = sq > dq ? 1U : 0U;
        uint8_t r = take ? src[i * 4 + 0] : dst[i * 4 + 0];
        uint8_t g = take ? src[i * 4 + 1] : dst[i * 4 + 1];
        uint8_t b = take ? src[i * 4 + 2] : dst[i * 4 + 2];
        uint8_t q = take ? sq : dq;
        dst[i * 4 + 0] = r;
        dst[i * 4 + 1] = g;
        dst[i * 4 + 2] = b;
        dst[i * 4 + 3] = q;
        if (q < min_q) {
            min_q = q;
        }
    }
    *out_min_q = min_q;
    return true;
}

ROT_AVX2_CLONES static bool paint_row_bgrx(uint8_t *restrict dst, const uint8_t *restrict src,
                                           const uint8_t *restrict src_q, size_t len, uint8_t *out_min_q) {
    uint8_t any = 0;
    for (size_t i = 0; i < len; ++i) {
        any |= (uint8_t)(src_q[i] > dst[i * 4 + 3]);
    }
    if (any == 0) {
        return false;
    }
    uint8_t min_q = 255;
    for (size_t i = 0; i < len; ++i) {
        uint8_t sq = src_q[i];
        uint8_t dq = dst[i * 4 + 3];
        uint8_t take = sq > dq ? 1U : 0U;
        uint8_t r = take ? src[i * 4 + 2] : dst[i * 4 + 0];
        uint8_t g = take ? src[i * 4 + 1] : dst[i * 4 + 1];
        uint8_t b = take ? src[i * 4 + 0] : dst[i * 4 + 2];
        uint8_t q = take ? sq : dq;
        dst[i * 4 + 0] = r;
        dst[i * 4 + 1] = g;
        dst[i * 4 + 2] = b;
        dst[i * 4 + 3] = q;
        if (q < min_q) {
            min_q = q;
        }
    }
    *out_min_q = min_q;
    return true;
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
        uint32_t r = src[i * 4 + 0];
        uint32_t g = src[i * 4 + 1];
        uint32_t b = src[i * 4 + 2];
        luma[i] = (uint8_t)((77U * r + 150U * g + 29U * b) >> 8);
    }
}

ROT_AVX2_CLONES static void read_row_luma_qual(uint8_t *restrict luma, uint8_t *restrict qual,
                                               const uint8_t *restrict src, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        uint32_t r = src[i * 4 + 0];
        uint32_t g = src[i * 4 + 1];
        uint32_t b = src[i * 4 + 2];
        luma[i] = (uint8_t)((77U * r + 150U * g + 29U * b) >> 8);
        qual[i] = src[i * 4 + 3];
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
    const uint8_t *rmq = tile_row_min_q_const(t);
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

typedef struct paint_tile_span {
    int32_t tx;
    int32_t ty;
    int32_t cx0;
    int32_t cy0;
    size_t vx0;
    size_t vy0;
    size_t lx0;
    size_t ly0;
    size_t cols;
    size_t rows;
    uint8_t col_max_q;
} paint_tile_span;

static rot_status paint_one_tile(rot_canvas *c, const rot_frame *view, const rot_view_quality *quality,
                                 const paint_tile_span *sp, size_t cell_cols) {
    if (sp->col_max_q == 0) {
        return ROT_OK;
    }
    uint32_t idx = tile_lookup(c, sp->tx, sp->ty);
    if (idx != TILE_NONE &&
        !tile_can_improve_paint(&c->tiles[idx], quality, sp->vy0, sp->ly0, sp->rows, sp->col_max_q)) {
        return ROT_OK;
    }
    if (idx == TILE_NONE) {
        if (scan_bytes_max(quality->row + sp->vy0, sp->rows) == 0) {
            return ROT_OK;
        }
        rot_status st = tile_get_or_create(c, sp->tx, sp->ty, &idx);
        if (st != ROT_OK) {
            return st;
        }
    } else {
        rot_status st = tile_ensure_resident(c, idx);
        if (st != ROT_OK) {
            return st;
        }
    }

    canvas_tile *t = &c->tiles[idx];
    ensure_row_min_q(t);
    uint8_t *rmq = tile_row_min_q(t);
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
        bool changed = view->bgr ? paint_row_bgrx(dst_row, src_row, row_q, sp->cols, &span_min)
                                 : paint_row_rgbx(dst_row, src_row, row_q, sp->cols, &span_min);
        if (!changed) {
            continue;
        }
        tile_changed = true;
        rmq[ly] = full_row ? span_min : scan_row_min_q(t->pixels + ly * ROT_CANVAS_TILE * 4U);
        if (r < min_ry) {
            min_ry = r;
        }
        max_ry = r + 1U;
    }

    if (tile_changed) {
        t->dirty = true;
        t->tile_min_q = scan_bytes_min(rmq, ROT_CANVAS_TILE);
        size_t min_rx = 0;
        size_t max_rx = 0;
        find_nonzero_span(quality->column + sp->vx0, sp->cols, &min_rx, &max_rx);
        bounds_include(c, sp->cx0 + (int32_t)min_rx, sp->cy0 + (int32_t)min_ry, sp->cx0 + (int32_t)max_rx,
                       sp->cy0 + (int32_t)max_ry);
    }
    return ROT_OK;
}

static inline void catmull_rom_weights(double t, float w[4]) {
    double t2 = t * t;
    double t3 = t2 * t;
    w[0] = (float)(0.5 * (-t + 2.0 * t2 - t3));
    w[1] = (float)(0.5 * (2.0 - 5.0 * t2 + 3.0 * t3));
    w[2] = (float)(0.5 * (t + 4.0 * t2 - 3.0 * t3));
    w[3] = (float)(0.5 * (-t2 + t3));
}

/* Round-half-to-even avoids directional drift across repeated blends. */
static inline uint8_t round_u8_even(float v) {
    if (v <= 0.0f) {
        return 0;
    }
    if (v >= 255.0f) {
        return 255;
    }
    uint32_t lo = (uint32_t)v;
    float frac = v - (float)lo;
    if (frac > 0.5f) {
        return (uint8_t)(lo + 1U);
    }
    if (frac < 0.5f) {
        return (uint8_t)lo;
    }
    return (uint8_t)(lo + (lo & 1U));
}

static inline float clamp_channel(float v) {
    if (v < 0.0f) {
        return 0.0f;
    }
    if (v > 255.0f) {
        return 255.0f;
    }
    return v;
}

typedef struct blend_params {
    float wx[4];
    float wy[4];
    int64_t x_ceil;
    int64_t y_ceil;
    size_t q_dx;
    size_t q_dy;
    size_t cell_cols;
} blend_params;

ROT_AVX2_CLONES static bool blend_row_pixels(uint8_t *restrict dst, const uint8_t *const src_rows[4], size_t ix0,
                                             size_t len, const uint8_t *restrict row_q, const float wx[4],
                                             const float wy[4], bool bgr, uint8_t *out_min_q) {
    float vr[ROT_CANVAS_TILE + 3];
    float vg[ROT_CANVAS_TILE + 3];
    float vb[ROT_CANVAS_TILE + 3];
    size_t ri = bgr ? 2U : 0U;
    size_t bi = bgr ? 0U : 2U;
    size_t base = (ix0 - 1U) * 4U;

    for (size_t k = 0; k < len + 3U; ++k) {
        size_t o = base + k * 4U;
        vr[k] = wy[0] * (float)src_rows[0][o + ri] + wy[1] * (float)src_rows[1][o + ri] +
                wy[2] * (float)src_rows[2][o + ri] + wy[3] * (float)src_rows[3][o + ri];
        vg[k] = wy[0] * (float)src_rows[0][o + 1] + wy[1] * (float)src_rows[1][o + 1] +
                wy[2] * (float)src_rows[2][o + 1] + wy[3] * (float)src_rows[3][o + 1];
        vb[k] = wy[0] * (float)src_rows[0][o + bi] + wy[1] * (float)src_rows[1][o + bi] +
                wy[2] * (float)src_rows[2][o + bi] + wy[3] * (float)src_rows[3][o + bi];
    }

    bool wrote = false;
    uint8_t min_q = 255;
    for (size_t i = 0; i < len; ++i) {
        uint8_t sq = row_q[i];
        if (sq == 0) {
            uint8_t dq = dst[i * 4 + 3];
            if (dq < min_q) {
                min_q = dq;
            }
            continue;
        }
        float sr = clamp_channel(wx[0] * vr[i] + wx[1] * vr[i + 1] + wx[2] * vr[i + 2] + wx[3] * vr[i + 3]);
        float sg = clamp_channel(wx[0] * vg[i] + wx[1] * vg[i + 1] + wx[2] * vg[i + 2] + wx[3] * vg[i + 3]);
        float sb = clamp_channel(wx[0] * vb[i] + wx[1] * vb[i + 1] + wx[2] * vb[i + 2] + wx[3] * vb[i + 3]);

        uint32_t dw = (uint32_t)((sq + 15U) >> 4);
        uint8_t w = dst[i * 4 + 3];
        uint8_t nw;
        if (w == 0) {
            dst[i * 4 + 0] = round_u8_even(sr);
            dst[i * 4 + 1] = round_u8_even(sg);
            dst[i * 4 + 2] = round_u8_even(sb);
            nw = (uint8_t)dw;
        } else {
            uint32_t sum_w = (uint32_t)w + dw;
            float wf = (float)w;
            float dwf = (float)dw;
            float tot = (float)sum_w;
            dst[i * 4 + 0] = round_u8_even(((float)dst[i * 4 + 0] * wf + sr * dwf) / tot);
            dst[i * 4 + 1] = round_u8_even(((float)dst[i * 4 + 1] * wf + sg * dwf) / tot);
            dst[i * 4 + 2] = round_u8_even(((float)dst[i * 4 + 2] * wf + sb * dwf) / tot);
            nw = sum_w > 255U ? 255U : (uint8_t)sum_w;
        }
        dst[i * 4 + 3] = nw;
        if (nw < min_q) {
            min_q = nw;
        }
        wrote = true;
    }
    *out_min_q = min_q;
    return wrote;
}

static rot_status blend_one_tile(rot_canvas *c, const rot_frame *view, const rot_view_quality *quality,
                                 const blend_params *bp, int32_t tx, int32_t ty, int64_t ox0, int64_t oy0, size_t cols,
                                 size_t rows) {
    uint32_t idx = TILE_NONE;
    rot_status st = tile_get_or_create(c, tx, ty, &idx);
    if (st != ROT_OK) {
        return st;
    }
    canvas_tile *t = &c->tiles[idx];
    ensure_row_min_q(t);
    uint8_t *rmq = tile_row_min_q(t);
    size_t lx0 = (size_t)(ox0 - (int64_t)tx * ROT_CANVAS_TILE);
    size_t ly0 = (size_t)(oy0 - (int64_t)ty * ROT_CANVAS_TILE);
    size_t ix0 = (size_t)(ox0 - bp->x_ceil);
    size_t iy0 = (size_t)(oy0 - bp->y_ceil);
    bool full_row = (lx0 == 0 && cols == ROT_CANVAS_TILE);
    uint8_t row_q[ROT_CANVAS_TILE];
    bool tile_changed = false;
    size_t min_ry = rows;
    size_t max_ry = 0;

    for (size_t r = 0; r < rows; ++r) {
        size_t iy = iy0 + r;
        size_t ly = ly0 + r;
        size_t qvy = iy + bp->q_dy;
        size_t qvx0 = ix0 + bp->q_dx;
        fill_row_quality(row_q, quality->column + qvx0, quality->row[qvy], cols);
        if (quality->fixed != NULL) {
            const uint8_t *frow = quality->fixed + (qvy / ROT_FIXED_CELL) * bp->cell_cols;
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
        if (blend_row_pixels(dst_row, src_rows, ix0, cols, row_q, bp->wx, bp->wy, view->bgr, &span_min)) {
            tile_changed = true;
            rmq[ly] = full_row ? span_min : scan_row_min_q(t->pixels + ly * ROT_CANVAS_TILE * 4U);
            if (r < min_ry) {
                min_ry = r;
            }
            max_ry = r + 1U;
        }
    }

    if (tile_changed) {
        t->dirty = true;
        t->tile_min_q = scan_bytes_min(rmq, ROT_CANVAS_TILE);
        size_t min_rx = 0;
        size_t max_rx = 0;
        find_nonzero_span(quality->column + ix0 + bp->q_dx, cols, &min_rx, &max_rx);
        bounds_include(c, (int32_t)(ox0 + (int64_t)min_rx), (int32_t)(oy0 + (int64_t)min_ry),
                       (int32_t)(ox0 + (int64_t)max_rx), (int32_t)(oy0 + (int64_t)max_ry));
    }
    return ROT_OK;
}

static bool subrect_has_seen(const canvas_tile *st, size_t slx0, size_t sly0, size_t cols, size_t rows) {
    if (st->tile_min_q > 0) {
        return true;
    }
    for (size_t r = 0; r < rows; ++r) {
        const uint8_t *row = st->pixels + ((sly0 + r) * ROT_CANVAS_TILE + slx0) * 4U;
        for (size_t i = 0; i < cols; ++i) {
            if (row[i * 4 + 3] != 0) {
                return true;
            }
        }
    }
    return false;
}

static rot_status merge_tile_overlap(rot_canvas *dst, const canvas_tile *st, int32_t dtx, int32_t dty, int64_t ox0,
                                     int64_t oy0, size_t slx0, size_t sly0, size_t cols, size_t rows) {
    if (!subrect_has_seen(st, slx0, sly0, cols, rows)) {
        return ROT_OK;
    }
    uint32_t didx = TILE_NONE;
    rot_status status = tile_get_or_create(dst, dtx, dty, &didx);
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
        const uint8_t *srow = st->pixels + ((sly0 + r) * ROT_CANVAS_TILE + slx0) * 4U;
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
                row_changed = true;
            }
        }
        if (row_changed) {
            tile_changed = true;
            tile_row_min_q(dt)[dly0 + r] = scan_row_min_q(dt->pixels + (dly0 + r) * ROT_CANVAS_TILE * 4U);
        }
    }

    if (tile_changed) {
        dt->dirty = true;
        dt->tile_min_q = scan_bytes_min(tile_row_min_q(dt), ROT_CANVAS_TILE);
    }
    if (min_x < max_x && min_y < max_y) {
        bounds_include(dst, (int32_t)(ox0 + (int64_t)min_x), (int32_t)(oy0 + (int64_t)min_y),
                       (int32_t)(ox0 + (int64_t)max_x), (int32_t)(oy0 + (int64_t)max_y));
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
        free(canvas->tiles[i].row_min);
    }
    free(canvas->tiles);
    free(canvas->hash_buckets);
    free(canvas->free_slots);
    free(canvas->compress_buf);
    free(canvas->spill_dir);
    if (canvas->spill_fd >= 0) {
        close(canvas->spill_fd);
    }
    free(canvas);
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
    return (rot_canvas_stats){
        .tiles = canvas->tile_count,
        .memory_bytes = canvas->resident_count * (size_t)TILE_BYTES,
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

    size_t cell_cols = ((size_t)view->width + ROT_FIXED_CELL - 1U) / ROT_FIXED_CELL;
    int32_t tx0 = floor_div_tile(x0);
    int32_t tx1 = floor_div_tile(x1 - 1);
    int32_t ty0 = floor_div_tile(y0);
    int32_t ty1 = floor_div_tile(y1 - 1);

    for (int32_t ty = ty0; ty <= ty1; ++ty) {
        int64_t tile_y0 = (int64_t)ty * ROT_CANVAS_TILE;
        int64_t oy0 = max_i64(y0, tile_y0);
        int64_t oy1 = min_i64(y1, tile_y0 + ROT_CANVAS_TILE);
        for (int32_t tx = tx0; tx <= tx1; ++tx) {
            int64_t tile_x0 = (int64_t)tx * ROT_CANVAS_TILE;
            int64_t ox0 = max_i64(x0, tile_x0);
            int64_t ox1 = min_i64(x1, tile_x0 + ROT_CANVAS_TILE);
            size_t vx0 = (size_t)(ox0 - x0);
            size_t cols = (size_t)(ox1 - ox0);
            paint_tile_span sp = {
                .tx = tx,
                .ty = ty,
                .cx0 = (int32_t)ox0,
                .cy0 = (int32_t)oy0,
                .vx0 = vx0,
                .vy0 = (size_t)(oy0 - y0),
                .lx0 = (size_t)(ox0 - tile_x0),
                .ly0 = (size_t)(oy0 - tile_y0),
                .cols = cols,
                .rows = (size_t)(oy1 - oy0),
                .col_max_q = scan_bytes_max(quality->column + vx0, cols),
            };
            rot_status st = paint_one_tile(canvas, view, quality, &sp, cell_cols);
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    return ROT_OK;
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

    blend_params bp = {
        .x_ceil = x_ceil,
        .y_ceil = y_ceil,
        .q_dx = fx >= 0.5 ? 1U : 0U,
        .q_dy = fy >= 0.5 ? 1U : 0U,
        .cell_cols = ((size_t)view->width + ROT_FIXED_CELL - 1U) / ROT_FIXED_CELL,
    };
    catmull_rom_weights(fx, bp.wx);
    catmull_rom_weights(fy, bp.wy);

    int32_t tx0 = floor_div_tile(x0);
    int32_t tx1 = floor_div_tile(x1 - 1);
    int32_t ty0 = floor_div_tile(y0);
    int32_t ty1 = floor_div_tile(y1 - 1);

    for (int32_t ty = ty0; ty <= ty1; ++ty) {
        int64_t tile_y0 = (int64_t)ty * ROT_CANVAS_TILE;
        int64_t oy0 = max_i64(y0, tile_y0);
        int64_t oy1 = min_i64(y1, tile_y0 + ROT_CANVAS_TILE);
        for (int32_t tx = tx0; tx <= tx1; ++tx) {
            int64_t tile_x0 = (int64_t)tx * ROT_CANVAS_TILE;
            int64_t ox0 = max_i64(x0, tile_x0);
            int64_t ox1 = min_i64(x1, tile_x0 + ROT_CANVAS_TILE);
            rot_status st =
                blend_one_tile(canvas, view, quality, &bp, tx, ty, ox0, oy0, (size_t)(ox1 - ox0), (size_t)(oy1 - oy0));
            if (st != ROT_OK) {
                return st;
            }
        }
    }
    return ROT_OK;
}

rot_status rot_canvas_distrust(rot_canvas *canvas, rot_box box) {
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
    int32_t tx0 = floor_div_tile(x0);
    int32_t tx1 = floor_div_tile(x1 - 1);
    int32_t ty0 = floor_div_tile(y0);
    int32_t ty1 = floor_div_tile(y1 - 1);

    for (int32_t ty = ty0; ty <= ty1; ++ty) {
        int64_t tile_y0 = (int64_t)ty * ROT_CANVAS_TILE;
        size_t ly0 = (size_t)(max_i64(y0, tile_y0) - tile_y0);
        size_t ly1 = (size_t)(min_i64(y1, tile_y0 + ROT_CANVAS_TILE) - tile_y0);
        for (int32_t tx = tx0; tx <= tx1; ++tx) {
            uint32_t idx = tile_lookup(canvas, tx, ty);
            if (idx == TILE_NONE) {
                continue;
            }
            rot_status st = tile_ensure_resident(canvas, idx);
            if (st != ROT_OK) {
                return st;
            }
            canvas_tile *t = &canvas->tiles[idx];
            ensure_row_min_q(t);
            int64_t tile_x0 = (int64_t)tx * ROT_CANVAS_TILE;
            size_t lx0 = (size_t)(max_i64(x0, tile_x0) - tile_x0);
            size_t lx1 = (size_t)(min_i64(x1, tile_x0 + ROT_CANVAS_TILE) - tile_x0);
            bool tile_changed = false;

            for (size_t ly = ly0; ly < ly1; ++ly) {
                uint8_t *row = t->pixels + (ly * ROT_CANVAS_TILE + lx0) * 4U;
                bool lowered = false;
                for (size_t i = 0; i < lx1 - lx0; ++i) {
                    if (row[i * 4 + 3] > 1U) {
                        row[i * 4 + 3] = 1U;
                        lowered = true;
                    }
                }
                if (lowered) {
                    tile_changed = true;
                    uint8_t *rmq = tile_row_min_q(t);
                    if (rmq[ly] > 1U) {
                        rmq[ly] = 1U;
                    }
                }
            }
            if (tile_changed) {
                t->dirty = true;
                t->tile_min_q = scan_bytes_min(tile_row_min_q(t), ROT_CANVAS_TILE);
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

    for (size_t si = 0; si < src->tile_count; ++si) {
        rot_status status = tile_ensure_resident(src, (uint32_t)si);
        if (status != ROT_OK) {
            return status;
        }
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
                status = merge_tile_overlap(dst, st, dtx, dty, ox0, oy0, (size_t)(ox0 - sx0), (size_t)(oy0 - sy0),
                                            (size_t)(ox1 - ox0), (size_t)(oy1 - oy0));
                if (status != ROT_OK) {
                    return status;
                }
            }
        }
    }
    return ROT_OK;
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
            rot_status st = tile_ensure_resident(canvas, idx);
            if (st != ROT_OK) {
                return st;
            }
            const canvas_tile *t = &canvas->tiles[idx];
            const uint8_t *rmq = t->row_min_valid ? tile_row_min_q_const(t) : NULL;
            for (size_t r = 0; r < rows; ++r) {
                const uint8_t *src = t->pixels + ((ly0 + r) * ROT_CANVAS_TILE + lx0) * 4U;
                uint8_t *dst = rgba + (dy0 + r) * stride + dx0 * 4U;
                uint8_t rmin = t->tile_min_q > 0 ? t->tile_min_q : (rmq != NULL ? rmq[ly0 + r] : 0U);
                read_row_rgba(dst, src, cols, rmin);
            }
        }
    }
    return ROT_OK;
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
                    memset(luma + (dy0 + r) * stride + dx0, 0, cols);
                    if (quality != NULL) {
                        memset(quality + (dy0 + r) * stride + dx0, 0, cols);
                    }
                }
                continue;
            }
            rot_status st = tile_ensure_resident(canvas, idx);
            if (st != ROT_OK) {
                return st;
            }
            const canvas_tile *t = &canvas->tiles[idx];
            for (size_t r = 0; r < rows; ++r) {
                const uint8_t *src = t->pixels + ((ly0 + r) * ROT_CANVAS_TILE + lx0) * 4U;
                uint8_t *dl = luma + (dy0 + r) * stride + dx0;
                if (quality != NULL) {
                    read_row_luma_qual(dl, quality + (dy0 + r) * stride + dx0, src, cols);
                } else {
                    read_row_luma_only(dl, src, cols);
                }
            }
        }
    }
    return ROT_OK;
}
