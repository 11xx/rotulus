#define _POSIX_C_SOURCE 200809L

#include "engine/jxl_encode.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <pthread.h>
#include <unistd.h>

#include "engine/jxl_group.h"
#include "engine/writer_internal.h"

enum {
    MAX_THREADS = 4,
    CHANNEL_THREADS = 3 * MAX_THREADS, /* a thread remembers how it will write each channel */
    THREAD_PIXELS = 400 * 1000, /* a further thread pays for itself from this many pixels */
    MAX_GROUP_DIM = 1024,
    MIN_GROUP_DIM = 128,
    SPILLED_GROUP_DIM = 256,
    SPILLED_BANDS = 2,
    STRIP_BYTES = 2 * 1024 * 1024, /* read at once on the way to the spill file */
    MAX_BANDS = 4,
    BAND_BUDGET = 20 * 1024 * 1024, /* for pixels waiting to be coded */
    HELD_BUDGET = 2 * 1024 * 1024, /* for coded groups, until the file is written as it grows */
    HEADER_BYTES = 128,
    LEVEL5_MAX_DIM = 262144,
    LEVEL5_MAX_PIXELS = 268435456,
    MAX_DIM = 1 << 30,
    MAX_SECTIONS = 65536, /* libjxl opens no file with more */
    SHARED_BYTES = 3,
    EMPTY_SECTION_FILL = 8,
};

/* A group's code, kept until everything before it is in the file. */
typedef struct section {
    uint8_t *data;
    uint32_t size;
    bool ready;
} section;

typedef struct band {
    uint8_t *rgba;
    uint32_t groups_left; /* to be coded before the memory is free again */
} band;

typedef struct jxl_shared {
    const rot_jxl_job *job;
    FILE *fp;
    uint32_t width;
    uint32_t height;
    uint32_t group_dim;
    uint32_t columns;
    uint32_t rows;
    uint32_t dc_groups;
    uint32_t band_count;
    band bands[MAX_BANDS];
    int spill_fd; /* holds the bands of a picture too wide for memory, else -1 */
    uint8_t *strip; /* on the way there */

    pthread_mutex_t lock; /* guards everything below */
    pthread_cond_t changed;
    uint32_t next_group;
    uint32_t loaded_rows;
    bool loading;
    section *sections; /* one for each group */
    uint32_t written;
    uint64_t held;
    long body; /* where the first group goes once groups are written as they come, else 0 */
    rot_status status;
} jxl_shared;

static const rot_jxl_u32 size_field = {.offset = {1U, 1U, 1U, 1U}, .bits = {9U, 13U, 18U, 30U}};
static const rot_jxl_u32 section_field = {.offset = {0U, 1024U, 17408U, 4211712U}, .bits = {10U, 14U, 22U, 30U}};

static uint32_t divide_up(uint32_t v, uint32_t by) {
    return v / by + ((v % by != 0U) ? 1U : 0U);
}

static uint64_t group_count(uint32_t width, uint32_t height, uint32_t dim) {
    return (uint64_t)divide_up(width, dim) * divide_up(height, dim);
}

/* True if the groups and what comes before them make a table that readers accept. */
static bool table_fits(uint32_t width, uint32_t height, uint32_t dim) {
    return group_count(width, height, dim) + group_count(width, height, dim * 8U) + 2U <= MAX_SECTIONS;
}

bool rot_jxl_fits(uint32_t width, uint32_t height) {
    return width <= MAX_DIM && height <= MAX_DIM && table_fits(width, height, MAX_GROUP_DIM);
}

static bool is_single(const jxl_shared *s) {
    return s->columns == 1U && s->rows == 1U;
}

/* Everything from the signature to the table of section sizes, which starts on a byte. */
static void put_header(const jxl_shared *s, rot_jxl_bits *w) {
    const bool alpha = s->job->source->has_unseen;
    if (s->width > LEVEL5_MAX_DIM || s->height > LEVEL5_MAX_DIM || (uint64_t)s->width * s->height > LEVEL5_MAX_PIXELS) {
        /* Level 10 has to be announced, and only a container can. Its last box runs to the end of the file. */
        static const uint8_t container[] = {
            0U,  0U,  0U,  12U, 'J', 'X', 'L', ' ', 13U, 10U, 0x87U, 10U, 0U,  0U,  0U,  20U, 'f',
            't', 'y', 'p', 'j', 'x', 'l', ' ', 0U,  0U,  0U,  0U,    'j', 'x', 'l', ' ', 0U,  0U,
            0U,  9U,  'j', 'x', 'l', 'l', 10U, 0U,  0U,  0U,  0U,    'j', 'x', 'l', 'c',
        };
        memcpy(w->data, container, sizeof container);
        w->len = sizeof container;
    }
    rot_jxl_put(w, 0x0AFFU, 16U);
    rot_jxl_put(w, 0U, 1U);
    rot_jxl_put_u32(w, &size_field, s->height);
    rot_jxl_put(w, 0U, 3U); /* the width is written out */
    rot_jxl_put_u32(w, &size_field, s->width);

    rot_jxl_put(w, 0U, 2U); /* not all defaults, no orientation or animation */
    rot_jxl_put(w, 0U, 3U); /* 8-bit integers */
    rot_jxl_put(w, 1U, 1U); /* 16-bit buffers suffice */
    rot_jxl_put(w, alpha ? 1U : 0U, 2U);
    if (alpha) {
        rot_jxl_put(w, 1U, 1U); /* 8-bit alpha that is not multiplied in */
    }
    rot_jxl_put(w, 0U, 1U); /* not XYB */
    rot_jxl_put(w, 1U, 1U); /* sRGB */
    rot_jxl_put(w, 0U, 2U); /* no extensions */
    rot_jxl_put(w, 1U, 1U); /* default transform data */
    rot_jxl_align(w);

    rot_jxl_put(w, 0U, 3U); /* not all defaults, a regular frame */
    rot_jxl_put(w, 1U, 1U); /* modular */
    rot_jxl_put(w, 0U, 5U); /* no flags, no YCbCr, no upsampling */
    if (alpha) {
        rot_jxl_put(w, 0U, 2U);
    }
    rot_jxl_put(w, (uint32_t)__builtin_ctz(s->group_dim / MIN_GROUP_DIM), 2U);
    rot_jxl_put(w, 0U, 3U); /* one pass, no crop */
    rot_jxl_put(w, 0U, alpha ? 4U : 2U); /* replaces what is below */
    rot_jxl_put(w, 1U, 1U); /* the last frame */
    rot_jxl_put(w, 0U, 2U); /* no name */
    rot_jxl_put(w, 0U, 4U); /* no filters */
    rot_jxl_put(w, 0U, 4U); /* no extensions */
    rot_jxl_put(w, 0U, 1U); /* sections in their natural order */
    rot_jxl_align(w);
}

static uint32_t entry_bits(uint32_t size) {
    for (uint32_t i = 0; i < 4U; ++i) {
        if (size >= section_field.offset[i] && size - section_field.offset[i] < 1U << section_field.bits[i]) {
            return 2U + section_field.bits[i];
        }
    }
    return 0U;
}

/*
 * What a picture of several groups says before them. Every group brings its own tree, but some decoders want one here
 * too: a single leaf whose code, and the code of its only context, know one symbol that takes no bits.
 */
static void put_shared_section(rot_jxl_bits *w) {
    rot_jxl_put(w, 3U, 2U); /* default quantisation, a tree */
    rot_jxl_put(w, 2U, 4U); /* no copies, one code for all contexts of the tree */
    for (int code = 0; code < 2; ++code) {
        rot_jxl_put(w, 1U, 1U); /* a prefix code */
        rot_jxl_put(w, ROT_JXL_MAX_CODE_BITS, 4U);
        rot_jxl_put(w, 0U, 1U); /* of one symbol */
        if (code == 0) {
            rot_jxl_put(w, 0U, 1U); /* no copies */
        }
    }
    rot_jxl_put(w, 3U, 2U); /* this tree, default weights */
    rot_jxl_put(w, 0U, 2U); /* no transforms */
    rot_jxl_align(w);
}

static bool put_bytes(jxl_shared *s, const void *data, size_t len) {
    if (fwrite(data, 1U, len, s->fp) == len) {
        return true;
    }
    s->status = rot_writer_status_from_errno(errno);
    return false;
}

static uint32_t extra_sections(const jxl_shared *s) {
    return is_single(s) ? 0U : 2U + s->dc_groups;
}

/*
 * Writes the header and the table of sizes at the start of the file. When the groups are already in place the first
 * section is stretched to meet them, and the empty one after it takes a few bytes where no field can hold the sum.
 */
static void write_front(jxl_shared *s) {
    const uint32_t groups = s->columns * s->rows;
    const uint32_t extra = extra_sections(s);
    rot_jxl_bits w = {0};
    if (!rot_jxl_bits_reserve(&w, HEADER_BYTES + ((size_t)groups + extra) * 4U)) {
        s->status = ROT_ERR_NO_MEMORY;
        return;
    }
    put_header(s, &w);
    uint64_t group_bits = 0;
    for (uint32_t i = 0; i < groups; ++i) {
        group_bits += entry_bits(s->sections[i].size);
    }
    uint32_t first = SHARED_BYTES;
    uint32_t second = 0U;
    if (s->body != 0L) {
        for (uint32_t i = 0; i < 4U; ++i) {
            uint32_t bits = 2U + section_field.bits[i];
            uint64_t table = (group_bits + bits + (extra - 1U) * 12U + 7U) / 8U;
            first = (uint32_t)((uint64_t)s->body - w.len - table);
            second = (entry_bits(first) > bits) ? EMPTY_SECTION_FILL : 0U;
            first -= second;
            if (entry_bits(first) == bits) {
                break;
            }
        }
    }
    for (uint32_t i = 0; i < extra; ++i) {
        rot_jxl_put_u32(&w, &section_field, (i == 0U) ? first : (i == 1U) ? second : 0U);
    }
    for (uint32_t i = 0; i < groups; ++i) {
        rot_jxl_put_u32(&w, &section_field, s->sections[i].size);
    }
    rot_jxl_align(&w);
    if (extra > 0U) {
        put_shared_section(&w);
    }
    if (fseek(s->fp, 0L, SEEK_SET) != 0) {
        s->status = rot_writer_status_from_errno(errno);
    } else {
        (void)put_bytes(s, w.data, w.len);
    }
    free(w.data);
}

/* Moves on to a file that grows with the picture: the groups follow a gap that the front will fill. */
static void start_body(jxl_shared *s) {
    s->body = (long)(HEADER_BYTES + ((size_t)s->columns * s->rows + extra_sections(s)) * 4U);
    if (fseek(s->fp, s->body, SEEK_SET) != 0) {
        s->status = rot_writer_status_from_errno(errno);
    }
}

/* Puts every group that is next in the file into it. */
static void write_ready(jxl_shared *s) {
    const uint32_t groups = s->columns * s->rows;
    while (s->status == ROT_OK && s->written < groups && s->sections[s->written].ready) {
        section *next = &s->sections[s->written++];
        (void)put_bytes(s, next->data, next->size);
        s->held -= next->size;
        free(next->data);
        next->data = NULL;
    }
}

/* Takes the memory of the code, less what it does not use, and leaves it empty. */
static void finish_group(jxl_shared *s, uint32_t group, rot_jxl_bits *code) {
    uint8_t *data = realloc(code->data, code->len);
    section done = {.data = (data == NULL) ? code->data : data, .size = (uint32_t)code->len, .ready = true};
    assert(code->len <= UINT32_MAX);
    *code = (rot_jxl_bits){0};
    pthread_mutex_lock(&s->lock);
    s->sections[group] = done;
    s->held += done.size;
    if (s->status == ROT_OK && s->body == 0L && s->held > HELD_BUDGET && !is_single(s)) {
        start_body(s);
    }
    if (s->body != 0L) {
        write_ready(s);
    }
    s->bands[group / s->columns % s->band_count].groups_left -= 1U;
    pthread_cond_broadcast(&s->changed);
    pthread_mutex_unlock(&s->lock);
}

static uint32_t strip_rows(const jxl_shared *s) {
    const uint32_t rows = STRIP_BYTES / 4U / s->width;
    return (rows == 0U) ? 1U : rows;
}

static uint32_t rows_in(const jxl_shared *s, uint32_t row) {
    uint32_t top = row * s->group_dim;
    return (s->height - top < s->group_dim) ? s->height - top : s->group_dim;
}

static uint64_t spill_offset(const jxl_shared *s, uint32_t y) {
    return (uint64_t)(y % (s->group_dim * s->band_count)) * s->width * 4U;
}

/* Moves rows of the source to the spill file a few at a time. */
static rot_status spill_rows(const jxl_shared *s, uint32_t y, uint32_t rows) {
    const rot_row_source *source = s->job->source;
    const size_t stride = (size_t)s->width * 4U;
    const uint32_t most = strip_rows(s);
    rot_status status = ROT_OK;
    while (rows > 0U && status == ROT_OK) {
        const uint32_t part = (rows < most) ? rows : most;
        status = source->read(source->context, y, part, s->strip, stride);
        if (status == ROT_OK) {
            status = rot_spill_write(s->spill_fd, s->strip, part * stride, (off_t)spill_offset(s, y));
        }
        y += part;
        rows -= part;
    }
    return status;
}

/* Reads the next row of groups. Called and returns with the lock held, but reads without it. */
static void load_row(jxl_shared *s) {
    const rot_row_source *source = s->job->source;
    const uint32_t row = s->loaded_rows;
    band *b = &s->bands[row % s->band_count];
    s->loading = true;
    pthread_mutex_unlock(&s->lock);
    const uint32_t top = row * s->group_dim;
    rot_status status = (s->spill_fd < 0)
                            ? source->read(source->context, top, rows_in(s, row), b->rgba, (size_t)s->width * 4U)
                            : spill_rows(s, top, rows_in(s, row));
    pthread_mutex_lock(&s->lock);
    s->loading = false;
    s->loaded_rows += 1U;
    b->groups_left = s->columns;
    if (status != ROT_OK && s->status == ROT_OK) {
        s->status = status;
    }
    pthread_cond_broadcast(&s->changed);
}

/* Takes the next group in picture order; false when none is left or the picture failed. */
static bool take_group(jxl_shared *s, uint32_t *group) {
    bool taken = false;
    pthread_mutex_lock(&s->lock);
    while (s->status == ROT_OK && s->next_group < s->columns * s->rows) {
        if (!s->loading && s->job->cancelled != NULL && s->job->cancelled(s->job->cancel_ctx)) {
            s->status = ROT_ERR_CANCELLED;
            pthread_cond_broadcast(&s->changed);
            break;
        }
        if (s->next_group / s->columns < s->loaded_rows) {
            *group = s->next_group++;
            taken = true;
            break;
        }
        if (!s->loading && s->bands[s->loaded_rows % s->band_count].groups_left == 0U) {
            load_row(s);
        } else {
            pthread_cond_wait(&s->changed, &s->lock);
        }
    }
    pthread_mutex_unlock(&s->lock);
    return taken;
}

static void fail(jxl_shared *s, rot_status status) {
    pthread_mutex_lock(&s->lock);
    s->status = (s->status == ROT_OK) ? status : s->status;
    pthread_cond_broadcast(&s->changed);
    pthread_mutex_unlock(&s->lock);
}

/* Points a group at its pixels, which come back from the spill file into the worker's own memory if they are there. */
static rot_status find_pixels(const jxl_shared *s, uint32_t at, uint8_t *own, rot_jxl_group *group) {
    const uint32_t row = at / s->columns;
    const uint32_t left = at % s->columns * s->group_dim;
    *group = (rot_jxl_group){
        .stride = (size_t)s->width * 4U,
        .width = (s->width - left < s->group_dim) ? s->width - left : s->group_dim,
        .height = rows_in(s, row),
        .has_alpha = s->job->source->has_unseen,
    };
    if (s->spill_fd < 0) {
        group->rgba = s->bands[row % s->band_count].rgba + (size_t)left * 4U;
        return ROT_OK;
    }
    group->rgba = own;
    group->stride = (size_t)group->width * 4U;
    rot_status status = ROT_OK;
    for (uint32_t y = 0; y < group->height && status == ROT_OK; ++y) {
        const uint64_t offset = spill_offset(s, row * s->group_dim + y) + (uint64_t)left * 4U;
        status = rot_spill_read(s->spill_fd, own + y * group->stride, group->stride, (off_t)offset);
    }
    return status;
}

static void *run_worker(void *arg) {
    jxl_shared *s = arg;
    rot_jxl_coder *coder = rot_jxl_coder_open();
    rot_jxl_bits code = {0};
    uint32_t at = 0;
    uint8_t *own = (s->spill_fd < 0) ? NULL : malloc((size_t)s->group_dim * s->group_dim * 4U);
    bool ok = coder != NULL && (s->spill_fd < 0 || own != NULL);
    if (!ok) {
        fail(s, ROT_ERR_NO_MEMORY);
    }
    while (ok && take_group(s, &at)) {
        rot_jxl_group group;
        const rot_status found = find_pixels(s, at, own, &group);
        if (found != ROT_OK) {
            fail(s, found);
            break;
        }
        ok = rot_jxl_bits_reserve(&code, 16U);
        if (ok && is_single(s)) {
            rot_jxl_put(&code, 1U, 2U); /* nothing shared comes first */
        }
        if (!ok || !rot_jxl_encode_group(coder, &group, &code)) {
            fail(s, ROT_ERR_NO_MEMORY);
            break;
        }
        rot_jxl_align(&code);
        finish_group(s, at, &code);
    }
    free(own);
    free(code.data);
    rot_jxl_coder_close(coder);
    return NULL;
}

static uint32_t thread_count(const jxl_shared *s) {
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    uint64_t threads = (cores >= 4L) ? (uint64_t)cores / 2U : 1U;
    const uint64_t limits[] = {
        CHANNEL_THREADS / (s->job->source->has_unseen ? 4U : 3U),
        (uint64_t)s->width * s->height / THREAD_PIXELS + 1U,
        (uint64_t)s->columns * s->rows,
        (uint64_t)s->columns * s->band_count,
    };
    for (size_t i = 0; i < sizeof limits / sizeof *limits; ++i) {
        threads = (threads < limits[i]) ? threads : limits[i];
    }
    return (uint32_t)threads;
}

/* The calling thread codes too, and alone if no other can be started. */
static void run_workers(jxl_shared *s) {
    pthread_t threads[MAX_THREADS];
    const uint32_t count = thread_count(s);
    uint32_t started = 1;
    while (started < count && pthread_create(&threads[started], NULL, run_worker, s) == 0) {
        started += 1U;
    }
    (void)run_worker(s);
    for (uint32_t i = 1; i < started; ++i) {
        pthread_join(threads[i], NULL);
    }
}

static rot_status alloc_shared(jxl_shared *s) {
    s->group_dim = MAX_GROUP_DIM;
    while (s->group_dim > MIN_GROUP_DIM && (uint64_t)rows_in(s, 0U) * s->width * 4U > BAND_BUDGET) {
        s->group_dim /= 2U;
    }
    const bool spilled =
        (uint64_t)rows_in(s, 0U) * s->width * 4U > BAND_BUDGET || !table_fits(s->width, s->height, s->group_dim);
    s->group_dim = spilled ? SPILLED_GROUP_DIM : s->group_dim;
    while (!table_fits(s->width, s->height, s->group_dim)) {
        s->group_dim *= 2U;
    }
    s->columns = divide_up(s->width, s->group_dim);
    s->rows = divide_up(s->height, s->group_dim);
    s->dc_groups = divide_up(s->columns, 8U) * divide_up(s->rows, 8U);
    size_t band_bytes = (size_t)rows_in(s, 0U) * s->width * 4U;
    s->band_count = (band_bytes * MAX_BANDS > BAND_BUDGET) ? (uint32_t)(BAND_BUDGET / band_bytes) : MAX_BANDS;
    s->band_count = spilled ? SPILLED_BANDS : (s->band_count == 0U) ? 1U : s->band_count;
    s->band_count = (s->band_count > s->rows) ? s->rows : s->band_count;
    s->sections = calloc((size_t)s->columns * s->rows, sizeof *s->sections);
    bool ok = s->sections != NULL;
    for (uint32_t i = 0; i < s->band_count && !spilled; ++i) {
        s->bands[i].rgba = malloc(band_bytes);
        ok = ok && s->bands[i].rgba != NULL;
    }
    if (spilled) {
        s->strip = malloc((size_t)strip_rows(s) * s->width * 4U);
        ok = ok && s->strip != NULL;
    }
    if (!ok) {
        return ROT_ERR_NO_MEMORY;
    }
    return spilled ? rot_spill_open((uint64_t)band_bytes * s->band_count, &s->spill_fd) : ROT_OK;
}

rot_status rot_jxl_encode(FILE *fp, const rot_jxl_job *job) {
    if (!rot_jxl_fits(job->source->width, job->source->height)) {
        return ROT_ERR_OVERFLOW;
    }
    jxl_shared s = {
        .job = job,
        .fp = fp,
        .width = job->source->width,
        .height = job->source->height,
        .lock = PTHREAD_MUTEX_INITIALIZER,
        .changed = PTHREAD_COND_INITIALIZER,
        .spill_fd = -1,
    };
    s.status = alloc_shared(&s);
    if (s.status == ROT_OK) {
        run_workers(&s);
    }
    if (s.status == ROT_OK) {
        write_front(&s);
        write_ready(&s);
    }
    for (uint32_t i = 0; s.sections != NULL && i < s.columns * s.rows; ++i) {
        free(s.sections[i].data);
    }
    for (uint32_t i = 0; i < s.band_count; ++i) {
        free(s.bands[i].rgba);
    }
    if (s.spill_fd >= 0) {
        close(s.spill_fd);
    }
    free(s.strip);
    free(s.sections);
    pthread_cond_destroy(&s.changed);
    pthread_mutex_destroy(&s.lock);
    return s.status;
}
