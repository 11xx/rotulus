#ifndef ROT_ENGINE_JXL_CODER_H
#define ROT_ENGINE_JXL_CODER_H

#include "engine/jxl_ans.h"
#include "engine/jxl_predict.h"

enum {
    ROT_JXL_MAX_COLOURS = 8192,
    ROT_JXL_COLOUR_SLOTS = 1 << 15,
    ROT_JXL_PIXEL_PADDING = 16, /* readable values behind the last one */
    ROT_JXL_MAX_CHANNELS = 4,
    ROT_JXL_MAX_CODES = ROT_JXL_MAX_CHANNELS * ROT_JXL_LEVELS + 1,
    ROT_JXL_LENGTH_LOG_ALPHABET = 8,
};

struct rot_jxl_coder {
    rot_jxl_matcher *matcher;
    rot_jxl_plan plan;
    uint16_t values[ROT_JXL_GROUP_PIXELS + ROT_JXL_PIXEL_PADDING]; /* palette indices or differences */
    rot_jxl_tree tree;
    rot_jxl_code_scratch scratch;
    /* For a group with a palette. */
    uint32_t slot_colour[ROT_JXL_COLOUR_SLOTS];
    uint16_t slot_index[ROT_JXL_COLOUR_SLOTS]; /* index + 1 */
    uint32_t colours[ROT_JXL_MAX_COLOURS];
    uint32_t order[ROT_JXL_MAX_COLOURS]; /* by place in the palette, the index of a colour */
    uint32_t symbol[ROT_JXL_MAX_COLOURS]; /* by index */
    uint64_t keys[ROT_JXL_MAX_COLOURS];
    uint32_t freq[ROT_JXL_ALPHABET];
    rot_prefix_code codes[ROT_JXL_ALPHABET];
    /* For a group that is predicted. */
    uint8_t levels[ROT_JXL_GROUP_PIXELS + ROT_JXL_PIXEL_PADDING];
    uint32_t counts[ROT_JXL_MAX_CODES][ROT_JXL_ANS_ALPHABET];
    rot_jxl_ans_code ans[ROT_JXL_MAX_CODES];
    rot_prefix_code prefix[ROT_JXL_MAX_CODES][ROT_JXL_ANS_ALPHABET];
    uint32_t words[ROT_JXL_LEVELS * ROT_JXL_DIFFERENCES];
};

/* The start of every group: a tree of its own, default weights and this many transforms. */
static inline void rot_jxl_put_group_header(rot_jxl_bits *w, uint32_t transforms) {
    rot_jxl_put(w, 2U | transforms << 2U, 4U);
}

static const rot_jxl_u32 rot_jxl_copy_symbol_field = {.offset = {224U, 512U, 4096U, 8U}, .bits = {0U, 0U, 0U, 15U}};

/* Says that symbols from first_copy on are lengths of copies. */
bool rot_jxl_put_copy_header(rot_jxl_bits *w, uint32_t first_copy);

typedef struct rot_jxl_listed_code {
    const uint32_t *freq;
    rot_prefix_code *codes;
    uint32_t symbols;
    rot_jxl_uint_config config;
} rot_jxl_listed_code;

/* Describes prefix codes that have been built. */
bool rot_jxl_put_prefix_codes(rot_jxl_bits *out, const rot_jxl_listed_code *list, uint32_t count,
                              rot_jxl_code_scratch *scratch);

/* Codes the group as differences from what its neighbours suggest. */
bool rot_jxl_put_predicted(rot_jxl_coder *c, const rot_jxl_group *g, rot_jxl_prediction prediction, rot_jxl_bits *out);

#endif
