#ifndef PPOCR_INFERENCE_H
#define PPOCR_INFERENCE_H

#include <stdbool.h>
#include "assets.h"
#include "serve.h"

typedef struct pp_engine pp_engine;
typedef struct pp_pixels {
    unsigned char *data;
    int width, height;
} pp_pixels;
pp_engine *pp_open(const pp_files *files);
void pp_close(pp_engine *engine);
float *pp_detect(pp_engine *engine, pp_pixels pixels, int width, int height);
char *pp_recognize(pp_engine *engine, pp_pixels pixels, ocr_box box, double *score);
#endif
