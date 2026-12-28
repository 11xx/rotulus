#include "engine/jxl_coder.h"

enum {
    FIRST_COPY = 64, /* above every token of a difference */
    LOG_ALPHABET = 8,
    PLAIN_LOG_ALPHABET = 6, /* without copies */
    PIXELS_AT_ONCE = 1024,
    WORD_SHIFT = 8,
    SAMPLE_PERIOD = 32, /* rows, of which the first few are counted to choose the codes of a large group */
    SAMPLE_ROWS = 8,
    SAMPLED_GROUP = 256 * 1024,
    PREFIX_LOSS = 40, /* prefix codes may cost one part in this many more, for being written and read faster */
};

typedef struct difference_token {
    uint8_t token;
    uint8_t extra_bits;
    uint16_t extra;
} difference_token;

/* A group on its way into the file. Without copies its rows are predicted again whenever they are needed. */
typedef struct predicted_group {
    rot_jxl_coder *c;
    const rot_jxl_group *group;
    uint32_t channels;
    uint32_t levels;
    uint32_t copy_code; /* the code of distances, after those of the channels */
    bool copies;
    size_t steps_end[ROT_JXL_MAX_CHANNELS]; /* in the coder's plan */
    bool prefix;
    uint32_t *words; /* for prefix codes, by level and difference: the length, and above it all the bits */
    difference_token tokens[ROT_JXL_DIFFERENCES];
    rot_jxl_channel channel[ROT_JXL_MAX_CHANNELS];
} predicted_group;

/* Asks into which of the ranges between the thresholds a slope falls, halving them each time. */
static uint32_t add_slope(rot_jxl_tree *tree, const rot_jxl_channel *c, rot_jxl_property property, uint32_t low,
                          uint32_t high, uint32_t level) {
    const uint32_t count = c->threshold_count;
    if (low == high) {
        level += (low < count) ? count - low : low - count;
        if (property == ROT_JXL_LEFT_SLOPE && count > 0U) {
            return add_slope(tree, c, ROT_JXL_UP_SLOPE, 0U, 2U * count, level);
        }
        return rot_jxl_add_leaf(tree, c->prediction.predictor, 0, (uint8_t)(c->number * (2U * count + 1U) + level));
    }
    const uint32_t middle = (low + high) / 2U;
    int32_t threshold = (middle < count) ? -c->thresholds[count - 1U - middle] : c->thresholds[middle - count] - 1;
    uint32_t node = rot_jxl_add_question(tree, property, threshold);
    uint32_t below = add_slope(tree, c, property, low, middle, level);
    uint32_t above = add_slope(tree, c, property, middle + 1U, high, level);
    tree->nodes[node].data.question.below = (uint16_t)below;
    tree->nodes[node].data.question.above = (uint16_t)above;
    return node;
}

static void build_tree(rot_jxl_tree *tree, const rot_jxl_channel *list, uint32_t channels) {
    tree->count = 0;
    uint32_t question = 0;
    for (uint32_t i = 0; i < channels; ++i) {
        if (i + 1U < channels) {
            uint32_t next = rot_jxl_add_question(tree, ROT_JXL_CHANNEL, (int32_t)i);
            if (i > 0U) {
                tree->nodes[question].data.question.above = (uint16_t)next;
            }
            question = next;
        }
        uint32_t channel = add_slope(tree, &list[i], ROT_JXL_LEFT_SLOPE, 0U, 2U * list[i].threshold_count, 0U);
        if (i + 1U < channels) {
            tree->nodes[question].data.question.below = (uint16_t)channel;
        } else {
            tree->nodes[question].data.question.above = (uint16_t)channel;
        }
    }
}

static uint32_t code_count(const predicted_group *p) {
    return p->copy_code + (p->copies ? 1U : 0U);
}

/* Fills the coder's plane with the differences of a channel. */
static void fill_plane(predicted_group *p, uint32_t channel) {
    rot_jxl_coder *c = p->c;
    const size_t width = p->group->width;
    for (uint32_t y = 0; y < p->group->height; ++y) {
        rot_jxl_channel_get(&p->channel[channel], y, c->values + y * width, c->levels + y * width);
    }
    memset(c->values + p->group->height * width, 0, ROT_JXL_PIXEL_PADDING * sizeof *c->values);
}

static void count_literals(const predicted_group *p, uint32_t channel, const uint16_t *values, const uint8_t *levels,
                           uint32_t count) {
    uint32_t (*counts)[ROT_JXL_ANS_ALPHABET] = p->c->counts + channel * p->levels;
    for (uint32_t i = 0; i < count; ++i) {
        counts[levels[i]][p->tokens[values[i]].token] += 1U;
    }
}

static bool count_with_copies(predicted_group *p, uint32_t channel) {
    rot_jxl_coder *c = p->c;
    rot_jxl_plan *plan = &c->plan;
    const size_t first_step = plan->count;
    fill_plane(p, channel);
    const rot_jxl_plane plane = {
        .values = c->values,
        .levels = c->levels,
        .level_count = p->levels,
        .symbols = ROT_JXL_DIFFERENCES,
        .width = p->group->width,
        .height = p->group->height,
        .unit = p->group->width,
    };
    plan->least_cost = 1U;
    if (!rot_jxl_plan_matches(c->matcher, &plane, plan)) {
        return false;
    }
    uint32_t (*counts)[ROT_JXL_ANS_ALPHABET] = c->counts + channel * p->levels;
    uint32_t at = 0;
    p->steps_end[channel] = plan->count;
    for (size_t i = first_step; i < plan->count; ++i) {
        const rot_jxl_step step = plan->steps[i];
        count_literals(p, channel, c->values + at, c->levels + at, step.literals);
        at += step.literals;
        if (step.length != 0U) {
            rot_jxl_token length = rot_jxl_tokenize(rot_jxl_length_config, step.length - ROT_JXL_MIN_MATCH);
            rot_jxl_token distance = rot_jxl_tokenize(rot_jxl_distance_config, step.distance);
            counts[c->levels[at]][FIRST_COPY + length.token] += 1U;
            c->counts[p->copy_code][distance.token] += 1U;
            at += step.length;
        }
    }
    return true;
}

/* Counts this many rows of every period. */
static void count_plain(predicted_group *p, uint32_t rows) {
    memset(p->c->counts, 0, sizeof p->c->counts);
    for (uint32_t i = 0; i < p->channels; ++i) {
        for (uint32_t y = 0; y < p->group->height; ++y) {
            if (y % SAMPLE_PERIOD < rows) {
                uint16_t values[ROT_JXL_GROUP_DIM + ROT_JXL_ROW_PADDING];
                uint8_t levels[ROT_JXL_GROUP_DIM + ROT_JXL_ROW_PADDING];
                rot_jxl_channel_get(&p->channel[i], y, values, levels);
                count_literals(p, i, values, levels, p->group->width);
            }
        }
    }
}

/* Builds prefix codes for what was counted, settles whether they are good enough and returns the bytes they take. */
static uint64_t choose_codes(predicted_group *p) {
    rot_jxl_coder *c = p->c;
    uint64_t prefix = 0;
    uint64_t exact = 0;
    uint64_t raw = 0;
    for (uint32_t i = 0; i < code_count(p); ++i) {
        const uint32_t *counts = c->counts[i];
        uint32_t total = 0;
        rot_jxl_build_code(counts, ROT_JXL_ANS_ALPHABET, c->prefix[i], &c->scratch);
        for (uint32_t s = 0; s < ROT_JXL_ANS_ALPHABET; ++s) {
            total += counts[s];
        }
        for (uint32_t s = 0; s < ROT_JXL_ANS_ALPHABET; ++s) {
            if (counts[s] == 0U) {
                continue;
            }
            prefix += (uint64_t)counts[s] * c->prefix[i][s].len;
            exact += (uint64_t)counts[s] * (rot_jxl_log2_units(total) - rot_jxl_log2_units(counts[s]));
            if (i < p->copy_code && s < FIRST_COPY && s >= 1U << rot_jxl_difference_config.split) {
                uint32_t bits = ((s - (1U << rot_jxl_difference_config.split)) >> rot_jxl_difference_config.msb) +
                                rot_jxl_difference_config.split - rot_jxl_difference_config.msb;
                raw += (uint64_t)counts[s] * bits;
            }
        }
    }
    exact = exact / ROT_JXL_COST_SCALE + raw;
    prefix += raw;
    p->prefix = prefix <= exact + exact / PREFIX_LOSS;
    return (p->prefix ? prefix : exact) / 8U;
}

/*
 * Settles the codes of a group without copies. Prefix codes come from a sample, with a place for every difference that
 * can occur; where they will not do, everything is counted, since the other code is dear for what it did not expect.
 */
static uint64_t choose_plain_codes(predicted_group *p) {
    if (p->group->width * p->group->height >= SAMPLED_GROUP) {
        count_plain(p, SAMPLE_ROWS);
        const uint64_t bytes = choose_codes(p);
        if (p->prefix) {
            const uint32_t tokens = p->tokens[ROT_JXL_DIFFERENCES - 1].token + 1U;
            for (uint32_t i = 0; i < p->copy_code; ++i) {
                for (uint32_t s = 0; s < tokens; ++s) {
                    p->c->counts[i][s] += (p->c->counts[i][s] == 0U) ? 1U : 0U;
                }
                rot_jxl_build_code(p->c->counts[i], ROT_JXL_ANS_ALPHABET, p->c->prefix[i], &p->c->scratch);
            }
            return bytes * (SAMPLE_PERIOD / SAMPLE_ROWS);
        }
    }
    count_plain(p, SAMPLE_PERIOD);
    return choose_codes(p);
}

static bool put_codes(predicted_group *p, rot_jxl_bits *out) {
    rot_jxl_coder *c = p->c;
    const uint32_t codes = code_count(p);
    const uint32_t log_alphabet = p->copies ? LOG_ALPHABET : PLAIN_LOG_ALPHABET;
    if (p->prefix) {
        rot_jxl_listed_code list[ROT_JXL_MAX_CODES];
        for (uint32_t i = 0; i < codes; ++i) {
            list[i] = (rot_jxl_listed_code){
                .freq = c->counts[i],
                .codes = c->prefix[i],
                .symbols = ROT_JXL_ANS_ALPHABET,
                .config = (i == p->copy_code) ? rot_jxl_distance_config : rot_jxl_difference_config,
            };
        }
        return rot_jxl_put_prefix_codes(out, list, codes, &c->scratch);
    }
    if (!rot_jxl_bits_reserve(out, 8U)) {
        return false;
    }
    rot_jxl_put(out, 0U, 1U); /* not prefix codes */
    rot_jxl_put(out, log_alphabet - 5U, 2U);
    for (uint32_t i = 0; i < codes; ++i) {
        const rot_jxl_uint_config config = (i == p->copy_code) ? rot_jxl_distance_config : rot_jxl_difference_config;
        if (!rot_jxl_put_uint_config(out, config, log_alphabet)) {
            return false;
        }
    }
    for (uint32_t i = 0; i < codes; ++i) {
        if (!rot_jxl_put_ans_code(out, c->counts[i], log_alphabet, &c->ans[i])) {
            return false;
        }
    }
    return true;
}

static bool put_front(predicted_group *p, rot_jxl_bits *out) {
    static const rot_jxl_u32 transform_field = {.offset = {6U, 0U, 2U, 10U}, .bits = {0U, 2U, 4U, 6U}};
    rot_jxl_coder *c = p->c;
    const rot_jxl_transform transform = p->channel[0].prediction.transform;
    if (!rot_jxl_bits_reserve(out, 64U)) {
        return false;
    }
    rot_jxl_put_group_header(out, (transform == ROT_JXL_TRANSFORM_NONE) ? 0U : 1U);
    if (transform != ROT_JXL_TRANSFORM_NONE) {
        rot_jxl_put(out, 0U, 7U); /* on the channels from 0 */
        rot_jxl_put_u32(out, &transform_field, (uint32_t)transform);
    }
    build_tree(&c->tree, p->channel, p->channels);
    uint8_t map[ROT_JXL_TREE_NODES];
    uint32_t leaves = 0;
    if (!rot_jxl_put_tree(out, &c->tree, map, &leaves, &c->scratch)) {
        return false;
    }
    if (p->copies) {
        map[leaves++] = (uint8_t)p->copy_code;
        if (!rot_jxl_put_copy_header(out, FIRST_COPY)) {
            return false;
        }
    } else {
        rot_jxl_put(out, 0U, 1U);
    }
    return rot_jxl_put_context_map(out, map, leaves, &c->scratch) && put_codes(p, out);
}

/* Joins the code of every difference with its raw bits, for one channel. */
static void join_words(predicted_group *p, uint32_t channel) {
    for (uint32_t level = 0; level < p->levels; ++level) {
        const rot_prefix_code *codes = p->c->prefix[channel * p->levels + level];
        uint32_t *words = p->words + level * ROT_JXL_DIFFERENCES;
        for (uint32_t v = 0; v < ROT_JXL_DIFFERENCES; ++v) {
            const difference_token t = p->tokens[v];
            const rot_prefix_code code = codes[t.token];
            words[v] = ((uint32_t)t.extra << code.len | code.bits) << WORD_SHIFT | ((uint32_t)code.len + t.extra_bits);
        }
    }
}

/* Writes pixels of a channel from the last to the first. Two of them fit in the bits between flushes. */
static void put_prefix_pixels(const predicted_group *p, rot_jxl_tail *tail, const uint16_t *values,
                              const uint8_t *levels, uint32_t count) {
    const uint32_t *words = p->words;
    rot_jxl_tail t = *tail;
    while (count > 0U) {
        for (uint32_t i = (count % 2U != 0U) ? 1U : 2U; i > 0U; --i) {
            count -= 1U;
            const uint32_t word = words[levels[count] * ROT_JXL_DIFFERENCES + values[count]];
            rot_jxl_tail_add(&t, word >> WORD_SHIFT, word & ((1U << WORD_SHIFT) - 1U));
        }
        rot_jxl_tail_flush(&t);
    }
    *tail = t;
}

static void put_ans_pixels(const predicted_group *p, rot_jxl_tail *tail, uint32_t channel, const uint16_t *values,
                           const uint8_t *levels, uint32_t count) {
    const rot_jxl_ans_code *codes = p->c->ans + channel * p->levels;
    rot_jxl_tail t = *tail;
    while (count > 0U) {
        for (uint32_t i = (count % 2U != 0U) ? 1U : 2U; i > 0U; --i) {
            count -= 1U;
            const difference_token token = p->tokens[values[count]];
            rot_jxl_tail_add_symbol(&t, &codes[levels[count]], token.token, token.extra, token.extra_bits);
        }
        rot_jxl_tail_flush(&t);
    }
    *tail = t;
}

static bool put_literals(const predicted_group *p, rot_jxl_tail *tail, uint32_t channel, const uint16_t *values,
                         const uint8_t *levels, uint32_t count) {
    while (count > 0U) {
        const uint32_t part = (count < PIXELS_AT_ONCE) ? count : PIXELS_AT_ONCE;
        if (!rot_jxl_tail_reserve(tail, part)) {
            return false;
        }
        count -= part;
        if (p->prefix) {
            put_prefix_pixels(p, tail, values + count, levels + count, part);
        } else {
            put_ans_pixels(p, tail, channel, values + count, levels + count, part);
        }
    }
    return true;
}

static bool put_plain(predicted_group *p, rot_jxl_tail *tail, uint32_t channel) {
    for (uint32_t y = p->group->height; y-- > 0U;) {
        uint16_t values[ROT_JXL_GROUP_DIM + ROT_JXL_ROW_PADDING];
        uint8_t levels[ROT_JXL_GROUP_DIM + ROT_JXL_ROW_PADDING];
        rot_jxl_channel_get(&p->channel[channel], y, values, levels);
        if (!put_literals(p, tail, channel, values, levels, p->group->width)) {
            return false;
        }
    }
    return true;
}

static void put_copy_token(const predicted_group *p, rot_jxl_tail *tail, uint32_t code, uint32_t symbol,
                           rot_jxl_token t) {
    if (p->prefix) {
        const rot_prefix_code x = p->c->prefix[code][symbol];
        rot_jxl_tail_add(tail, (uint64_t)t.extra << x.len | x.bits, x.len + t.extra_bits);
    } else {
        rot_jxl_tail_add_symbol(tail, &p->c->ans[code], symbol, t.extra, t.extra_bits);
    }
    rot_jxl_tail_flush(tail);
}

static bool put_with_copies(predicted_group *p, rot_jxl_tail *tail, uint32_t channel) {
    rot_jxl_coder *c = p->c;
    const size_t first_step = (channel > 0U) ? p->steps_end[channel - 1U] : 0U;
    if (channel + 1U < p->channels) {
        fill_plane(p, channel); /* the plane still holds the last channel */
    }
    uint32_t at = p->group->width * p->group->height;
    for (size_t i = p->steps_end[channel]; i-- > first_step;) {
        const rot_jxl_step step = c->plan.steps[i];
        if (step.length != 0U) {
            if (!rot_jxl_tail_reserve(tail, 2U)) {
                return false;
            }
            at -= step.length;
            rot_jxl_token length = rot_jxl_tokenize(rot_jxl_length_config, step.length - ROT_JXL_MIN_MATCH);
            rot_jxl_token distance = rot_jxl_tokenize(rot_jxl_distance_config, step.distance);
            put_copy_token(p, tail, p->copy_code, distance.token, distance);
            put_copy_token(p, tail, channel * p->levels + c->levels[at], FIRST_COPY + length.token, length);
        }
        at -= step.literals;
        if (!put_literals(p, tail, channel, c->values + at, c->levels + at, step.literals)) {
            return false;
        }
    }
    return true;
}

bool rot_jxl_put_predicted(rot_jxl_coder *c, const rot_jxl_group *g, rot_jxl_prediction prediction, rot_jxl_bits *out) {
    predicted_group p = {
        .c = c, .group = g, .channels = g->has_alpha ? 4U : 3U, .copies = prediction.copies, .words = c->words};
    for (uint32_t v = 0; v < ROT_JXL_DIFFERENCES; ++v) {
        rot_jxl_token t = rot_jxl_tokenize(rot_jxl_difference_config, v);
        p.tokens[v] = (difference_token){
            .token = (uint8_t)t.token,
            .extra_bits = (uint8_t)t.extra_bits,
            .extra = (uint16_t)t.extra,
        };
    }
    memset(c->counts, 0, sizeof c->counts);
    c->plan.count = 0;
    for (uint32_t i = 0; i < p.channels; ++i) {
        rot_jxl_channel_open(&p.channel[i], g, prediction, i);
        p.levels = 2U * p.channel[i].threshold_count + 1U;
        p.copy_code = p.channels * p.levels;
        if (p.copies && !count_with_copies(&p, i)) {
            return false;
        }
    }
    const uint64_t bytes = p.copies ? choose_codes(&p) : choose_plain_codes(&p);
    rot_jxl_tail tail;
    if (!put_front(&p, out) || !rot_jxl_tail_start(&tail, out, (size_t)(bytes + bytes / 64U))) {
        return false;
    }
    for (uint32_t i = p.channels; i-- > 0U;) {
        if (p.prefix) {
            join_words(&p, i);
        }
        if (!(p.copies ? put_with_copies(&p, &tail, i) : put_plain(&p, &tail, i))) {
            return false;
        }
    }
    if (!p.prefix) {
        rot_jxl_tail_add_state(&tail);
    }
    if (!rot_jxl_tail_reserve(&tail, 0U)) {
        return false;
    }
    rot_jxl_tail_finish(&tail);
    return true;
}
