#define _GNU_SOURCE
#include "assets.h"
#include "inference.h"
#include "serve.h"
#include "wire.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <png.h>

enum { TILE = 1024, OVERLAP = 128, LIMIT = 2048, MAX_LINES = 24000 };
static pp_engine *engine;
static const char *active;
typedef struct line {
    ocr_box box;
    char *text;
    double score;
} line;

typedef struct job {
    struct job *next;
    pp_pixels pixels;
    ocr_box box;
    int offset;
    char *text;
    double score;
} job;

enum { READERS = 8, WAITING = 256 };

/* Lines are read by several threads while the page is still being searched, and collected in page order. */
typedef struct page {
    line *lines;
    int count;
    bool vertical, uncertain;

    job *first, **end;
    pthread_t threads[READERS];
    int started, readers;

    pthread_mutex_t lock;
    pthread_cond_t wake;
    job *unread;
    int waiting, certain;
    size_t bytes;
    bool closed, failed;
} page;

void ocr_close(void) {
    pp_close(engine);
    engine = NULL;
    active = NULL;
}

static bool load(json_t *offer) {
    const char *variant = wire_string(offer, "variant");
    if (active && !strcmp(active, variant)) {
        return true;
    }
    pp_files f;
    if (!pp_assets(offer, &f)) {
        return false;
    }
    ocr_close();
    engine = pp_open(&f);
    if (engine) {
        active = variant;
    }
    return engine != NULL;
}

static bool is_certain(const job *j) {
    return *j->text && j->score >= 0.5;
}

/* Call with the lock held and a line waiting. Once the page has failed, the rest is only dropped. */
static void read_line(page *p) {
    job *j = p->unread;
    p->unread = j->next;
    p->waiting--;
    bool failed = p->failed;
    pthread_mutex_unlock(&p->lock);
    if (!failed) {
        j->text = pp_recognize(engine, j->pixels, j->box, &j->score);
    }
    free(j->pixels.data);
    j->pixels.data = NULL;
    pthread_mutex_lock(&p->lock);
    if (j->text && is_certain(j)) {
        p->certain++;
        p->bytes += strlen(j->text) + 1;
    }
    p->failed |= !j->text || p->certain > MAX_LINES || p->bytes > WIRE_REPLY / 2;
}

static void *reader(void *arg) {
    page *p = arg;
    pthread_mutex_lock(&p->lock);
    while (p->unread || !p->closed) {
        if (p->unread) {
            read_line(p);
        } else {
            pthread_cond_wait(&p->wake, &p->lock);
        }
    }
    pthread_mutex_unlock(&p->lock);
    return NULL;
}

static bool append(page *p, pp_pixels img, ocr_box b, int offset) {
    if ((b.bottom - b.top) * 2 >= (b.right - b.left) * 3) {
        p->vertical = true;
        return true;
    }
    size_t pitch = (size_t)(b.right - b.left) * 3, rows = (size_t)(b.bottom - b.top);
    job *j = calloc(1, sizeof *j);
    unsigned char *pixels = malloc(pitch * rows);
    if (!j || !pixels) {
        free(j);
        free(pixels);
        return false;
    }
    for (size_t y = 0; y < rows; y++) {
        size_t from = ((size_t)b.top + y) * (size_t)img.width + (size_t)b.left;
        memcpy(pixels + y * pitch, img.data + from * 3, pitch);
    }
    *j =
        (job){.box = b,
              .offset = offset,
              .pixels = {
                  .data = pixels, .width = b.right - b.left, .height = b.bottom - b.top, .left = b.left, .top = b.top}};
    pthread_mutex_lock(&p->lock);
    *p->end = j;
    p->end = &j->next;
    if (!p->unread) {
        p->unread = j;
    }
    p->waiting++;
    if (p->started < p->readers && !pthread_create(&p->threads[p->started], NULL, reader, p)) {
        p->started++;
    }
    pthread_cond_signal(&p->wake);
    while (p->waiting > WAITING) {
        read_line(p);
    }
    bool ok = !p->failed;
    pthread_mutex_unlock(&p->lock);
    return ok;
}

static bool collect(page *p, bool ok) {
    pthread_mutex_lock(&p->lock);
    p->closed = true;
    p->failed |= !ok;
    pthread_cond_broadcast(&p->wake);
    while (p->unread) {
        read_line(p);
    }
    pthread_mutex_unlock(&p->lock);
    for (int i = 0; i < p->started; i++) {
        pthread_join(p->threads[i], NULL);
    }
    ok = !p->failed;
    for (job *j = p->first, *next; j; j = next) {
        next = j->next;
        bool certain = ok && is_certain(j);
        p->uncertain |= ok && !certain;
        if (certain) {
            ocr_box b = j->box;
            b.top += j->offset;
            b.bottom += j->offset;
            p->lines[p->count++] = (line){.box = b, .text = j->text, .score = j->score};
        } else {
            free(j->text);
        }
        free(j);
    }
    return ok;
}

typedef struct bitmap {
    float *map;
    unsigned char *mask;
    int *queue;
    int w, h;
} bitmap;

static ocr_box component(bitmap m, int start) {
    int x = start % m.w, y = start / m.w;
    ocr_box box = {.left = x, .right = x, .top = y, .bottom = y};
    m.mask[start] = 0;
    m.queue[0] = start;
    int n = 1;
    for (int i = 0; i < n; i++) {
        x = m.queue[i] % m.w;
        y = m.queue[i] / m.w;
        if (x < box.left) {
            box.left = x;
        }
        if (x > box.right) {
            box.right = x;
        }
        if (y < box.top) {
            box.top = y;
        }
        if (y > box.bottom) {
            box.bottom = y;
        }
        for (int dy = -1; dy <= 1; dy++) {
            if (y + dy < 0 || y + dy >= m.h) {
                continue;
            }
            for (int dx = -1; dx <= 1; dx++) {
                if (x + dx < 0 || x + dx >= m.w) {
                    continue;
                }
                int j = (y + dy) * m.w + x + dx;
                if (m.mask[j]) {
                    m.mask[j] = 0;
                    m.queue[n++] = j;
                }
            }
        }
    }
    return box;
}

static int scaled(int value, int from, int to) {
    if (value < 0) {
        return 0;
    }
    if (value >= from) {
        return to;
    }
    return (int)nearbyint((double)value * to / from);
}

static bool boxes(bitmap m, pp_pixels img, int offset, bool last, page *p) {
    for (int i = 0; i < m.w * m.h; i++) {
        if (m.map[i] <= 0.3f) {
            continue;
        }
        m.mask[i] = 1;
        if (i % m.w < m.w - 1) {
            m.mask[i + 1] = 1;
        }
        if (i + m.w < m.w * m.h) {
            m.mask[i + m.w] = 1;
            if (i % m.w < m.w - 1) {
                m.mask[i + m.w + 1] = 1;
            }
        }
    }
    for (int i = 0; i < m.w * m.h; i++) {
        if (!m.mask[i]) {
            continue;
        }
        ocr_box b = component(m, i);
        int w = b.right - b.left, h = b.bottom - b.top;
        if (w < 3 || h < 3) {
            continue;
        }
        double score = 0;
        for (int y = b.top; y <= b.bottom; y++) {
            for (int x = b.left; x <= b.right; x++) {
                score += m.map[y * m.w + x];
            }
        }
        if (score < 0.5 * (w + 1) * (h + 1)) {
            continue;
        }
        int pad = (int)round(0.8 * w * h / (w + h));
        b.left = scaled(b.left - pad, m.w, img.width);
        b.right = scaled(b.right + pad, m.w, img.width);
        b.top = scaled(b.top - pad, m.h, img.height);
        b.bottom = scaled(b.bottom + pad, m.h, img.height);
        int center = (b.top + b.bottom) / 2;
        if ((offset && center < OVERLAP / 2) || (!last && center >= TILE - OVERLAP / 2)) {
            continue;
        }
        if (b.bottom - b.top > 3 && b.right - b.left > 3 && !append(p, img, b, offset)) {
            return false;
        }
    }
    return true;
}

static int side(int length, double ratio) {
    int n = (int)nearbyint((int)(length * ratio) / 32.0);
    return (n ? n : 1) * 32;
}

static bool detect(pp_pixels img, int offset, bool last, page *p) {
    int small = img.width < img.height ? img.width : img.height;
    int large = img.width > img.height ? img.width : img.height;
    double ratio = fmin(fmax(1, 736.0 / small), (double)LIMIT / large);
    int w = img.width > LIMIT ? img.width : side(img.width, ratio);
    int h = side(img.height, img.width > LIMIT ? 1 : ratio);
    bitmap m = {.map = pp_detect(engine, img, w, h),
                .mask = calloc((size_t)(w * h), 1),
                .queue = malloc((size_t)(w * h) * sizeof(int)),
                .w = w,
                .h = h};
    bool ok = m.map && m.mask && m.queue && boxes(m, img, offset, last, p);
    free(m.queue);
    free(m.mask);
    free(m.map);
    return ok;
}

static __attribute__((noinline)) bool decode_tiles(ocr_input in, page *p, png_structp png, png_infop info, FILE *file,
                                                   unsigned char *pixels) {
    png_init_io(png, file);
    png_set_user_limits(png, (png_uint_32)in.width, (png_uint_32)in.height);
    png_read_info(png, info);
    if (png_get_interlace_type(png, info) != PNG_INTERLACE_NONE ||
        png_get_image_width(png, info) != (unsigned)in.width ||
        png_get_image_height(png, info) != (unsigned)in.height) {
        return false;
    }
    png_set_expand(png);
    png_set_strip_16(png);
    png_set_gray_to_rgb(png);
    png_color_16 white = {.red = 255, .green = 255, .blue = 255, .gray = 255};
    png_set_background(png, &white, PNG_BACKGROUND_GAMMA_SCREEN, 0, 1);
    png_set_bgr(png);
    png_read_update_info(png, info);
    size_t pitch = (size_t)in.width * 3;
    if (png_get_rowbytes(png, info) != pitch) {
        return false;
    }
    for (int y = 0; y < in.height; y += TILE - OVERLAP) {
        int rows = in.height - y;
        if (rows > TILE) {
            rows = TILE;
        }
        bool last = y + rows == in.height;
        if (y) {
            memmove(pixels, pixels + pitch * (TILE - OVERLAP), pitch * OVERLAP);
        }
        for (int row = y ? OVERLAP : 0; row < rows; row++) {
            png_read_row(png, pixels + pitch * (size_t)row, NULL);
        }
        pp_pixels img = {.data = pixels, .width = in.width, .height = rows};
        if (!detect(img, y, last, p)) {
            return false;
        }
        if (last) {
            break;
        }
    }
    png_read_end(png, NULL);
    return true;
}

static bool read_tiles(ocr_input in, page *p, png_structp png, png_infop info, FILE *file, unsigned char *pixels) {
    if (setjmp(png_jmpbuf(png))) {
        return false;
    }
    return decode_tiles(in, p, png, info, file, pixels);
}

static bool read_png(ocr_input in, page *p) {
    FILE *file = fopen(in.path, "rb");
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png ? png_create_info_struct(png) : NULL;
    unsigned char *pixels = malloc((size_t)in.width * 3 * TILE);
    bool ok = file && info && pixels && read_tiles(in, p, png, info, file, pixels);
    free(pixels);
    png_destroy_read_struct(&png, &info, NULL);
    if (file) {
        fclose(file);
    }
    return ok;
}

static int horizontal(const void *a, const void *b) {
    const line *x = a, *y = b;
    return x->box.left - y->box.left;
}

static int vertical(const void *a, const void *b) {
    const line *x = a, *y = b;
    int diff = x->box.top - y->box.top;
    return diff ? diff : horizontal(a, b);
}

static void order(page *p) {
    qsort(p->lines, (size_t)p->count, sizeof(line), horizontal);
    int gap = 0, split = 0, right = 0, height = 0;
    for (int i = 0; i < p->count; i++) {
        ocr_box b = p->lines[i].box;
        if (i >= 2 && p->count - i >= 2 && b.left - right > gap) {
            gap = b.left - right;
            split = i;
        }
        if (right < b.right) {
            right = b.right;
        }
        height += b.bottom - b.top;
    }
    if (gap * p->count < height) {
        split = 0;
    }
    qsort(p->lines, (size_t)split, sizeof(line), vertical);
    qsort(p->lines + split, (size_t)(p->count - split), sizeof(line), vertical);
}

static bool publish(page *p, json_t *result) {
    order(p);
    char *text = calloc(p->bytes + 1, 1);
    if (!text) {
        return false;
    }
    size_t len = 0;
    for (int i = 0; i < p->count; i++) {
        line l = p->lines[i];
        if (i) {
            text[len++] = '\n';
        }
        size_t n = strlen(l.text);
        memcpy(text + len, l.text, n);
        json_t *span = ocr_span("line", len, len + n, l.box, l.score);
        json_object_set_new(span, "direction", json_string("ltr"));
        json_array_append_new(json_object_get(result, "spans"), span);
        len += n;
    }
    json_t *warnings = json_object_get(result, "warnings");
    if (p->vertical) {
        json_array_append_new(warnings, json_string("vertical-text-unsupported"));
    }
    if (p->uncertain) {
        json_array_append_new(warnings, json_string("low-confidence"));
    }
    bool ok = !json_object_set_new(result, "text", json_stringn(text, len));
    free(text);
    return ok;
}

const char *ocr_read(ocr_input in, json_t *result) {
    ocr_progress(in, "loading");
    if (!load(in.offer)) {
        return "not-enabled";
    }
    ocr_progress(in, "recognizing");
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    page p = {.lines = calloc(MAX_LINES, sizeof(line)),
              .readers = cpus >= 2 * READERS ? READERS : (int)(cpus / 2),
              .lock = PTHREAD_MUTEX_INITIALIZER,
              .wake = PTHREAD_COND_INITIALIZER};
    p.end = &p.first;
    bool ok = collect(&p, p.lines && read_png(in, &p)) && publish(&p, result);
    for (int i = 0; i < p.count; i++) {
        free(p.lines[i].text);
    }
    free(p.lines);
    return ok ? NULL : "unsupported-input";
}
