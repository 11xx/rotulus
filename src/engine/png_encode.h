#ifndef ROT_ENGINE_PNG_ENCODE_H
#define ROT_ENGINE_PNG_ENCODE_H

#include <stdio.h>

#include "engine/writer.h"

typedef struct rot_png_job {
    const rot_row_source *source; /* read by one thread at a time, from top to bottom */
    uint32_t y0;
    uint32_t height;
    bool composite_white; /* blend alpha over white instead of storing it */
    rot_cancel_fn cancelled;
    void *cancel_ctx;
} rot_png_job;

/* Writes a complete lossless PNG at the stream's position. Tall and large pictures are coded on several threads. */
rot_status rot_png_encode(FILE *fp, const rot_png_job *job);

#endif
