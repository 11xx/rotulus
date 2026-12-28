#ifndef ROT_ENGINE_JXL_TREE_H
#define ROT_ENGINE_JXL_TREE_H

#include "engine/jxl_entropy.h"

/*
 * The decision tree in front of a group's pixels. It asks for properties of the pixels already known and ends in a
 * leaf that says how the next one is predicted and which code it is written in.
 */
enum {
    ROT_JXL_TREE_NODES = 4 * 162,
};

typedef enum rot_jxl_property {
    ROT_JXL_CHANNEL = 0,
    ROT_JXL_LEFT_SLOPE = 10, /* left less upper left */
    ROT_JXL_UP_SLOPE = 11, /* upper left less up */
    ROT_JXL_LEAF = UINT8_MAX,
} rot_jxl_property;

typedef enum rot_jxl_predictor {
    ROT_JXL_PREDICT_ZERO = 0,
    ROT_JXL_PREDICT_MEAN = 3, /* of left and up */
    ROT_JXL_PREDICT_GRADIENT = 5,
    ROT_JXL_PREDICT_WIDE = 13, /* a mean of six neighbours */
} rot_jxl_predictor;

typedef struct rot_jxl_node {
    rot_jxl_property property;
    union {
        struct {
            int32_t threshold;
            uint16_t above; /* where to go on when the property is greater */
            uint16_t below;
        } question;
        struct {
            rot_jxl_predictor predictor;
            int32_t offset;
            uint8_t code;
        } leaf;
    } data;
} rot_jxl_node;

typedef struct rot_jxl_tree {
    rot_jxl_node nodes[ROT_JXL_TREE_NODES]; /* the root comes first */
    uint32_t count;
} rot_jxl_tree;

uint32_t rot_jxl_add_question(rot_jxl_tree *tree, rot_jxl_property property, int32_t threshold);
uint32_t rot_jxl_add_leaf(rot_jxl_tree *tree, rot_jxl_predictor predictor, int32_t offset, uint8_t code);

/* Appends the tree, and fills map with the code of each leaf in the order in which the format numbers them. */
bool rot_jxl_put_tree(rot_jxl_bits *w, const rot_jxl_tree *tree, uint8_t *map, uint32_t *leaves,
                      rot_jxl_code_scratch *scratch);

/* Appends the list that gives each context its code. */
bool rot_jxl_put_context_map(rot_jxl_bits *w, const uint8_t *map, uint32_t contexts, rot_jxl_code_scratch *scratch);

#endif
