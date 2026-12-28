#ifndef ROT_ENGINE_PREFIX_CODE_H
#define ROT_ENGINE_PREFIX_CODE_H

#include <stdint.h>

/* Prefix codes of limited length, as deflate and JPEG XL number them. */
enum {
    ROT_PREFIX_MAX_BITS = 15,
};

typedef struct rot_prefix_code {
    uint16_t bits; /* the first one lowest */
    uint16_t len;
} rot_prefix_code;

/* Memory that the caller lends for building a code: this many entries for each symbol. */
typedef struct rot_prefix_scratch {
    uint64_t *leaves; /* one */
    uint64_t *weight; /* one */
    uint16_t *parent; /* two */
    uint16_t *depth; /* two */
} rot_prefix_scratch;

/*
 * Gives each of up to 65536 symbols the length of its code, 0 where it never occurs. max_bits must leave room for all
 * that occur. When fewer than two do, all lengths are 0.
 */
void rot_prefix_assign_lengths(const uint32_t *freq, uint32_t symbols, uint32_t max_bits, rot_prefix_code *codes,
                               rot_prefix_scratch scratch);

/* Numbers the codes from their lengths. */
void rot_prefix_assign_bits(rot_prefix_code *codes, uint32_t symbols);

#endif
