#ifndef ROT_HYPRLAND_H
#define ROT_HYPRLAND_H

#include <stddef.h>

/* What Hyprland answers to a request, with a zero after its LEN bytes, for the caller to free. NULL if another
 * compositor runs or none answers. */
char *rot_hyprland_ask(const char *request, size_t *len);

#endif
