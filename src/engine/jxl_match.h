#ifndef ROT_ENGINE_JXL_MATCH_H
#define ROT_ENGINE_JXL_MATCH_H

#include "engine/jxl_entropy.h"

/*
 * Splits a picture of palette indices into literals and copies of earlier pixels. A distance is written as one of 120
 * nearby places counted in rows and columns, or as a plain number of pixels.
 */
enum {
    ROT_JXL_GROUP_DIM = 1024,
    ROT_JXL_GROUP_PIXELS = ROT_JXL_GROUP_DIM * ROT_JXL_GROUP_DIM,
    ROT_JXL_MIN_MATCH = 3,
    ROT_JXL_NEAR_DISTANCES = 120,
    ROT_JXL_LENGTH_TOKENS = 96,
    ROT_JXL_DISTANCE_TOKENS = 256,
    ROT_JXL_COST_SCALE = 32, /* cost units in one bit */
};

static const rot_jxl_uint_config rot_jxl_length_config = {.split = 5, .msb = 2, .lsb = 0};
static const rot_jxl_uint_config rot_jxl_distance_config = {.split = 7, .msb = 3, .lsb = 0};

/* Literals taken from the picture, then one copy; a length of 0 ends the picture. */
typedef struct rot_jxl_step {
    uint64_t literals : 21;
    uint64_t length : 21;
    uint64_t distance : 21; /* as written in the file */
} rot_jxl_step;

static_assert(sizeof(rot_jxl_step) == 8U && ROT_JXL_GROUP_PIXELS + ROT_JXL_NEAR_DISTANCES < 1 << 21,
              "a step holds any length and distance of a group");

typedef struct rot_jxl_plan {
    uint32_t least_cost; /* of a symbol: a whole bit in a prefix code */
    rot_jxl_step *steps;
    size_t count;
    size_t capacity;
    uint32_t literal_freq[ROT_JXL_ALPHABET]; /* by level, then by value */
    uint32_t length_freq[ROT_JXL_LENGTH_TOKENS];
    uint32_t distance_freq[ROT_JXL_DISTANCE_TOKENS];
} rot_jxl_plan;

/* A logarithm in cost units, linear between powers of two. */
static inline uint32_t rot_jxl_log2_units(uint32_t v) {
    uint32_t n = 31U - (uint32_t)__builtin_clz(v);
    return n * ROT_JXL_COST_SCALE + (uint32_t)(((uint64_t)(v - (1U << n)) * ROT_JXL_COST_SCALE) >> n);
}

typedef struct rot_jxl_matcher rot_jxl_matcher;

rot_jxl_matcher *rot_jxl_matcher_open(void);
void rot_jxl_matcher_close(rot_jxl_matcher *m);

typedef struct rot_jxl_plane {
    const uint16_t *values; /* some of them are read past the end */
    const uint8_t *levels; /* which of several codes each value has when it is a literal, or NULL */
    uint32_t level_count;
    uint32_t symbols; /* above every value */
    uint32_t width;
    uint32_t height;
    uint32_t unit; /* the widest channel of the group, which the format counts rows in */
} rot_jxl_plane;

/* Appends the steps for this plane to those of the plan, but counts anew. False when memory runs out. */
bool rot_jxl_plan_matches(rot_jxl_matcher *m, const rot_jxl_plane *plane, rot_jxl_plan *plan);

#endif
