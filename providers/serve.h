#ifndef OCR_SERVE_H
#define OCR_SERVE_H
#include <stdbool.h>
#include <jansson.h>

typedef struct ocr_input {
    const char *path;
    int width, height;
    json_t *languages;
    json_t *offer;
    json_t *id;
} ocr_input;

typedef struct ocr_box {
    int left, top, right, bottom;
} ocr_box;

json_t *ocr_manifest(const char *path);
json_t *ocr_status(json_t *offer, bool enable);
const char *ocr_read(ocr_input input, json_t *result);
void ocr_close(void);
void ocr_progress(ocr_input input, const char *stage);
void ocr_emit(json_t *owned);
json_t *ocr_span(const char *kind, size_t start, size_t end, ocr_box box, double confidence);
#endif
