#ifndef ROTULUS_CLIPBOARD_H
#define ROTULUS_CLIPBOARD_H

#include "store.h"

bool rot_clipboard_copy(const rot_item *item, rot_copy_mode mode, bool automatic);
bool rot_clipboard_text(const char *text);
/* Returns without waiting for the notification to show. */
void rot_notify_snip(void);
/* Says why nothing was captured, where no terminal shows it. ALLOWED is what the person set for notifications. */
void rot_notify_failure(bool allowed, rot_status status);

#endif
