#ifndef ROT_SHELF_TEXT_H
#define ROT_SHELF_TEXT_H

#include <sys/types.h>

#include "store.h"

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
    char pin[258];
    char terms[96];
} rot_shelf_text_notice;

typedef struct rot_shelf_text {
    int fd;
    pid_t pid;
    rot_shelf_text_notice notice;
    char pending[ROT_ID_LEN + 1];
} rot_shelf_text;

const char *rot_shelf_text_label(const rot_shelf_text *text);
void rot_shelf_text_start(rot_shelf_text *text, const rot_config *cfg);
void rot_shelf_text_receive(rot_shelf_text *text);
void rot_shelf_text_close(rot_shelf_text *text);

#endif
