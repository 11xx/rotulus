#ifndef ROT_MOTION_H
#define ROT_MOTION_H

#include <math.h>
#include <stdint.h>

/* VALUE after MS milliseconds on its way to AIM, of which a third is left after TAU. Ends exactly there once it is
 * within NEAR. It needs no plan, so AIM can change at any moment. */
static inline float rot_approach(float value, float aim, float near, float ms, float tau) {
    float next = aim + (value - aim) * expf(-ms / tau);
    return fabsf(next - aim) <= near ? aim : next;
}

/* The colour between A and B, channel by channel. */
static inline uint32_t rot_mix(uint32_t a, uint32_t b, float amount) {
    uint32_t out = 0;
    for (int k = 0; k < 32; k += 8) {
        float from = (float)(a >> k & 255), to = (float)(b >> k & 255);
        out |= (uint32_t)(from + (to - from) * amount + .5f) << k;
    }
    return out;
}

#endif
