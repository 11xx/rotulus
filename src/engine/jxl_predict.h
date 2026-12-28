#ifndef ROT_ENGINE_JXL_PREDICT_H
#define ROT_ENGINE_JXL_PREDICT_H

#include "engine/jxl_group.h"
#include "engine/jxl_match.h"
#include "engine/jxl_tree.h"

/* Turns the pixels of a group into differences from what their neighbours suggest. */
enum {
    ROT_JXL_ROW_PADDING = 8,
    ROT_JXL_DIFFERENCES = 2048, /* packed, of a value and its prediction, which reach from -573 to 573 */
    ROT_JXL_THRESHOLDS = 4,
    ROT_JXL_LEVELS = 2 * ROT_JXL_THRESHOLDS + 1, /* how busy the surroundings of a pixel are */
};

static const rot_jxl_uint_config rot_jxl_difference_config = {.split = 5, .msb = 2, .lsb = 0};

/* The format's numbers for how red, green and blue became the three coded channels. */
typedef enum rot_jxl_transform {
    ROT_JXL_TRANSFORM_NONE = 0,
    ROT_JXL_YCOCG = 6,
    ROT_JXL_FROM_GREEN = 10, /* green, blue less green, red less green */
} rot_jxl_transform;

typedef struct rot_jxl_prediction {
    rot_jxl_transform transform;
    rot_jxl_predictor predictor;
    bool copies; /* enough of the group repeats what is beside it */
} rot_jxl_prediction;

/* Up and left less the corner between them, kept within the range of the two. */
static inline int32_t rot_jxl_gradient(int32_t up, int32_t left, int32_t corner) {
    const int32_t low = (up < left) ? up : left;
    const int32_t high = (up < left) ? left : up;
    return (corner < low) ? high : (corner > high) ? low : up + left - corner;
}

/* Settles how a group is best predicted, and returns roughly the bits it then takes. */
uint64_t rot_jxl_plan_prediction(const rot_jxl_group *g, rot_jxl_prediction *best);

typedef struct rot_jxl_channel_row {
    uint32_t loaded; /* its number plus one, 0 for none */
    int16_t padded[ROT_JXL_GROUP_DIM + 2 * ROT_JXL_ROW_PADDING];
} rot_jxl_channel_row;

/* One channel of a group. It keeps three rows, so going through a group in either direction reads each row once. */
typedef struct rot_jxl_channel {
    const rot_jxl_group *group;
    rot_jxl_prediction prediction;
    uint32_t number;
    int16_t thresholds[ROT_JXL_THRESHOLDS];
    uint32_t threshold_count;
    rot_jxl_channel_row rows[3];
} rot_jxl_channel;

/* Also finds the thresholds between which slopes fall, for how busy a pixel's surroundings are. */
void rot_jxl_channel_open(rot_jxl_channel *c, const rot_jxl_group *g, rot_jxl_prediction prediction, uint32_t number);

/* Gives a row of differences and the level of each; both have room for ROT_JXL_ROW_PADDING more. */
void rot_jxl_channel_get(rot_jxl_channel *c, uint32_t y, uint16_t *differences, uint8_t *levels);

#endif
