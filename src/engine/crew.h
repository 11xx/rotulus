#ifndef ROT_ENGINE_CREW_H
#define ROT_ENGINE_CREW_H

#include <stdint.h>

/*
 * A few threads that share the loops of one frame. The thread that starts a loop works on it too, and a loop started
 * without a crew, or from inside another loop, runs on the calling thread alone. So the parts of a loop must not depend
 * on each other, and what they compute must not depend on who runs them.
 */
typedef struct rot_crew rot_crew;

/* NULL where one processor is all there is or no thread could be started, which every function here accepts. */
rot_crew *rot_crew_open(void);
void rot_crew_close(rot_crew *crew);

/* Makes crew the one that rot_crew_run uses on this thread and returns the one before. */
rot_crew *rot_crew_enter(rot_crew *crew);

typedef void (*rot_crew_part)(void *context, uint32_t part);

/* Calls work for every part below parts, at most 65535, in any order, and returns when all are done. */
void rot_crew_run(uint32_t parts, rot_crew_part work, void *context);

/* How many parts are worth it for a loop over that many pixels which can be cut in at most that many places. */
static inline uint32_t rot_crew_parts(uint64_t pixels, uint32_t most) {
    uint64_t parts = pixels / (128U * 1024U);
    parts = parts > 256U ? 256U : parts;
    parts = parts > most ? most : parts;
    return parts > 0U ? (uint32_t)parts : 1U;
}

/* The first of total things that belongs to part. The next part begins where this one ends. */
static inline uint32_t rot_crew_share(uint32_t total, uint32_t parts, uint32_t part) {
    return (uint32_t)((uint64_t)total * part / parts);
}

#endif
