#include "engine/jxl_entropy.h"

#include <stdlib.h>

enum {
    CODELEN_SYMBOLS = 18,
    CODELEN_REPEAT = 16, /* repeats the last length that was not zero */
    CODELEN_ZEROS = 17,
    MAX_CODELEN_BITS = 5,
};

static const uint8_t codelen_order[CODELEN_SYMBOLS] = {1, 2, 3, 4, 0, 5, 17, 6, 16, 7, 8, 9, 10, 11, 12, 13, 14, 15};

bool rot_jxl_bits_reserve(rot_jxl_bits *w, size_t bytes) {
    size_t need = w->len + bytes + ROT_JXL_BITS_SLACK;
    if (need <= w->capacity) {
        return true;
    }
    size_t capacity = w->capacity + w->capacity / 2U;
    capacity = (capacity < need) ? need : capacity;
    uint8_t *grown = realloc(w->data, capacity);
    if (grown == NULL) {
        return false;
    }
    w->data = grown;
    w->capacity = capacity;
    return true;
}

void rot_jxl_align(rot_jxl_bits *w) {
    w->count = (w->count + 7U) & ~7U;
    rot_jxl_flush(w);
}

void rot_jxl_put_u32(rot_jxl_bits *w, const rot_jxl_u32 *field, uint32_t value) {
    uint32_t i = 0;
    while (value < field->offset[i] || (uint64_t)value - field->offset[i] >= UINT64_C(1) << field->bits[i]) {
        i += 1U;
        assert(i < 4U);
    }
    rot_jxl_put(w, i | (uint64_t)(value - field->offset[i]) << 2U, 2U + field->bits[i]);
}

static void build(const uint32_t *freq, uint32_t symbols, uint32_t max_bits, rot_prefix_code *codes,
                  rot_jxl_code_scratch *scratch) {
    const rot_prefix_scratch lent = {
        .leaves = scratch->leaves,
        .weight = scratch->weight,
        .parent = scratch->parent,
        .depth = scratch->depth,
    };
    rot_prefix_assign_lengths(freq, symbols, max_bits, codes, lent);
    rot_prefix_assign_bits(codes, symbols);
}

void rot_jxl_build_code(const uint32_t *freq, uint32_t symbols, rot_prefix_code *codes, rot_jxl_code_scratch *scratch) {
    assert(symbols <= ROT_JXL_ALPHABET);
    build(freq, symbols, ROT_JXL_MAX_CODE_BITS, codes, scratch);
}

uint32_t rot_jxl_alphabet_size(const uint32_t *freq, uint32_t symbols) {
    while (symbols > 1U && freq[symbols - 1U] == 0U) {
        symbols -= 1U;
    }
    return symbols;
}

static uint32_t ceil_log2(uint32_t v) {
    return (v <= 1U) ? 0U : 32U - (uint32_t)__builtin_clz(v - 1U);
}

bool rot_jxl_put_uint_config(rot_jxl_bits *w, rot_jxl_uint_config c, uint32_t log_alphabet) {
    if (!rot_jxl_bits_reserve(w, 8U)) {
        return false;
    }
    rot_jxl_put(w, c.split, ceil_log2(log_alphabet + 1U));
    if (c.split != log_alphabet) {
        rot_jxl_put(w, c.msb, ceil_log2(c.split + 1U));
        rot_jxl_put(w, c.lsb, ceil_log2((uint32_t)c.split - c.msb + 1U));
    }
    return true;
}

bool rot_jxl_put_alphabet_size(rot_jxl_bits *w, uint32_t size) {
    if (!rot_jxl_bits_reserve(w, 8U)) {
        return false;
    }
    if (size == 1U) {
        rot_jxl_put(w, 0U, 1U);
        return true;
    }
    uint32_t n = 31U - (uint32_t)__builtin_clz(size - 1U);
    rot_jxl_put(w, 1U | (uint64_t)n << 1U, 5U);
    rot_jxl_put(w, (size - 1U) - (1U << n), n);
    return true;
}

typedef struct codelen_writer {
    rot_jxl_bits *out; /* NULL while counting */
    uint32_t freq[CODELEN_SYMBOLS];
    rot_prefix_code codes[CODELEN_SYMBOLS];
} codelen_writer;

static void put_codelen(codelen_writer *cw, uint32_t symbol, uint32_t extra, uint32_t extra_bits) {
    cw->freq[symbol] += 1U;
    if (cw->out != NULL) {
        rot_jxl_put(cw->out, cw->codes[symbol].bits | (uint64_t)extra << cw->codes[symbol].len,
                    cw->codes[symbol].len + extra_bits);
    }
}

/* Consecutive run symbols of one kind are the digits of one count, most significant first. */
static void put_codelen_run(codelen_writer *cw, uint32_t symbol, uint32_t run) {
    uint32_t digit_bits = (symbol == CODELEN_ZEROS) ? 3U : 2U;
    uint8_t digits[16];
    uint32_t n = 0;
    for (uint32_t left = run - 3U;; --left) {
        digits[n++] = (uint8_t)(left & ((1U << digit_bits) - 1U));
        left >>= digit_bits;
        if (left == 0U) {
            break;
        }
    }
    while (n > 0U) {
        put_codelen(cw, symbol, digits[--n], digit_bits);
    }
}

static void put_codelens(codelen_writer *cw, const rot_prefix_code *codes, uint32_t alphabet) {
    uint32_t previous = 8U;
    for (uint32_t s = 0; s < alphabet;) {
        uint32_t len = codes[s].len;
        uint32_t run = 1;
        while (s + run < alphabet && codes[s + run].len == len) {
            run += 1U;
        }
        s += run;
        if (len != 0U && len != previous) {
            put_codelen(cw, len, 0U, 0U);
            previous = len;
            run -= 1U;
        }
        if (run >= 3U) {
            put_codelen_run(cw, (len == 0U) ? CODELEN_ZEROS : CODELEN_REPEAT, run);
        } else {
            for (; run > 0U; --run) {
                put_codelen(cw, len, 0U, 0U);
            }
        }
    }
}

/* Up to four symbols are listed by number. The code lengths then follow from their order. */
static void put_short_code(rot_jxl_bits *w, const rot_prefix_code *codes, const uint32_t *symbols, uint32_t used,
                           uint32_t alphabet) {
    uint32_t width = 32U - (uint32_t)__builtin_clz(alphabet - 1U);
    rot_jxl_put(w, 1U | (used - 1U) << 2U, 4U);
    uint32_t longest = 0;
    for (uint32_t len = 0; len <= 3U; ++len) {
        for (uint32_t i = 0; i < used; ++i) {
            if (codes[symbols[i]].len == len) {
                rot_jxl_put(w, symbols[i], width);
                longest = len;
            }
        }
    }
    if (used == 4U) {
        rot_jxl_put(w, longest == 3U ? 1U : 0U, 1U);
    }
}

bool rot_jxl_put_code(rot_jxl_bits *w, const uint32_t *freq, const rot_prefix_code *codes, uint32_t alphabet,
                      rot_jxl_code_scratch *scratch) {
    if (alphabet == 1U) {
        return true;
    }
    if (!rot_jxl_bits_reserve(w, 64U + (size_t)alphabet)) {
        return false;
    }
    uint32_t symbols[4];
    uint32_t used = 0;
    for (uint32_t s = 0; s < alphabet; ++s) {
        if (freq[s] != 0U) {
            if (used < 4U) {
                symbols[used] = s;
            }
            used += 1U;
        }
    }
    if (used <= 4U) {
        put_short_code(w, codes, symbols, used, alphabet);
        return true;
    }

    codelen_writer cw = {0};
    put_codelens(&cw, codes, alphabet);
    uint32_t kinds = 0;
    for (uint32_t s = 0; s < CODELEN_SYMBOLS; ++s) {
        kinds += (cw.freq[s] != 0U) ? 1U : 0U;
    }
    static const uint8_t length_bits[MAX_CODELEN_BITS + 1] = {0, 7, 3, 2, 1, 15};
    static const uint8_t length_width[MAX_CODELEN_BITS + 1] = {2, 4, 3, 2, 2, 4};
    build(cw.freq, CODELEN_SYMBOLS, MAX_CODELEN_BITS, cw.codes, scratch);
    uint32_t last = CODELEN_SYMBOLS;
    while (last > 1U && cw.freq[codelen_order[last - 1U]] == 0U) {
        last -= 1U;
    }
    uint32_t skip = 0;
    if (cw.freq[codelen_order[0]] == 0U && cw.freq[codelen_order[1]] == 0U) {
        skip = (cw.freq[codelen_order[2]] == 0U) ? 3U : 2U;
    }
    rot_jxl_put(w, skip, 2U);
    /* A lone kind of length costs no bits per use but is announced with a length, and the list then runs to its end. */
    last = (kinds == 1U) ? CODELEN_SYMBOLS : last;
    for (uint32_t i = skip; i < last; ++i) {
        uint32_t s = codelen_order[i];
        uint32_t len = (kinds == 1U && cw.freq[s] != 0U) ? 3U : cw.codes[s].len;
        rot_jxl_put(w, length_bits[len], length_width[len]);
    }
    cw.out = w;
    put_codelens(&cw, codes, alphabet);
    return true;
}
