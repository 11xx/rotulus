#ifndef ROT_ENGINE_JXL_ANS_H
#define ROT_ENGINE_JXL_ANS_H

#include "engine/jxl_entropy.h"

/* JPEG XL's other entropy code: a symbol costs a fraction of a bit when it is likely, and is written last to first. */
enum {
    ROT_JXL_ANS_LOG_SCALE = 12,
    ROT_JXL_ANS_SCALE = 1 << ROT_JXL_ANS_LOG_SCALE, /* the frequencies of a code add up to this */
    ROT_JXL_ANS_ALPHABET = 256,
    ROT_JXL_ANS_INITIAL = 0x130000,
};

typedef struct rot_jxl_ans_symbol {
    uint64_t reciprocal; /* rounds up, for an exact division of any state */
    uint32_t freq;
    uint32_t first; /* where its places start in the code's list */
} rot_jxl_ans_symbol;

typedef struct rot_jxl_ans_code {
    rot_jxl_ans_symbol symbols[ROT_JXL_ANS_ALPHABET];
    uint16_t places[ROT_JXL_ANS_SCALE]; /* for each symbol, the states it can come from */
} rot_jxl_ans_code;

/*
 * Writes from the end of a stream's memory towards what the stream already holds. Raw bits may be put in the same way,
 * so prefix codes can share the loops that have to run backwards for this code.
 */
typedef struct rot_jxl_tail {
    rot_jxl_bits *out;
    uint8_t *at;
    uint64_t bits;
    uint32_t count; /* below 8 after a flush, and at most 63 before it */
    uint32_t state;
} rot_jxl_tail;

/* Scales counts of up to 1 << log_alphabet symbols, prepares their code and appends its description. */
bool rot_jxl_put_ans_code(rot_jxl_bits *w, const uint32_t *counts, uint32_t log_alphabet, rot_jxl_ans_code *code);

/* Starts behind out, with room for about this many bytes. Until it is finished, out must be left alone. */
bool rot_jxl_tail_start(rot_jxl_tail *t, rot_jxl_bits *out, size_t bytes);

/* Makes room for this many more symbols; false when memory runs out. */
bool rot_jxl_tail_reserve(rot_jxl_tail *t, size_t symbols);

/* Puts raw bits before everything written so far. */
static inline void rot_jxl_tail_add(rot_jxl_tail *t, uint64_t value, uint32_t count) {
    t->bits = t->bits << count | value;
    t->count += count;
}

static inline void rot_jxl_tail_flush(rot_jxl_tail *t) {
    const uint64_t word = t->bits << (63U - t->count) << 1U;
    memcpy(t->at - sizeof word, &word, sizeof word);
    t->at -= t->count >> 3U;
    t->count &= 7U;
}

/* Puts a symbol and the raw bits that follow it, 16 bits more than those at most. */
static inline void rot_jxl_tail_add_symbol(rot_jxl_tail *t, const rot_jxl_ans_code *code, uint32_t symbol,
                                           uint32_t extra, uint32_t extra_bits) {
    const rot_jxl_ans_symbol s = code->symbols[symbol];
    uint32_t state = t->state;
    if (state >> (32 - ROT_JXL_ANS_LOG_SCALE) >= s.freq) {
        rot_jxl_tail_add(t, (uint64_t)extra << 16U | (state & 0xFFFFU), extra_bits + 16U);
        state >>= 16U;
    } else {
        rot_jxl_tail_add(t, extra, extra_bits);
    }
    const uint32_t turns = (uint32_t)((state * s.reciprocal) >> (32 + ROT_JXL_ANS_LOG_SCALE));
    t->state = (turns << ROT_JXL_ANS_LOG_SCALE) + code->places[s.first + state - turns * s.freq];
}

/* Puts the state that a reader of this code begins with. */
void rot_jxl_tail_add_state(rot_jxl_tail *t);

/* Closes the gap between the stream and what was written. */
void rot_jxl_tail_finish(rot_jxl_tail *t);

#endif
