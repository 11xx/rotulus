#ifndef ROTULUS_LAZY_H
#define ROTULUS_LAZY_H

#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>

/* The function NAME of SONAME, loading the library at the first request. Ends the process if there is none. */
void *rot_lazy_find(const char *soname, const char *name);
bool rot_lazy_loads(const char *soname);

/* Defines NAME to call the library's own function, so that starting costs nothing for a library nobody uses.
 * RETURN is empty for a function without a result. */
#define ROT_LAZY(SONAME, RETURN, TYPE, NAME, PARAMS, ARGS)                                                             \
    static _Atomic(__typeof__(&NAME)) NAME##_found;                                                                    \
    TYPE NAME PARAMS {                                                                                                 \
        __typeof__(&NAME) call = atomic_load(&NAME##_found);                                                           \
        if (!call) {                                                                                                   \
            void *found = rot_lazy_find(SONAME, #NAME);                                                                \
            memcpy(&call, &found, sizeof call);                                                                        \
            atomic_store(&NAME##_found, call);                                                                         \
        }                                                                                                              \
        RETURN call ARGS;                                                                                              \
    }

#endif
