#include "engine/jxl_ans.h"

#include <stdlib.h>

enum {
    LOG_RUN = 13, /* in place of a logarithm: repeats the frequency before it */
    MIN_RUN = 4,
    MIN_ALPHABET = 3,
    SYMBOL_BYTES = 5, /* at most, with its raw bits */
    GAP = 24, /* words are stored whole, so the two ends of a stream must not meet */
};

/* The code of each logarithm of a frequency, rounded down and plus one; 0 is a symbol that never comes. */
static const rot_prefix_code log_codes[LOG_RUN + 1] = {
    {17U, 5U}, {11U, 4U}, {15U, 4U}, {3U, 4U}, {9U, 4U},  {7U, 4U}, {4U, 3U},
    {2U, 3U},  {5U, 3U},  {6U, 3U},  {0U, 3U}, {33U, 6U}, {1U, 7U}, {65U, 7U},
};

static uint32_t floor_log2(uint32_t v) {
    return 31U - (uint32_t)__builtin_clz(v);
}

static void put_small(rot_jxl_bits *w, uint32_t value) {
    if (value == 0U) {
        rot_jxl_put(w, 0U, 1U);
        return;
    }
    uint32_t n = floor_log2(value);
    rot_jxl_put(w, 1U | n << 1U | (uint64_t)(value - (1U << n)) << 4U, 4U + n);
}

static uint32_t most_frequent(const uint32_t *freq, uint32_t symbols) {
    uint32_t best = 0;
    for (uint32_t s = 1; s < symbols; ++s) {
        best = (freq[s] > freq[best]) ? s : best;
    }
    return best;
}

/* Every symbol that occurs keeps a frequency of at least one; the most frequent ones pay for it. */
static void scale_counts(const uint32_t *counts, uint32_t symbols, uint32_t *freq) {
    uint64_t total = 0;
    for (uint32_t s = 0; s < symbols; ++s) {
        total += counts[s];
    }
    if (total == 0U) {
        freq[0] = ROT_JXL_ANS_SCALE;
        return;
    }
    uint32_t sum = 0;
    for (uint32_t s = 0; s < symbols; ++s) {
        uint32_t scaled = (uint32_t)(((uint64_t)counts[s] * ROT_JXL_ANS_SCALE + total / 2U) / total);
        freq[s] = (counts[s] != 0U && scaled == 0U) ? 1U : scaled;
        sum += freq[s];
    }
    if (sum < ROT_JXL_ANS_SCALE) {
        freq[most_frequent(freq, symbols)] += ROT_JXL_ANS_SCALE - sum;
    }
    for (; sum > ROT_JXL_ANS_SCALE; --sum) {
        freq[most_frequent(freq, symbols)] -= 1U;
    }
}

static void put_frequencies(rot_jxl_bits *w, const uint32_t *freq, uint32_t symbols) {
    uint32_t used = 0;
    uint32_t lone = 0;
    uint32_t alphabet = MIN_ALPHABET;
    for (uint32_t s = 0; s < symbols; ++s) {
        if (freq[s] != 0U) {
            used += 1U;
            lone = s;
            alphabet = (s >= alphabet) ? s + 1U : alphabet;
        }
    }
    if (used == 1U) {
        rot_jxl_put(w, 1U, 2U);
        put_small(w, lone);
        return;
    }
    rot_jxl_put(w, 0U, 2U); /* neither a short list nor all alike */
    rot_jxl_put(w, 7U | 6U << 3U, 6U); /* frequencies are exact */
    put_small(w, alphabet - MIN_ALPHABET);
    uint32_t implied = 0; /* the first of the largest logarithms, whose frequency is what the others leave */
    for (uint32_t s = 1; s < alphabet; ++s) {
        if (freq[s] != 0U && (freq[implied] == 0U || floor_log2(freq[s]) > floor_log2(freq[implied]))) {
            implied = s;
        }
    }
    for (uint32_t s = 0; s < alphabet; ++s) {
        rot_prefix_code code = log_codes[(freq[s] == 0U) ? 0U : floor_log2(freq[s]) + 1U];
        rot_jxl_put(w, code.bits, code.len);
        uint32_t run = 0;
        while (freq[s] == 0U && s + run + 1U < alphabet && freq[s + run + 1U] == 0U) {
            run += 1U;
        }
        if (run >= MIN_RUN) {
            rot_jxl_put(w, log_codes[LOG_RUN].bits, log_codes[LOG_RUN].len);
            put_small(w, run - MIN_RUN);
            s += run;
        }
    }
    for (uint32_t s = 0; s < alphabet; ++s) {
        if (freq[s] > 1U && s != implied) {
            uint32_t n = floor_log2(freq[s]);
            rot_jxl_put(w, freq[s] - (1U << n), n);
        }
    }
}

/*
 * Shares the states out as the format prescribes: each symbol starts in a slot of its own, and what does not fit goes
 * to slots with room, the last such symbol and the last such slot first.
 */
static void share_places(const uint32_t *freq, uint32_t log_alphabet, rot_jxl_ans_code *code) {
    const uint32_t slots = 1U << log_alphabet;
    const uint32_t slot_size = ROT_JXL_ANS_SCALE >> log_alphabet;
    uint32_t left[ROT_JXL_ANS_ALPHABET];
    uint16_t guest[ROT_JXL_ANS_ALPHABET] = {0};
    uint32_t guest_first[ROT_JXL_ANS_ALPHABET] = {0};
    uint16_t roomy[ROT_JXL_ANS_ALPHABET];
    uint16_t crowded[ROT_JXL_ANS_ALPHABET];
    uint32_t roomy_count = 0;
    uint32_t crowded_count = 0;
    for (uint32_t s = 0; s < slots; ++s) {
        left[s] = freq[s];
        if (freq[s] == ROT_JXL_ANS_SCALE) {
            for (uint32_t i = 0; i < ROT_JXL_ANS_SCALE; ++i) {
                code->places[i] = (uint16_t)i;
            }
            return;
        }
        if (freq[s] > slot_size) {
            crowded[crowded_count++] = (uint16_t)s;
        } else if (freq[s] < slot_size) {
            roomy[roomy_count++] = (uint16_t)s;
        }
    }
    while (crowded_count > 0U) {
        uint16_t from = crowded[--crowded_count];
        uint16_t to = roomy[--roomy_count];
        left[from] -= slot_size - left[to];
        guest[to] = from;
        guest_first[to] = left[from];
        if (left[from] < slot_size) {
            roomy[roomy_count++] = from;
        } else if (left[from] > slot_size) {
            crowded[crowded_count++] = from;
        }
    }
    for (uint32_t s = 0; s < slots; ++s) {
        for (uint32_t i = 0; i < slot_size; ++i) {
            uint32_t place = s * slot_size + i;
            bool own = i < left[s];
            uint32_t symbol = own ? s : guest[s];
            uint32_t offset = own ? i : guest_first[s] + i - left[s];
            code->places[code->symbols[symbol].first + offset] = (uint16_t)place;
        }
    }
}

bool rot_jxl_put_ans_code(rot_jxl_bits *w, const uint32_t *counts, uint32_t log_alphabet, rot_jxl_ans_code *code) {
    const uint32_t symbols = 1U << log_alphabet;
    uint32_t freq[ROT_JXL_ANS_ALPHABET] = {0};
    if (!rot_jxl_bits_reserve(w, 64U + (size_t)symbols * 4U)) {
        return false;
    }
    scale_counts(counts, symbols, freq);
    put_frequencies(w, freq, symbols);
    uint32_t first = 0;
    for (uint32_t s = 0; s < symbols; ++s) {
        code->symbols[s] = (rot_jxl_ans_symbol){.freq = freq[s], .first = first};
        if (freq[s] != 0U) {
            code->symbols[s].reciprocal = ((UINT64_C(1) << (32 + ROT_JXL_ANS_LOG_SCALE)) + freq[s] - 1U) / freq[s];
        }
        first += freq[s];
    }
    share_places(freq, log_alphabet, code);
    return true;
}

bool rot_jxl_tail_start(rot_jxl_tail *t, rot_jxl_bits *out, size_t bytes) {
    if (!rot_jxl_bits_reserve(out, bytes + 2U * GAP)) {
        return false;
    }
    *t = (rot_jxl_tail){.out = out, .at = out->data + out->capacity, .state = ROT_JXL_ANS_INITIAL};
    return true;
}

bool rot_jxl_tail_reserve(rot_jxl_tail *t, size_t symbols) {
    rot_jxl_bits *out = t->out;
    const size_t need = symbols * SYMBOL_BYTES + GAP;
    if ((size_t)(t->at - out->data) >= out->len + need) {
        return true;
    }
    const size_t used = out->capacity - (size_t)(t->at - out->data);
    const size_t capacity = out->len + used + used / 4U + need;
    uint8_t *grown = malloc(capacity);
    if (grown == NULL) {
        return false;
    }
    memcpy(grown, out->data, out->len);
    memcpy(grown + capacity - used, t->at, used);
    free(out->data);
    out->data = grown;
    out->capacity = capacity;
    t->at = grown + capacity - used;
    return true;
}

void rot_jxl_tail_add_state(rot_jxl_tail *t) {
    rot_jxl_tail_flush(t);
    rot_jxl_tail_add(t, t->state, 32U);
    rot_jxl_tail_flush(t);
}

void rot_jxl_tail_finish(rot_jxl_tail *t) {
    rot_jxl_bits *out = t->out;
    const uint8_t *from = t->at;
    const uint8_t *end = out->data + out->capacity;
    assert(from >= out->data + out->len + GAP);
    rot_jxl_put(out, t->bits & ((1U << t->count) - 1U), t->count);
    for (; end - from >= 4; from += 4) {
        uint32_t word;
        memcpy(&word, from, sizeof word);
        rot_jxl_put(out, word, 32U);
    }
    for (; from < end; ++from) {
        rot_jxl_put(out, *from, 8U);
    }
}
