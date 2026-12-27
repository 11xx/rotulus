#ifndef ROTULUS_CONFIG_EDIT_H
#define ROTULUS_CONFIG_EDIT_H

#include "config.h"

bool rot_config_print(const rot_config *cfg, const char *key);
bool rot_config_set(const char *override, const char *key, const char *value, rot_config *updated);

#endif
