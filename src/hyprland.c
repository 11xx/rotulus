#define _GNU_SOURCE
#include "hyprland.h"

#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

enum { ANSWER_MS = 200 };

char *rot_hyprland_ask(const char *request, size_t *len) {
    const char *runtime = getenv("XDG_RUNTIME_DIR"), *instance = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    int n = runtime && instance
                ? snprintf(addr.sun_path, sizeof addr.sun_path, "%s/hypr/%s/.socket.sock", runtime, instance)
                : -1;
    int fd = n > 0 && (size_t)n < sizeof addr.sun_path ? socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0) : -1;
    if (fd < 0) {
        return NULL;
    }
    char *text = NULL;
    bool whole = false;
    size_t room = 0, size = strlen(request);
    *len = 0;
    if (!connect(fd, (struct sockaddr *)&addr, sizeof addr) && send(fd, request, size, MSG_NOSIGNAL) == (ssize_t)size) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        while (poll(&pfd, 1, ANSWER_MS) > 0) {
            if (room - *len < 65536) {
                char *more = realloc(text, room = *len + 262144);
                if (!more) {
                    break;
                }
                text = more;
            }
            ssize_t got = read(fd, text + *len, room - *len - 1);
            if (got <= 0) {
                whole = !got; /* It closes the socket after the answer. */
                break;
            }
            *len += (size_t)got;
        }
    }
    close(fd);
    if (!whole) {
        free(text);
        return NULL;
    }
    text[*len] = 0; /* There is room, because every read leaves some. */
    return text;
}
