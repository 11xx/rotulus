#ifndef ROT_BENCH_PICTURES_H
#define ROT_BENCH_PICTURES_H

#include <stdint.h>

typedef enum bench_content {
    BENCH_INTERFACE = 0,
    BENCH_TEXT,
    BENCH_DARK,
    BENCH_PHOTO,
    BENCH_TABLE, /* rows that all look alike */
    BENCH_MAP,
} bench_content;

/* A synthetic screen in the BGRX order compositors deliver, owned by the caller; exits on failure. */
uint8_t *bench_picture(bench_content content, uint32_t width, uint32_t height);

#endif
