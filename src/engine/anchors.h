#ifndef ROT_ENGINE_ANCHORS_H
#define ROT_ENGINE_ANCHORS_H

#include "engine/plane.h"

/*
 * Exact matching. An anchor is a small neighbourhood of pixels whose hash is chosen by its own value,
 * so the same content yields the same anchors wherever it lies in a view. Every anchor of the page goes
 * into one index, and a view is located by letting its anchors vote for an offset, in any direction.
 */
typedef struct rot_anchor {
    uint64_t key;
    uint32_t x;
    uint32_t y;
} rot_anchor;

typedef struct rot_anchor_list {
    rot_anchor *items;
    size_t count;
    size_t capacity;
} rot_anchor_list;

/* Where a view may lie: its top left pixel at x, y of a numbered part of the capture. */
typedef struct rot_offset {
    uint32_t part;
    int32_t x;
    int32_t y;
    uint32_t votes;
} rot_offset;

typedef struct rot_anchor_index rot_anchor_index;

/* Replaces the list's contents. Pixels under a nonzero mask byte (NULL for none) never belong to an anchor. */
rot_status rot_anchors_find(const rot_plane *plane, const uint8_t *mask, rot_anchor_list *out);
/* Same as rot_anchors_find, filtering by level_mask right after hash_patch before patch_is_masked/patch_is_useful. */
rot_status rot_anchors_find_level(const rot_plane *plane, const uint8_t *mask, uint32_t level_mask,
                                  rot_anchor_list *out);
/* Scalar extraction path for parity verification against SIMD backends. */
rot_status rot_anchors_find_level_scalar(const rot_plane *plane, const uint8_t *mask, uint32_t level_mask,
                                         rot_anchor_list *out);
void rot_anchors_free(rot_anchor_list *list);

/* memory_bytes bounds the index: when full it keeps an even half of the keys and lowers its density. */
rot_status rot_anchor_index_open(size_t memory_bytes, rot_anchor_index **out);
void rot_anchor_index_close(rot_anchor_index *index);
uint32_t rot_anchor_index_level(const rot_anchor_index *index);
uint32_t rot_anchor_index_level_mask(const rot_anchor_index *index);
/* Adds the anchors of a view lying at x, y of a part. An anchor already recorded there is not added twice. */
rot_status rot_anchor_index_add(rot_anchor_index *index, const rot_anchor_list *list, uint32_t part, int32_t x,
                                int32_t y);
/* Fills at most capacity offsets, most votes first, and returns how many. Keys that occur often do not vote. */
size_t rot_anchor_index_locate(const rot_anchor_index *index, const rot_anchor_list *list, rot_offset *out,
                               size_t capacity);
/* Locates offsets with at least min_votes votes, reporting allocation failures via rot_status. */
rot_status rot_anchor_index_locate_min(const rot_anchor_index *index, const rot_anchor_list *list, uint32_t min_votes,
                                       rot_offset *out, size_t capacity, size_t *out_count);
/* Renumbers part `from` as `to`, moved by dx, dy. */
void rot_anchor_index_join(rot_anchor_index *index, uint32_t from, uint32_t to, int32_t dx, int32_t dy);
/* Same as rot_anchor_index_join, failing atomically with ROT_ERR_OVERFLOW if any shifted coordinate wraps. */
rot_status rot_anchor_index_join_checked(rot_anchor_index *index, uint32_t from, uint32_t to, int32_t dx, int32_t dy);

#endif
