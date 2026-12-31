#ifndef ROT_SHELF_SOCKET_H
#define ROT_SHELF_SOCKET_H

#include <poll.h>
#include <sys/types.h>

#include "rotulus/rotulus.h"
#include "store.h"

typedef enum rot_shelf_op {
    ROT_SHELF_SELECT = 1,
    ROT_SHELF_FRAME,
    ROT_SHELF_SCROLL,
    ROT_SHELF_HIDE,
    ROT_SHELF_SHOW,
    ROT_SHELF_REFRESH,
    ROT_SHELF_SNIP,
    ROT_SHELF_CONFIGURE,
    ROT_SHELF_BENEATH, /* A scroll like ROT_SHELF_SCROLL that no layer gets into, so nothing gives way. */
    ROT_SHELF_TOGGLE,
} rot_shelf_op;

typedef struct rot_shelf_message {
    uint32_t version;
    uint32_t op;
    rot_rect region;
} rot_shelf_message;

enum { ROT_SHELF_CLIENTS = 32, ROT_SHELF_THUMB_WIDTH = 320, ROT_SHELF_THUMB_HEIGHT = 640 };

/* A new picture's thumbnail, which spares the pile decoding the file. */
typedef struct rot_shelf_arrival {
    char id[ROT_ID_LEN + 1];
    rot_image image;
} rot_shelf_arrival;

typedef struct rot_shelf_peer {
    int fd;
    rot_shelf_message request;
    bool pending;
} rot_shelf_peer;

/* A scroll capture in progress. */
typedef struct rot_shelf_run {
    bool on, beneath;
    rot_rect region;
} rot_shelf_run;

typedef struct rot_shelf_bus {
    int listener, lock;
    rot_shelf_peer peers[ROT_SHELF_CLIENTS];
    rot_shelf_run existing; /* A scroll from before this listener, which holds no connection. */
    rot_shelf_arrival arrival; /* What the last message brought, until its reader takes the image. */
    bool hidden, refresh, snip;
    bool pile, configure; /* What a message asked to see. */
    bool toggle;
} rot_shelf_bus;

/* Hold the returned descriptor until capture ends. Pass the selection descriptor
 * or -1 into frame. Failure to contact the shelf always leaves capture usable. */
int rot_shelf_select(void);
int rot_shelf_frame(int selection, rot_rect region, bool scroll);
/* Tells of a scroll that needs nothing to give way. */
int rot_shelf_beneath(int selection, rot_rect region);
bool rot_shelf_listening(void);
void rot_shelf_release(int fd);
bool rot_shelf_notify(rot_shelf_op op);
/* ROT_SHELF_SNIP with the thumbnail of picture ID, which may be empty. */
bool rot_shelf_announce(const char *id, rot_image thumbnail);

bool rot_shelf_listen(rot_shelf_bus *bus);
void rot_shelf_disconnect(rot_shelf_bus *bus);
void rot_shelf_prepare(const rot_shelf_bus *bus, struct pollfd *fds);
void rot_shelf_dispatch(rot_shelf_bus *bus, const struct pollfd *fds);
bool rot_shelf_intersects(rot_rect a, rot_rect b);
rot_shelf_run rot_shelf_running(const rot_shelf_bus *bus);
/* Asks the connected scroll to end, as rotulus finish does. False if there is none. */
bool rot_shelf_end_scroll(const rot_shelf_bus *bus);
bool rot_shelf_covered(const rot_shelf_bus *bus, rot_rect rect);
void rot_shelf_reply(rot_shelf_bus *bus, bool presented);
/* FILE receives a descriptor that came along, or -1. */
bool rot_shelf_receive(int fd, uid_t owner, rot_shelf_message *out, int *file);
int64_t rot_shelf_now(void);

#endif
