#ifndef ROTULUS_CLIPBOARD_H
#define ROTULUS_CLIPBOARD_H

#include "store.h"

bool rot_clipboard_copy(const rot_item *item, rot_copy_mode mode, bool automatic);
void rot_notify_snip(void);

#endif
