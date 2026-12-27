#ifndef WIRE_H
#define WIRE_H
#include <stdbool.h>
#include <sys/stat.h>
#include <jansson.h>

enum { WIRE_REQUEST = 65536, WIRE_REPLY = 8 * 1024 * 1024 };
bool wire_writable_by_others(const struct stat *st);
const char *wire_string(const json_t *obj, const char *key);
bool wire_list(json_t *items);
bool wire_languages(json_t *items);
bool wire_coverage(json_t *need, json_t *have);
bool wire_subset(json_t *need, json_t *have);
bool wire_digest(const char *digest);
bool wire_result(json_t *result, json_t *params, const char *id);
bool wire_hash(const char *path, char digest[65]);
#endif
