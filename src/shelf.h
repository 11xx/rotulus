#ifndef ROT_SHELF_H
#define ROT_SHELF_H

#include "cli_opts.h"
#include "rotulus/writer.h"

bool rot_shelf_thumbnail(rot_row_source src, rot_image *out);
void rot_shelf_publish(const rot_cli_opts *opts, const rot_config *cfg, const char *id, rot_image preview);
int rot_cmd_shelf(const rot_cli_opts *opts, const rot_config *cfg);

#endif
