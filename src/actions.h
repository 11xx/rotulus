#ifndef ROTULUS_ACTIONS_H
#define ROTULUS_ACTIONS_H

#include <stdbool.h>
#include <stddef.h>

#include <jansson.h>

/* Buttons that other programs offer for a picture, one rotulus/action-1 file each. */
enum { ROT_ACTION_ID = 64, ROT_ACTION_ARGS = 16, ROT_ACTIONS_SHOWN = 2 };

/* Every valid action by its id, with the file it came from as "file". REFUSED, if given, receives the reason for each
 * path left out. */
json_t *rot_actions_find(json_t *refused);
/* ENABLED is a list of ids separated by commas, empty for none. */
bool rot_actions_listed(const char *enabled, const char *id);
bool rot_actions_valid_list(const char *enabled);
/* The actions that a picture shows, in the order of ENABLED. They are borrowed from CATALOG. */
size_t rot_actions_shown(json_t *catalog, const char *enabled, json_t *shown[ROT_ACTIONS_SHOWN]);

#endif
