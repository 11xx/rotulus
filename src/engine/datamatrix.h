#ifndef ROT_ENGINE_DATAMATRIX_H
#define ROT_ENGINE_DATAMATRIX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Native ECC 200 Data Matrix encoder and exact verifier (ISO/IEC 16022).
 * Supports square symbols from 10x10 to 26x26 (1x1 data region) and 32x32 (2x2 regions),
 * ASCII encodation with digit-pair packing, and Reed-Solomon over GF(256) poly 301.
 */

enum {
    ROT_DM_MAX_DIM = 32,
    ROT_DM_MAX_MODULES = ROT_DM_MAX_DIM * ROT_DM_MAX_DIM,
};

typedef struct rot_dm_symbol {
    uint8_t rows;
    uint8_t cols;
    uint8_t modules[ROT_DM_MAX_MODULES]; /* row-major, 1 = dark, 0 = light */
} rot_dm_symbol;

/* Encodes data[0..len-1] into the smallest supported square ECC 200 symbol. */
bool rot_dm_encode(const char *data, size_t len, rot_dm_symbol *out);

/* Decodes an exact symbol, verifying finder/clock tracks, padding and RS check words. */
bool rot_dm_decode(const rot_dm_symbol *symbol, char *out, size_t capacity, size_t *out_len);

static inline uint8_t rot_dm_get(const rot_dm_symbol *symbol, uint8_t row, uint8_t col) {
    return symbol->modules[(size_t)row * symbol->cols + col];
}

#endif
