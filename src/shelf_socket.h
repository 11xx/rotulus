#ifndef ROT_SHELF_SOCKET_H
#define ROT_SHELF_SOCKET_H

#include <poll.h>
#include <sys/types.h>

#include "rotulus/rotulus.h"

typedef enum rot_shelf_op {
    ROT_SHELF_SELECT = 1,
    ROT_SHELF_FRAME,
    ROT_SHELF_SCROLL,
    ROT_SHELF_HIDE,
    ROT_SHELF_SHOW,
    ROT_SHELF_REFRESH,
    ROT_SHELF_SNIP,
} rot_shelf_op;

typedef struct rot_shelf_message {
    uint32_t version;
    uint32_t op;
    rot_rect region;
} rot_shelf_message;

enum { ROT_SHELF_CLIENTS = 32 };

typedef struct rot_shelf_peer {
    int fd;
    rot_shelf_message request;
    bool pending;
} rot_shelf_peer;

typedef struct rot_shelf_bus {
    int listener, lock;
    rot_shelf_peer peers[ROT_SHELF_CLIENTS];
    rot_rect existing_scroll;
    bool hidden, refresh, snip;
} rot_shelf_bus;

/* Hold the returned descriptor until capture ends. Pass the selection descriptor
 * or -1 into frame. Failure to contact the shelf always leaves capture usable. */
int rot_shelf_select(void);
int rot_shelf_frame(int selection, rot_rect region, bool scroll);
void rot_shelf_release(int fd);
bool rot_shelf_notify(rot_shelf_op op);

bool rot_shelf_listen(rot_shelf_bus *bus);
void rot_shelf_disconnect(rot_shelf_bus *bus);
void rot_shelf_prepare(const rot_shelf_bus *bus, struct pollfd *fds);
void rot_shelf_dispatch(rot_shelf_bus *bus, const struct pollfd *fds);
bool rot_shelf_intersects(rot_rect a, rot_rect b);
bool rot_shelf_covered(const rot_shelf_bus *bus, rot_rect rect);
void rot_shelf_reply(rot_shelf_bus *bus, bool presented);
bool rot_shelf_receive(int fd, uid_t owner, rot_shelf_message *out);
int64_t rot_shelf_now(void);

#endif
