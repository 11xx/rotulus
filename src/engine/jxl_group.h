#ifndef ROT_ENGINE_JXL_GROUP_H
#define ROT_ENGINE_JXL_GROUP_H

#include "engine/jxl_entropy.h"

/* Up to 1024 by 1024 pixels, which JPEG XL codes without reference to the rest of the picture. */
typedef struct rot_jxl_group {
    const uint8_t *rgba;
    size_t stride;
    uint32_t width;
    uint32_t height;
    bool has_alpha;
} rot_jxl_group;

/* One thread's working memory. */
typedef struct rot_jxl_coder rot_jxl_coder;

rot_jxl_coder *rot_jxl_coder_open(void);
void rot_jxl_coder_close(rot_jxl_coder *c);

/* Appends the group as a modular sub-bitstream. False when memory runs out. */
bool rot_jxl_encode_group(rot_jxl_coder *c, const rot_jxl_group *group, rot_jxl_bits *out);

#endif
