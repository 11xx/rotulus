#ifndef ROT_SCROLL_END_H
#define ROT_SCROLL_END_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#include "config.h"

/* What ends a running scroll beside the shelf: the Escape key and an icon in the tray. A thread of its own looks after
 * them, so neither a slow compositor nor a slow bar holds up a frame. They raise SIGUSR1 to finish and SIGTERM to
 * cancel in this process. */
typedef struct rot_scroll_end {
    pthread_t thread;
    int stop;
    bool running, escape, tray;
    uint32_t colour;
} rot_scroll_end;

void rot_scroll_end_open(rot_scroll_end *end, const rot_config *cfg);
void rot_scroll_end_close(rot_scroll_end *end);

#endif
