#ifndef ROT_ENGINE_JXL_ENCODE_H
#define ROT_ENGINE_JXL_ENCODE_H

#include <stdio.h>

#include "engine/writer.h"

typedef struct rot_jxl_job {
    const rot_row_source *source; /* read by one thread at a time, from top to bottom */
    rot_cancel_fn cancelled;
    void *cancel_ctx;
} rot_jxl_job;

/* True if the format, and the readers in use, can hold a picture of this size. */
bool rot_jxl_fits(uint32_t width, uint32_t height);

/*
 * Writes a complete lossless JPEG XL file to an empty stream that can seek. Large pictures are coded on threads. Rows
 * wait in a spill file when the least that the format codes together, 128 of them, is too wide for memory, or when
 * groups that small would be too many.
 */
rot_status rot_jxl_encode(FILE *fp, const rot_jxl_job *job);

#endif
