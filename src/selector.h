#ifndef ROTULUS_SELECTOR_H
#define ROTULUS_SELECTOR_H

#include "cli_opts.h"

typedef struct rot_selector rot_selector;

/* Called once, as the first drag begins. */
typedef struct rot_select_hook {
    void (*pressed)(void *data);
    void *data;
} rot_select_hook;

/* Keep the returned handle alive through the first capture. Slurp returns a null handle and calls no HOOK,
 * which may be null. */
int rot_select_region(const rot_cli_opts *opts, const rot_config *cfg, char *geometry, size_t cap, rot_rect *out,
                      rot_selector **selector, const rot_select_hook *hook);
void rot_selector_close(rot_selector *selector);

#endif
