#define _GNU_SOURCE

#include "engine/crew.h"

#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

enum {
    CREW_HELPERS_MAX = 5,
    /* How often to look for the next loop of a frame, which is mostly microseconds away, before going to sleep. */
    CREW_LOOKS = 2000,
};

struct rot_crew {
    pthread_t helpers[CREW_HELPERS_MAX];
    uint32_t helper_count;
    pthread_mutex_t lock;
    pthread_cond_t wake;
    rot_crew_part work;
    void *context;
    /* Parts of the current loop in the high half, those already taken in the low one. A part is taken by changing it,
     * and while a taken part is not done the loop cannot end, so work and context hold still. */
    _Alignas(64) _Atomic uint32_t loop;
    _Alignas(64) _Atomic uint32_t done;
    _Alignas(64) _Atomic uint32_t asleep;
    _Atomic bool closing;
};

static _Thread_local rot_crew *current_crew;

static inline void relax(void) {
#if defined(__SSE2__)
    _mm_pause();
#endif
}

static bool has_part(uint32_t loop) {
    return (loop & 0xFFFFU) < loop >> 16U;
}

static bool take_part(rot_crew *crew, uint32_t *out) {
    uint32_t loop = atomic_load_explicit(&crew->loop, memory_order_acquire);
    while (has_part(loop)) {
        if (atomic_compare_exchange_weak_explicit(&crew->loop, &loop, loop + 1U, memory_order_acq_rel,
                                                  memory_order_acquire)) {
            *out = loop & 0xFFFFU;
            return true;
        }
    }
    return false;
}

static void work_on_loop(rot_crew *crew) {
    uint32_t part = 0U;
    while (take_part(crew, &part)) {
        crew->work(crew->context, part);
        atomic_fetch_add_explicit(&crew->done, 1U, memory_order_release);
    }
}

static bool has_news(rot_crew *crew) {
    return has_part(atomic_load(&crew->loop)) || atomic_load(&crew->closing);
}

static void wait_for_news(rot_crew *crew) {
    for (uint32_t i = 0U; i < CREW_LOOKS; ++i) {
        if (has_news(crew)) {
            return;
        }
        relax();
    }
    pthread_mutex_lock(&crew->lock);
    /* Whoever starts a loop looks at this after the loop is there, so one of the two sees the other. */
    atomic_fetch_add(&crew->asleep, 1U);
    while (!has_news(crew)) {
        pthread_cond_wait(&crew->wake, &crew->lock);
    }
    atomic_fetch_sub(&crew->asleep, 1U);
    pthread_mutex_unlock(&crew->lock);
}

static void wake_helpers(rot_crew *crew) {
    if (atomic_load(&crew->asleep) > 0U) {
        pthread_mutex_lock(&crew->lock);
        pthread_cond_broadcast(&crew->wake);
        pthread_mutex_unlock(&crew->lock);
    }
}

static void *help(void *context) {
    rot_crew *crew = context;
    while (!atomic_load(&crew->closing)) {
        work_on_loop(crew);
        wait_for_news(crew);
    }
    return NULL;
}

static uint32_t count_helpers(void) {
    cpu_set_t usable;
    int count = sched_getaffinity(0, sizeof usable, &usable) == 0 ? CPU_COUNT(&usable) : 1;
    /* Half the processors, as two often share one core and the page is not alone on the machine. */
    uint32_t helpers = count > 1 ? (uint32_t)count / 2U : 0U;
    helpers = helpers > 1U ? helpers - 1U : helpers;
    return helpers < CREW_HELPERS_MAX ? helpers : CREW_HELPERS_MAX;
}

rot_crew *rot_crew_open(void) {
    uint32_t wanted = count_helpers();
    rot_crew *crew = wanted > 0U ? aligned_alloc(_Alignof(rot_crew), sizeof *crew) : NULL;
    if (crew == NULL) {
        return NULL;
    }
    *crew = (rot_crew){.helper_count = 0U};
    if (pthread_mutex_init(&crew->lock, NULL) != 0) {
        free(crew);
        return NULL;
    }
    if (pthread_cond_init(&crew->wake, NULL) != 0) {
        pthread_mutex_destroy(&crew->lock);
        free(crew);
        return NULL;
    }
    /* Signals stay with the threads of the program. */
    sigset_t all;
    sigset_t before;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &before);
    while (crew->helper_count < wanted && pthread_create(&crew->helpers[crew->helper_count], NULL, help, crew) == 0) {
        pthread_setname_np(crew->helpers[crew->helper_count], "rotulus-page");
        crew->helper_count += 1U;
    }
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    if (crew->helper_count == 0U) {
        rot_crew_close(crew);
        return NULL;
    }
    return crew;
}

void rot_crew_close(rot_crew *crew) {
    if (crew == NULL) {
        return;
    }
    atomic_store(&crew->closing, true);
    wake_helpers(crew);
    for (uint32_t i = 0U; i < crew->helper_count; ++i) {
        pthread_join(crew->helpers[i], NULL);
    }
    pthread_cond_destroy(&crew->wake);
    pthread_mutex_destroy(&crew->lock);
    free(crew);
}

rot_crew *rot_crew_enter(rot_crew *crew) {
    rot_crew *before = current_crew;
    current_crew = crew;
    return before;
}

void rot_crew_run(uint32_t parts, rot_crew_part work, void *context) {
    assert(parts <= UINT16_MAX);
    rot_crew *crew = current_crew;
    if (crew == NULL || parts < 2U) {
        for (uint32_t part = 0U; part < parts; ++part) {
            work(context, part);
        }
        return;
    }
    current_crew = NULL;
    crew->work = work;
    crew->context = context;
    atomic_store_explicit(&crew->done, 0U, memory_order_relaxed);
    atomic_store(&crew->loop, parts << 16U);
    wake_helpers(crew);
    work_on_loop(crew);
    for (uint32_t looks = 0U; atomic_load_explicit(&crew->done, memory_order_acquire) < parts; ++looks) {
        if (looks < CREW_LOOKS) {
            relax();
        } else {
            sched_yield();
        }
    }
    current_crew = crew;
}
