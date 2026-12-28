#ifndef ROT_BENCH_H
#define ROT_BENCH_H

#include <stddef.h>
#include <stdint.h>

/*
 * A benchmark is a table of rows that compare.py asks for one at a time, so that two builds alternate sample by
 * sample. A row is prepared once, when it is first asked for. Every sample then runs in a fresh child process, as a
 * capture does. A run returns the bytes it produced.
 */
typedef struct bench_row {
    const char *name;
    void (*prepare)(void *context);
    uint64_t (*run)(void *context);
    void *context;
    uint32_t units; /* times and counts are given for one of this many, 0 for the whole run */
} bench_row;

int bench_serve(const bench_row *rows, size_t count);

#endif
