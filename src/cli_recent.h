#ifndef ROTULUS_CLI_RECENT_H
#define ROTULUS_CLI_RECENT_H

#include "cli_opts.h"
#include "store.h"

int rot_cmd_recent(const rot_cli_opts *opts, const rot_config *cfg);
bool rot_recent_save(const rot_config *cfg, rot_item *item, const char *target);

#endif
