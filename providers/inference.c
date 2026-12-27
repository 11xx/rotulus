#define _GNU_SOURCE
#include "inference.h"

#include <dlfcn.h>
#include <math.h>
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

pp_engine *pp_open(const pp_files *files) {
    pp_engine *e = calloc(1, sizeof *e);
    if (!e) {
        return NULL;
    }
    e->lib = dlopen(files->runtime, RTLD_LOCAL | RTLD_NOW);
    void *sym = e->lib ? dlsym(e->lib, "OrtGetApiBase") : NULL;
    const OrtApiBase *(*base)(void) = NULL;
    memcpy(&base, &sym, sizeof base);
    const OrtApi *a = base ? base()->GetApi(ORT_API_VERSION) : NULL;
    e->api = a;
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    int threads = cpus >= 16 ? 4 : cpus >= 8 ? 2 : 1;
    OrtSessionOptions *options = NULL;
    bool ok = a && success(e, a->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "ppocr", &e->env)) &&
              success(e, a->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &e->memory)) &&
              success(e, a->CreateSessionOptions(&options)) && success(e, a->SetIntraOpNumThreads(options, threads)) &&
              success(e, a->SetInterOpNumThreads(options, 1)) && success(e, a->DisableCpuMemArena(options)) &&
              success(e, a->CreateSession(e->env, files->detection, options, &e->det)) &&
              success(e, a->CreateSession(e->env, files->recognition, options, &e->rec)) && dictionary(e);
    if (options) {
        a->ReleaseSessionOptions(options);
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

static float *resize(pp_pixels pixels, ocr_box b, int w, int h, int stride) {
    size_t plane = (size_t)stride * (size_t)h;
    float *input = calloc(plane * 3, sizeof *input);
    if (!input) {
        return NULL;
    }
    int pitch = pixels.width * 3;
    for (int y = 0; y < h; y++) {
        double sy = coord(y, b.bottom - b.top, h) + b.top;
        int top = (int)sy;
        double fy = sy - top;
        for (int x = 0; x < w; x++) {
            double sx = coord(x, b.right - b.left, w) + b.left;
            int left = (int)sx;
            double fx = sx - left;
            const unsigned char *row = pixels.data + top * pitch + left * 3;
            const unsigned char *lower = top + 1 < b.bottom ? row + pitch : row;
            int step = left + 1 < b.right ? 3 : 0;
            for (int k = 0; k < 3; k++) {
                double v = (row[k] * (1 - fx) + row[k + step] * fx) * (1 - fy) +
                           (lower[k] * (1 - fx) + lower[k + step] * fx) * fy;
                input[(size_t)k * plane + (size_t)(y * stride + x)] = (float)round(v) / 127.5f - 1.0f;
            }
        }
    }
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

static bool decode(pp_engine *e, tensor out, char **text, size_t *len, double *sum, int *count) {
    if (out.shape[2] != (int64_t)e->count) {
        return false;
    }
    size_t previous = 0;
    for (int64_t t = 0; t < out.shape[1]; t++) {
        const float *prob = out.data + t * out.shape[2];
        size_t best = 0;
        for (size_t i = 1; i < e->count; i++) {
            if (prob[i] > prob[best]) {
                best = i;
            }
        }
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
            const unsigned char *p = img.data + (y * img.width + x) * 3;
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
