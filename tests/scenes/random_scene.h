#ifndef SCENES_RANDOM_SCENE_H
#define SCENES_RANDOM_SCENE_H

#include "scenes.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Seeded random scene generator whose requirements are derived mathematically
 * from ground truth (shown area and >= 15% textured overlap connectivity).
 */

/* Derives a case seed from a run base seed and case index. */
uint64_t sc_random_case_seed(uint64_t base_seed, uint64_t index);

/* Builds and opens a deterministic random scene from case_seed. name_buf holds the formatted name. */
bool sc_random_open(uint64_t case_seed, char *name_buf, size_t name_cap, sc_scene **out);

#endif
