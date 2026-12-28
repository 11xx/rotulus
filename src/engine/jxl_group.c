#include "engine/jxl_group.h"

#include <stdlib.h>
#include <string.h>

#include "engine/jxl_coder.h"

enum {
    PALETTE_TOKENS = 32,
    CODES = 3,
    FEW_COLOURS = 256, /* always worth a palette */
    PALETTE_COLOUR_BITS = 14,
};

static const rot_jxl_uint_config plain_config = {.split = ROT_JXL_MAX_CODE_BITS};
static const rot_jxl_uint_config palette_config = {.split = 4, .msb = 1, .lsb = 0};

rot_jxl_coder *rot_jxl_coder_open(void) {
    rot_jxl_coder *c = malloc(sizeof *c);
    if (c == NULL) {
        return NULL;
    }
    c->plan.steps = NULL;
    c->plan.capacity = 0;
    c->matcher = rot_jxl_matcher_open();
    if (c->matcher == NULL) {
        free(c);
        return NULL;
    }
    return c;
}

void rot_jxl_coder_close(rot_jxl_coder *c) {
    if (c == NULL) {
        return;
    }
    rot_jxl_matcher_close(c->matcher);
    free(c->plan.steps);
    free(c);
}

static uint32_t load_pixel(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

/* Gives every colour an index in order of appearance. Returns their number, or 0 when there are too many. */
static uint32_t index_colours(rot_jxl_coder *c, const rot_jxl_group *g) {
    memset(c->slot_index, 0, sizeof c->slot_index);
    const uint32_t opaque = g->has_alpha ? 0U : UINT32_C(0xFF000000);
    uint32_t count = 0;
    uint16_t *out = c->values;
    for (uint32_t y = 0; y < g->height; ++y, out += g->width) {
        const uint8_t *row = g->rgba + y * g->stride;
        uint32_t last = 0;
        uint16_t last_index = UINT16_MAX;
        for (uint32_t x = 0; x < g->width; ++x) {
            if (y > 0U && x + 8U <= g->width && memcmp(row + x * 4U, row - g->stride + x * 4U, 32U) == 0) {
                memcpy(out + x, out + x - g->width, 16U);
                x += 7U;
                last_index = UINT16_MAX;
                continue;
            }
            uint32_t colour = load_pixel(row + x * 4U) | opaque;
            if (last_index == UINT16_MAX || colour != last) {
                uint32_t slot = (colour * 0x9E3779B1U) >> 17U;
                while (c->slot_index[slot] != 0U && c->slot_colour[slot] != colour) {
                    slot = (slot + 1U) % ROT_JXL_COLOUR_SLOTS;
                }
                if (c->slot_index[slot] == 0U) {
                    if (count == ROT_JXL_MAX_COLOURS) {
                        return 0U;
                    }
                    c->slot_colour[slot] = colour;
                    c->colours[count++] = colour;
                    c->slot_index[slot] = (uint16_t)count;
                }
                last = colour;
                last_index = (uint16_t)(c->slot_index[slot] - 1U);
            }
            out[x] = last_index;
        }
    }
    memset(out, 0, ROT_JXL_PIXEL_PADDING * sizeof *out);
    return count;
}

bool rot_jxl_put_prefix_codes(rot_jxl_bits *out, const rot_jxl_listed_code *list, uint32_t count,
                              rot_jxl_code_scratch *scratch) {
    if (!rot_jxl_bits_reserve(out, 16U)) {
        return false;
    }
    rot_jxl_put(out, 1U, 1U); /* prefix codes */
    for (uint32_t i = 0; i < count; ++i) {
        if (!rot_jxl_put_uint_config(out, list[i].config, ROT_JXL_MAX_CODE_BITS)) {
            return false;
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!rot_jxl_put_alphabet_size(out, rot_jxl_alphabet_size(list[i].freq, list[i].symbols))) {
            return false;
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        const rot_jxl_listed_code *x = &list[i];
        if (!rot_jxl_put_code(out, x->freq, x->codes, rot_jxl_alphabet_size(x->freq, x->symbols), scratch)) {
            return false;
        }
    }
    return true;
}

bool rot_jxl_put_copy_header(rot_jxl_bits *w, uint32_t first_copy) {
    if (!rot_jxl_bits_reserve(w, 16U)) {
        return false;
    }
    rot_jxl_put(w, 1U, 1U);
    rot_jxl_put_u32(w, &rot_jxl_copy_symbol_field, first_copy);
    rot_jxl_put(w, 0U, 2U); /* of at least three */
    return rot_jxl_put_uint_config(w, rot_jxl_length_config, ROT_JXL_LENGTH_LOG_ALPHABET);
}

static int by_value(const void *a, const void *b) {
    uint64_t left = *(const uint64_t *)a;
    uint64_t right = *(const uint64_t *)b;
    return (left > right) - (left < right);
}

/* Sorts the colours so that neighbours in the palette are close, and gives each index its symbol. */
static void order_colours(rot_jxl_coder *c, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t v = c->colours[i];
        uint64_t key = (v & 0xFF00FF00U) | (v >> 16U & 255U) | (v & 255U) << 16U; /* red before green before blue */
        c->keys[i] = key << 14U | i;
    }
    qsort(c->keys, count, sizeof *c->keys, by_value);
    for (uint32_t place = 0; place < count; ++place) {
        uint32_t index = (uint32_t)(c->keys[place] & 0x3FFFU);
        c->order[place] = index;
        c->symbol[index] = rot_jxl_pack_signed((int32_t)place - (int32_t)(count / 2U));
    }
}

static uint32_t palette_residual(const rot_jxl_coder *c, uint32_t place, uint32_t channel) {
    uint32_t colour = c->colours[c->order[place]];
    uint32_t before = (place > 0U) ? c->colours[c->order[place - 1U]] : 0U;
    int32_t value = (int32_t)((colour >> (channel * 8U)) & 255U);
    int32_t left = (int32_t)((before >> (channel * 8U)) & 255U);
    int32_t up = left;
    int32_t corner = left;
    if (channel > 0U) {
        up = (int32_t)((colour >> (channel * 8U - 8U)) & 255U);
        corner = (int32_t)((before >> (channel * 8U - 8U)) & 255U);
        if (place == 0U) {
            left = up;
            corner = up;
        }
    }
    return rot_jxl_pack_signed(value - rot_jxl_gradient(up, left, corner));
}

/* A group whose pixels are written as places in a palette of its own. */
typedef struct indexed_group {
    uint32_t colours;
    uint32_t channels;
    uint32_t first_copy; /* the symbol of the shortest copy, above those of all colours */
    rot_prefix_code palette_codes[PALETTE_TOKENS];
    rot_prefix_code distance_codes[ROT_JXL_DISTANCE_TOKENS];
} indexed_group;

/* Everything before the codes: the palette transform and a tree that tells the palette from the pixels. */
static bool put_indexed_front(rot_jxl_coder *c, const indexed_group *x, rot_jxl_bits *out) {
    static const rot_jxl_u32 colour_count_field = {.offset = {0U, 256U, 1280U, 5376U}, .bits = {8U, 10U, 12U, 16U}};
    if (!rot_jxl_bits_reserve(out, 64U)) {
        return false;
    }
    rot_jxl_put_group_header(out, 1U);
    rot_jxl_put(out, 1U, 2U); /* palette */
    rot_jxl_put(out, 0U, 5U); /* from channel 0 */
    rot_jxl_put(out, x->channels - 2U, 2U);
    rot_jxl_put_u32(out, &colour_count_field, x->colours);
    rot_jxl_put(out, 0U, 6U); /* no differences, no prediction */

    /* Channel 0 is the palette. Indices are centred on zero so that they and their symbols are equally many. */
    c->tree.count = 0;
    const uint32_t root = rot_jxl_add_question(&c->tree, ROT_JXL_CHANNEL, 0);
    const uint32_t pixels = rot_jxl_add_leaf(&c->tree, ROT_JXL_PREDICT_ZERO, (int32_t)(x->colours / 2U), 0U);
    const uint32_t palette = rot_jxl_add_leaf(&c->tree, ROT_JXL_PREDICT_GRADIENT, 0, 1U);
    c->tree.nodes[root].data.question.above = (uint16_t)pixels;
    c->tree.nodes[root].data.question.below = (uint16_t)palette;
    uint8_t map[CODES] = {[CODES - 1] = CODES - 1};
    uint32_t leaves = 0;
    return rot_jxl_put_tree(out, &c->tree, map, &leaves, &c->scratch) && rot_jxl_put_copy_header(out, x->first_copy) &&
           rot_jxl_put_context_map(out, map, CODES, &c->scratch);
}

static bool put_indexed_codes(rot_jxl_coder *c, indexed_group *x, rot_jxl_bits *out) {
    const rot_jxl_plan *plan = &c->plan;
    uint32_t palette_freq[PALETTE_TOKENS] = {0};
    for (uint32_t channel = 0; channel < x->channels; ++channel) {
        for (uint32_t i = 0; i < x->colours; ++i) {
            palette_freq[rot_jxl_tokenize(palette_config, palette_residual(c, i, channel)).token] += 1U;
        }
    }
    memset(c->freq, 0, (x->first_copy + ROT_JXL_LENGTH_TOKENS) * sizeof *c->freq);
    for (uint32_t i = 0; i < x->colours; ++i) {
        c->freq[c->symbol[i]] = plan->literal_freq[i];
    }
    memcpy(c->freq + x->first_copy, plan->length_freq, sizeof plan->length_freq);
    const rot_jxl_listed_code list[CODES] = {
        {
            .freq = c->freq,
            .codes = c->codes,
            .symbols = x->first_copy + ROT_JXL_LENGTH_TOKENS,
            .config = plain_config,
        },
        {.freq = palette_freq, .codes = x->palette_codes, .symbols = PALETTE_TOKENS, .config = palette_config},
        {
            .freq = plan->distance_freq,
            .codes = x->distance_codes,
            .symbols = ROT_JXL_DISTANCE_TOKENS,
            .config = rot_jxl_distance_config,
        },
    };
    for (uint32_t i = 0; i < CODES; ++i) {
        rot_jxl_build_code(list[i].freq, list[i].symbols, list[i].codes, &c->scratch);
    }
    return rot_jxl_put_prefix_codes(out, list, CODES, &c->scratch);
}

static bool put_palette(const rot_jxl_coder *c, const indexed_group *x, rot_jxl_bits *out) {
    if (!rot_jxl_bits_reserve(out, (size_t)x->colours * x->channels * 4U)) {
        return false;
    }
    for (uint32_t channel = 0; channel < x->channels; ++channel) {
        for (uint32_t i = 0; i < x->colours; ++i) {
            const rot_jxl_token t = rot_jxl_tokenize(palette_config, palette_residual(c, i, channel));
            rot_jxl_add(out, x->palette_codes[t.token].bits, x->palette_codes[t.token].len);
            rot_jxl_put(out, t.extra, t.extra_bits);
        }
    }
    return true;
}

static bool put_indices(const rot_jxl_coder *c, const indexed_group *x, rot_jxl_bits *out) {
    const uint16_t *pixel = c->values;
    for (size_t i = 0; i < c->plan.count; ++i) {
        const rot_jxl_step step = c->plan.steps[i];
        if (!rot_jxl_bits_reserve(out, (size_t)step.literals * 2U + 16U)) {
            return false;
        }
        for (uint32_t k = 0; k < step.literals; ++k) {
            const rot_prefix_code code = c->codes[c->symbol[*pixel++]];
            rot_jxl_put(out, code.bits, code.len);
        }
        if (step.length == 0U) {
            continue;
        }
        const rot_jxl_token length = rot_jxl_tokenize(rot_jxl_length_config, step.length - ROT_JXL_MIN_MATCH);
        const rot_jxl_token distance = rot_jxl_tokenize(rot_jxl_distance_config, step.distance);
        const rot_prefix_code code = c->codes[x->first_copy + length.token];
        rot_jxl_add(out, code.bits, code.len);
        rot_jxl_put(out, length.extra, length.extra_bits);
        rot_jxl_add(out, x->distance_codes[distance.token].bits, x->distance_codes[distance.token].len);
        rot_jxl_put(out, distance.extra, distance.extra_bits);
        pixel += step.length;
    }
    return true;
}

static bool put_indexed(rot_jxl_coder *c, const rot_jxl_group *g, uint32_t colours, rot_jxl_bits *out) {
    indexed_group x = {
        .colours = colours,
        .channels = g->has_alpha ? 4U : 3U,
        .first_copy = (colours > PALETTE_TOKENS) ? colours : PALETTE_TOKENS,
    };
    order_colours(c, colours);
    c->plan.least_cost = ROT_JXL_COST_SCALE;
    c->plan.count = 0;
    const rot_jxl_plane plane = {
        .values = c->values,
        .level_count = 1U,
        .symbols = colours,
        .width = g->width,
        .height = g->height,
        .unit = (g->width > colours) ? g->width : colours,
    };
    return rot_jxl_plan_matches(c->matcher, &plane, &c->plan) && put_indexed_front(c, &x, out) &&
           put_indexed_codes(c, &x, out) && put_palette(c, &x, out) && put_indices(c, &x, out);
}

/* Roughly the bits that the pixels take as indices, without copies, and the palette. */
static uint64_t estimate_indexed(rot_jxl_coder *c, uint32_t pixels, uint32_t colours) {
    memset(c->freq, 0, colours * sizeof *c->freq);
    for (uint32_t i = 0; i < pixels; ++i) {
        c->freq[c->values[i]] += 1U;
    }
    uint64_t units = 0;
    for (uint32_t i = 0; i < colours; ++i) {
        units += (uint64_t)c->freq[i] * (rot_jxl_log2_units(pixels) - rot_jxl_log2_units(c->freq[i]));
    }
    return units / ROT_JXL_COST_SCALE + (uint64_t)colours * PALETTE_COLOUR_BITS;
}

/* A palette suits a group whose pixels repeat, however many colours it has. */
static bool repeats(const uint16_t *values, const rot_jxl_group *g) {
    uint32_t repeated = 0;
    uint32_t seen = 0;
    for (uint32_t y = 1; y < g->height; y += 1U + g->height / 32U) {
        const uint16_t *row = values + (size_t)y * g->width;
        const uint16_t *above = row - g->width;
        for (uint32_t x = 1; x < g->width; ++x) {
            repeated += (row[x] == row[x - 1U] && row[x] == above[x]) ? 1U : 0U;
        }
        seen += g->width;
    }
    return repeated > seen / 8U;
}

bool rot_jxl_encode_group(rot_jxl_coder *c, const rot_jxl_group *group, rot_jxl_bits *out) {
    assert(group->width <= ROT_JXL_GROUP_DIM && group->height <= ROT_JXL_GROUP_DIM);
    const uint32_t pixels = group->width * group->height;
    const uint32_t colours = index_colours(c, group);
    rot_jxl_prediction prediction;
    if (colours == 0U) {
        (void)rot_jxl_plan_prediction(group, &prediction);
        return rot_jxl_put_predicted(c, group, prediction, out);
    }
    if (colours > FEW_COLOURS && (colours > pixels / 16U || !repeats(c->values, group)) &&
        rot_jxl_plan_prediction(group, &prediction) < estimate_indexed(c, pixels, colours)) {
        return rot_jxl_put_predicted(c, group, prediction, out);
    }
    return put_indexed(c, group, colours, out);
}
