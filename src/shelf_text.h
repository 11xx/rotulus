#ifndef ROT_SHELF_TEXT_H
#define ROT_SHELF_TEXT_H

#include <string.h>
#include <sys/types.h>

#include "shelf_layout.h"

typedef enum rot_shelf_text_state {
    ROT_TEXT_UNKNOWN,
    ROT_TEXT_HIDDEN,
    ROT_TEXT_READY,
    ROT_TEXT_OFFER,
    ROT_TEXT_BUSY,
    ROT_TEXT_COPIED,
    ROT_TEXT_FAILED,
} rot_shelf_text_state;

typedef struct rot_shelf_text_notice {
    rot_shelf_text_state state;
    json_int_t bytes;
    char pin[258];
    char license[96];
    char terms[96];
} rot_shelf_text_notice;

static inline bool rot_shelf_same_offer(const rot_shelf_text_notice *a, const rot_shelf_text_notice *b) {
    return a->bytes == b->bytes && !strcmp(a->pin, b->pin) && !strcmp(a->license, b->license);
}

/* The offer shows only while the pointer is on its button, progress for as long as it lasts. */
static inline const char *rot_shelf_text_terms(const rot_shelf_text_notice *notice, rot_shelf_action hover) {
    return notice->state == ROT_TEXT_BUSY || hover == ROT_SHELF_TEXT ? notice->terms : NULL;
}

typedef struct rot_shelf_text {
    int fd;
    pid_t pid;
    rot_shelf_text_notice notice;
    char pending[ROT_ID_LEN + 1];
    bool install; /* Accept the offer without reading a picture. */
} rot_shelf_text;

const char *rot_shelf_text_label(const rot_shelf_text *text);
void rot_shelf_text_start(rot_shelf_text *text, const rot_config *cfg);
void rot_shelf_text_receive(rot_shelf_text *text);
void rot_shelf_text_close(rot_shelf_text *text);

#endif
