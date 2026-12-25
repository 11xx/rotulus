#ifndef ROT_STREAM_TEST_PATTERN_H
#define ROT_STREAM_TEST_PATTERN_H

#include <stdint.h>

static inline void stream_pattern_rgb(uint32_t id, uint32_t x, uint32_t y, uint8_t rgb[3]) {
    rgb[0] = (uint8_t)((id * 37U + (x >> 2U) * 13U + (y >> 3U) * 7U) & 0xFFU);
    rgb[1] = (uint8_t)((id * 73U + (x >> 3U) * 5U + (y >> 2U) * 19U) & 0xFFU);
    rgb[2] = (uint8_t)((id * 113U + ((x + y) >> 2U) * 11U) & 0xFFU);
}

#endif
