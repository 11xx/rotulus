#define _GNU_SOURCE
#include "inference.h"

#include <dlfcn.h>
#include <malloc.h>
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <onnxruntime_c_api.h>

struct pp_engine {
    void *lib;
    const OrtApi *api;
    OrtEnv *env;
    OrtSession *det, *rec;
    OrtMemoryInfo *memory;
    char *dict;
    const char **glyphs;
    size_t count;
};

static bool success(pp_engine *e, OrtStatus *status) {
    if (!status) {
        return true;
    }
    e->api->ReleaseStatus(status);
    return false;
}

static bool dictionary(pp_engine *e) {
    const OrtApi *a = e->api;
    OrtModelMetadata *meta = NULL;
    OrtAllocator *allocator = NULL;
    char *value = NULL;
    bool ok = success(e, a->GetAllocatorWithDefaultOptions(&allocator)) &&
              success(e, a->SessionGetModelMetadata(e->rec, &meta)) &&
              success(e, a->ModelMetadataLookupCustomMetadataMap(meta, allocator, "character", &value)) && value;
    if (meta) {
        a->ReleaseModelMetadata(meta);
    }
    if (!ok) {
        return false;
    }
    e->dict = strdup(value);
    allocator->Free(allocator, value);
    if (!e->dict) {
        return false;
    }
    size_t n = 3;
    for (char *p = e->dict; *p; p++) {
        if (*p == '\n') {
            n++;
        }
    }
    e->glyphs = calloc(n, sizeof *e->glyphs);
    if (!e->glyphs) {
        return false;
    }
    e->count = 1;
    char *cursor = e->dict;
    while (cursor && *cursor) {
        e->glyphs[e->count++] = strsep(&cursor, "\n");
    }
    e->glyphs[e->count++] = " ";
    return true;
}

void pp_close(pp_engine *e) {
    if (!e) {
        return;
    }
    const OrtApi *a = e->api;
    if (e->det) {
        a->ReleaseSession(e->det);
    }
    if (e->rec) {
        a->ReleaseSession(e->rec);
    }
    if (e->memory) {
        a->ReleaseMemoryInfo(e->memory);
    }
    if (e->env) {
        a->ReleaseEnv(e->env);
    }
    if (e->lib) {
        dlclose(e->lib);
    }
    free(e->dict);
    free(e->glyphs);
    free(e);
}

typedef struct loading {
    pp_engine *engine;
    const char *model;
    int threads;
    OrtSession *made;
} loading;

static void *create(void *arg) {
    loading *s = arg;
    pp_engine *e = s->engine;
    const OrtApi *a = e->api;
    OrtSessionOptions *options = NULL;
    bool ok = success(e, a->CreateSessionOptions(&options)) &&
              success(e, a->SetIntraOpNumThreads(options, s->threads)) &&
              success(e, a->SetInterOpNumThreads(options, 1)) && success(e, a->DisableCpuMemArena(options)) &&
              /* Idle threads sleep, because waiting in a loop takes the cores that lines are read on. */
              success(e, a->AddSessionConfigEntry(options, "session.intra_op.allow_spinning", "0")) &&
              success(e, a->CreateSession(e->env, s->model, options, &s->made));
    if (options) {
        a->ReleaseSessionOptions(options);
    }
    if (!ok) {
        s->made = NULL;
    }
    return NULL;
}

pp_engine *pp_open(const pp_files *files) {
    pp_engine *e = calloc(1, sizeof *e);
    if (!e) {
        return NULL;
    }
    /* Each run frees and asks for the same large buffers, and fresh pages would have to be cleared again. */
    mallopt(M_MMAP_THRESHOLD, 32 << 20);
    mallopt(M_TRIM_THRESHOLD, 256 << 20);
    mallopt(M_TOP_PAD, 16 << 20);
    e->lib = dlopen(files->runtime, RTLD_LOCAL | RTLD_NOW);
    void *sym = e->lib ? dlsym(e->lib, "OrtGetApiBase") : NULL;
    const OrtApiBase *(*base)(void) = NULL;
    memcpy(&base, &sym, sizeof base);
    const OrtApi *a = base ? base()->GetApi(ORT_API_VERSION) : NULL;
    e->api = a;
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    bool ok = a && success(e, a->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "ppocr", &e->env)) &&
              success(e, a->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &e->memory));
    if (ok) {
        loading det = {.engine = e, .model = files->detection, .threads = cpus >= 16 ? 4 : cpus >= 8 ? 2 : 1};
        /* A line of text is too little work to divide, so lines run beside each other instead. */
        loading rec = {.engine = e, .model = files->recognition, .threads = 1};
        pthread_t thread;
        bool beside = !pthread_create(&thread, NULL, create, &det);
        create(&rec);
        if (beside) {
            pthread_join(thread, NULL);
        } else {
            create(&det);
        }
        e->det = det.made;
        e->rec = rec.made;
        ok = e->det && e->rec && dictionary(e);
    }
    if (!ok) {
        pp_close(e);
        return NULL;
    }
    return e;
}

typedef struct tensor {
    OrtValue *value;
    float *data;
    int64_t shape[4];
} tensor;

static bool run(pp_engine *e, OrtSession *session, float *pixels, int w, int h, tensor *out) {
    const OrtApi *a = e->api;
    OrtValue *input = NULL;
    OrtTensorTypeAndShapeInfo *info = NULL;
    int64_t shape[] = {1, 3, h, w};
    const char *name = "x", *output = "fetch_name_0";
    size_t rank = session == e->det ? 4 : 3;
    void *data = NULL;
    bool ok =
        success(e, a->CreateTensorWithDataAsOrtValue(e->memory, pixels, (size_t)w * (size_t)h * 3 * sizeof *pixels,
                                                     shape, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &input));
    const OrtValue *inputs[] = {input};
    ok = ok && success(e, a->Run(session, NULL, &name, inputs, 1, &output, 1, &out->value)) &&
         success(e, a->GetTensorTypeAndShape(out->value, &info)) &&
         success(e, a->GetDimensions(info, out->shape, rank)) && success(e, a->GetTensorMutableData(out->value, &data));
    out->data = data;
    if (info) {
        a->ReleaseTensorTypeAndShapeInfo(info);
    }
    if (input) {
        a->ReleaseValue(input);
    }
    return ok;
}

static double coord(int pos, int src, int dst) {
    double v = ((double)pos + 0.5) * src / dst - 0.5;
    return v < 0 ? 0 : v > src - 1 ? src - 1 : v;
}

typedef struct sampler {
    int *left;
    double *frac;
    double *rows[2];
    int held[2];
} sampler;

/* One source row at the output width, planar, kept because neighboring output rows share it. */
static const double *sample(sampler *s, pp_pixels pixels, ocr_box b, int w, int y) {
    int slot = y & 1;
    double *out = s->rows[slot];
    if (s->held[slot] == y) {
        return out;
    }
    s->held[slot] = y;
    const unsigned char *row = pixels.data + ((ptrdiff_t)(y - pixels.top) * pixels.width + (b.left - pixels.left)) * 3;
    for (int x = 0; x < w; x++) {
        const unsigned char *p = row + s->left[x] * 3;
        int step = s->left[x] + 1 < b.right - b.left ? 3 : 0;
        double f = s->frac[x];
        for (int k = 0; k < 3; k++) {
            out[k * w + x] = p[k] * (1 - f) + p[k + step] * f;
        }
    }
    return out;
}

static float *resize(pp_pixels pixels, ocr_box b, int w, int h, int stride) {
    size_t plane = (size_t)stride * (size_t)h, columns = (size_t)w;
    float *input = calloc(plane * 3, sizeof *input);
    double *work = malloc(columns * 7 * sizeof *work);
    int *left = malloc(columns * sizeof *left);
    if (!input || !work || !left) {
        free(input);
        free(work);
        free(left);
        return NULL;
    }
    sampler s = {.left = left, .frac = work, .rows = {work + columns, work + columns * 4}, .held = {-1, -1}};
    for (int x = 0; x < w; x++) {
        double sx = coord(x, b.right - b.left, w) + b.left;
        left[x] = (int)sx - b.left;
        s.frac[x] = sx - (int)sx;
    }
    for (int y = 0; y < h; y++) {
        double sy = coord(y, b.bottom - b.top, h) + b.top;
        int top = (int)sy;
        double f = sy - top;
        const double *upper = sample(&s, pixels, b, w, top);
        const double *lower = top + 1 < b.bottom ? sample(&s, pixels, b, w, top + 1) : upper;
        for (size_t k = 0; k < 3; k++) {
            float *out = input + k * plane + (size_t)y * (size_t)stride;
            for (size_t x = 0; x < columns; x++) {
                double v = upper[k * columns + x] * (1 - f) + lower[k * columns + x] * f;
                out[x] = (float)(int)(v + 0.5) / 127.5f - 1.0f;
            }
        }
    }
    free(work);
    free(left);
    return input;
}

static float *window(pp_engine *e, pp_pixels pixels, ocr_box box, int w, int h) {
    float *input = resize(pixels, box, w, h, w);
    tensor out = {0};
    float *map = NULL;
    if (input && run(e, e->det, input, w, h, &out) && out.shape[2] == h && out.shape[3] == w) {
        size_t bytes = (size_t)w * (size_t)h * sizeof *map;
        map = malloc(bytes);
        if (map) {
            memcpy(map, out.data, bytes);
        }
    }
    if (out.value) {
        e->api->ReleaseValue(out.value);
    }
    free(input);
    return map;
}

float *pp_detect(pp_engine *e, pp_pixels pixels, int w, int h) {
    enum { WIDTH = 1536, MARGIN = 64 };
    ocr_box b = {.right = pixels.width, .bottom = pixels.height};
    if (w <= 2048) {
        return window(e, pixels, b, w, h);
    }
    float *map = malloc((size_t)w * (size_t)h * sizeof *map);
    if (!map) {
        return NULL;
    }
    /* Join probabilities before component labeling so a seam cannot divide a line. */
    for (int x = 0; x < w;) {
        int left = x + WIDTH > w ? w - WIDTH : x;
        b.left = left;
        b.right = left + WIDTH;
        float *tile = window(e, pixels, b, WIDTH, h);
        if (!tile) {
            free(map);
            return NULL;
        }
        int first = x ? x + MARGIN : 0;
        int end = left + WIDTH == w ? w : left + WIDTH - MARGIN;
        for (int y = 0; y < h; y++) {
            memcpy(map + y * w + first, tile + y * WIDTH + (first - left), (size_t)(end - first) * sizeof *map);
        }
        free(tile);
        if (end == w) {
            break;
        }
        x = end - MARGIN;
    }
    return map;
}

/* The first of the largest values. Fixed lanes let the compiler use vector registers. */
static size_t largest(const float *v, size_t n) {
    enum { LANES = 16, BLOCK = 256 };
    size_t best = 0, at = 0;
    for (; at + BLOCK <= n; at += BLOCK) {
        float lane[LANES];
        memcpy(lane, v + at, sizeof lane);
        for (size_t i = LANES; i < BLOCK; i += LANES) {
            for (size_t j = 0; j < LANES; j++) {
                float x = v[at + i + j];
                lane[j] = x > lane[j] ? x : lane[j];
            }
        }
        float top = lane[0];
        for (size_t j = 1; j < LANES; j++) {
            top = lane[j] > top ? lane[j] : top;
        }
        if (top > v[best]) {
            best = at;
            while (v[best] != top) {
                best++;
            }
        }
    }
    for (; at < n; at++) {
        if (v[at] > v[best]) {
            best = at;
        }
    }
    return best;
}

static bool decode(pp_engine *e, tensor out, char **text, size_t *len, double *sum, int *count) {
    if (out.shape[2] != (int64_t)e->count) {
        return false;
    }
    size_t previous = 0;
    for (int64_t t = 0; t < out.shape[1]; t++) {
        const float *prob = out.data + t * out.shape[2];
        size_t best = largest(prob, e->count);
        if (best && best != previous) {
            const char *glyph = e->glyphs[best];
            size_t n = strlen(glyph);
            char *data = realloc(*text, *len + n + 1);
            if (!data) {
                return false;
            }
            *text = data;
            memcpy(data + *len, glyph, n + 1);
            *len += n;
            *sum += prob[best];
            (*count)++;
        }
        previous = best;
    }
    return true;
}

static int cut(pp_pixels img, ocr_box b, int limit) {
    int best = limit;
    double lowest = 1e20;
    int gap = 0;
    for (int x = limit; x > limit - (limit - b.left) / 4; x--) {
        double energy = 0;
        for (int y = b.top + 1; y < b.bottom; y++) {
            const unsigned char *p = img.data + ((y - img.top) * img.width + x - img.left) * 3;
            energy += abs(p[1] - p[1 - img.width * 3]);
        }
        if (energy == 0) {
            gap++;
        } else {
            if (gap > 0 && gap <= (b.bottom - b.top) / 8 && x + gap < limit) {
                return x + 1 + gap / 2;
            }
            gap = 0;
        }
        if (energy < lowest) {
            lowest = energy;
            best = x;
        }
    }
    return best;
}

char *pp_recognize(pp_engine *e, pp_pixels pixels, ocr_box box, double *score) {
    char *text = strdup("");
    double sum = 0;
    int count = 0;
    size_t len = 0;
    int height = box.bottom - box.top;
    while (text && box.left < box.right) {
        ocr_box piece = box;
        int limit = box.left + height * 2048 / 48;
        if (limit < box.right) {
            piece.right = cut(pixels, box, limit);
        }
        int width = piece.right - piece.left;
        int stride = width * 48 / height;
        if (stride < 320) {
            stride = 320;
        }
        int w = (width * 48 + height - 1) / height;
        if (w > stride) {
            w = stride;
        }
        float *input = resize(pixels, piece, w, 48, stride);
        tensor out = {0};
        bool ok = input && run(e, e->rec, input, stride, 48, &out) && decode(e, out, &text, &len, &sum, &count);
        if (out.value) {
            e->api->ReleaseValue(out.value);
        }
        free(input);
        if (!ok) {
            free(text);
            return NULL;
        }
        box.left = piece.right;
    }
    *score = count ? fmin(1, sum / count) : 0;
    return text;
}
