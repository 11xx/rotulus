#ifndef ROT_ENGINE_JXL_ENTROPY_H
#define ROT_ENGINE_JXL_ENTROPY_H

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "engine/prefix_code.h"

/* The entropy-coded parts of a JPEG XL codestream: least significant bit first, prefix codes of up to 15 bits. */
enum {
    ROT_JXL_MAX_CODE_BITS = ROT_PREFIX_MAX_BITS,
    ROT_JXL_ALPHABET = 1 << ROT_JXL_MAX_CODE_BITS,
    ROT_JXL_BITS_SLACK = 16,
};

/* Memory grows only in rot_jxl_bits_reserve; the put functions rely on it. */
typedef struct rot_jxl_bits {
    uint8_t *data;
    size_t len;
    size_t capacity;
    uint64_t bits;
    uint32_t count;
} rot_jxl_bits;

/* How a value becomes a token and raw bits: values below 1 << split are tokens of their own. */
typedef struct rot_jxl_uint_config {
    uint8_t split;
    uint8_t msb;
    uint8_t lsb;
} rot_jxl_uint_config;

typedef struct rot_jxl_token {
    uint32_t token;
    uint32_t extra;
    uint32_t extra_bits;
} rot_jxl_token;

/* Working memory for building one code. */
typedef struct rot_jxl_code_scratch {
    uint64_t leaves[ROT_JXL_ALPHABET];
    uint64_t weight[ROT_JXL_ALPHABET];
    uint16_t parent[2 * ROT_JXL_ALPHABET];
    uint16_t depth[2 * ROT_JXL_ALPHABET];
} rot_jxl_code_scratch;

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "words are compared and packed as little endian");

/* Makes room for this many more bytes of output; false when memory runs out, which leaves the output as it was. */
bool rot_jxl_bits_reserve(rot_jxl_bits *w, size_t bytes);

/* Moves whole bytes out. At most 7 bits stay behind, so up to 57 may be added before the next flush. */
static inline void rot_jxl_flush(rot_jxl_bits *w) {
    memcpy(w->data + w->len, &w->bits, sizeof w->bits);
    w->len += w->count >> 3U;
    w->bits >>= w->count & ~7U;
    w->count &= 7U;
}

static inline void rot_jxl_add(rot_jxl_bits *w, uint64_t value, uint32_t count) {
    w->bits |= value << w->count;
    w->count += count;
}

static inline void rot_jxl_put(rot_jxl_bits *w, uint64_t value, uint32_t count) {
    rot_jxl_add(w, value, count);
    rot_jxl_flush(w);
}

void rot_jxl_align(rot_jxl_bits *w);

/* The format's four-way integer field: a selector of two bits, then the value less an offset in a chosen width. */
typedef struct rot_jxl_u32 {
    uint32_t offset[4];
    uint8_t bits[4];
} rot_jxl_u32;

void rot_jxl_put_u32(rot_jxl_bits *w, const rot_jxl_u32 *field, uint32_t value);

static inline uint32_t rot_jxl_pack_signed(int32_t v) {
    return ((uint32_t)v << 1U) ^ (uint32_t)(v >> 31);
}

static inline rot_jxl_token rot_jxl_tokenize(rot_jxl_uint_config c, uint32_t value) {
    if (value >> c.split == 0U) {
        return (rot_jxl_token){.token = value};
    }
    uint32_t n = 31U - (uint32_t)__builtin_clz(value);
    uint32_t extra_bits = n - c.msb - c.lsb;
    uint32_t top = (value >> (n - c.msb)) & ((1U << c.msb) - 1U);
    return (rot_jxl_token){
        .token = (1U << c.split) + ((n - c.split) << (c.msb + c.lsb)) + (top << c.lsb) + (value & ((1U << c.lsb) - 1U)),
        .extra = (value >> c.lsb) & ((1U << extra_bits) - 1U),
        .extra_bits = extra_bits,
    };
}

/* Lengths and bits of an optimal code of at most 15 bits. A lone used symbol gets a code of no bits. */
void rot_jxl_build_code(const uint32_t *freq, uint32_t symbols, rot_prefix_code *codes, rot_jxl_code_scratch *scratch);

/* The number of symbols a code must announce: one more than the last used one, and at least one. */
uint32_t rot_jxl_alphabet_size(const uint32_t *freq, uint32_t symbols);

/* Each writer below reserves its own room and returns false when memory runs out. */
bool rot_jxl_put_uint_config(rot_jxl_bits *w, rot_jxl_uint_config c, uint32_t log_alphabet);
bool rot_jxl_put_alphabet_size(rot_jxl_bits *w, uint32_t size);
bool rot_jxl_put_code(rot_jxl_bits *w, const uint32_t *freq, const rot_prefix_code *codes, uint32_t alphabet,
                      rot_jxl_code_scratch *scratch);

#endif
