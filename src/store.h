#ifndef ROTULUS_STORE_H
#define ROTULUS_STORE_H

#include <string.h>

#include <jansson.h>
#include "config.h"
#include "rotulus/writer.h"

enum { ROT_ID_LEN = 19, ROT_KEEP_MS = 300000 };

typedef struct rot_item {
    char id[ROT_ID_LEN + 1];
    char path[4096];
    json_t *record;
    uint64_t size;
    bool hidden;
} rot_item;

typedef struct rot_store {
    char root[4096];
    int lock;
    rot_item *items;
    size_t count;
    int64_t now;
    bool unclean;
} rot_store;

typedef struct rot_origin {
    char geometry[128];
    char outputs[2048];
    double scale;
    bool plain_shot;
    bool layers_excluded;
    char replaces[ROT_ID_LEN + 1];
} rot_origin;

static inline bool rot_item_can_scroll(const rot_item *item) {
    const char *kind = json_string_value(json_object_get(item->record, "kind"));
    return kind && !strcmp(kind, "snip") && !json_is_false(json_object_get(item->record, "scrollable"));
}

bool rot_digest_file(const char *file, char digest[65], int64_t *bytes);
/* Loads what the first digest needs. */
void rot_digest_prepare(void);

/* The open store holds the directory lock. Item pointers are borrowed until close. */
bool rot_store_open(rot_store *store, const rot_config *cfg);
void rot_store_close(rot_store *store);
/* Applies the retention limits, or returns at once while an earlier sweep still holds. */
void rot_store_sweep(const rot_config *cfg);
rot_item *rot_store_find(rot_store *store, const char *id);
bool rot_store_remove(rot_store *store, rot_item *item);
bool rot_store_update(rot_store *store, rot_item *item, const char *key, json_t *value);
const char *rot_item_string(const rot_item *item, const char *key);
bool rot_store_fallback(const rot_row_source *src, const rot_origin *origin, bool scroll, rot_item *item);
/* Begin encodes outside the lock, then publishes the complete directory. Finish
 * commits or rolls back admission and releases the store. The caller owns out->record and sweeps the store
 * once nobody waits for it. */
bool rot_store_begin(const rot_config *cfg, const rot_row_source *src, const rot_origin *origin, bool scroll,
                     rot_store *store, rot_item *out);
bool rot_store_finish(rot_store *store, const rot_config *cfg, rot_item *item, bool commit);

#endif
