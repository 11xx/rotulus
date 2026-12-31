#define _GNU_SOURCE
#include "scroll_end.h"

#include <limits.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <umber-shell/plat.h>

#include "hyprland.h"
#include "lazy.h"

/* Hyprland keeps the shortcut under this name. The key belongs to rotulus for a single press, so what a killed capture
 * leaves behind costs one press at most. A shortcut of the user on the same key stays. */
#define DROP_ESCAPE "local b = rotulus_escape; rotulus_escape = nil; if b then pcall(b.remove, b) end"

static void take_escape(void) {
    char exe[PATH_MAX], request[PATH_MAX + 512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) {
        return;
    }
    exe[n] = 0;
    char *gone = strstr(exe, " (deleted)"); /* An update has replaced the program. */
    if (gone) {
        *gone = 0;
    }
    if (strchr(exe, '\'') || strstr(exe, "]==]")) {
        return;
    }
    int len = snprintf(request, sizeof request,
                       "eval " DROP_ESCAPE " rotulus_escape = hl.bind('escape', function() " DROP_ESCAPE
                       " hl.exec_cmd([==['%s' finish]==]) end, "
                       "{submap_universal = true, description = 'End the scroll capture'})",
                       exe);
    size_t got;
    if (len > 0 && (size_t)len < sizeof request) {
        free(rot_hyprland_ask(request, &got));
    }
}

static void leave_escape(void) {
    size_t got;
    free(rot_hyprland_ask("eval " DROP_ESCAPE, &got));
}

enum { ICON = 44, MENU_STOP = 1, MENU_DISCARD };

static float cover(float distance) {
    return fminf(1, fmaxf(0, .5f - distance));
}

/* The square of a stop button in a ring. */
static void draw_icon(uint32_t rgba, unsigned char *argb) {
    for (int i = 0; i < ICON * ICON; i++) {
        float x = fabsf((float)(i % ICON) + .5f - (float)ICON / 2), y = fabsf((float)(i / ICON) + .5f - (float)ICON / 2);
        float ring = fabsf(hypotf(x, y) - 19.5f) - 1.75f;
        float dx = fmaxf(0, x - 7), dy = fmaxf(0, y - 7), square = hypotf(dx, dy) - 2.5f;
        argb[i * 4] = (unsigned char)lroundf(255 * cover(fminf(ring, square)));
        argb[i * 4 + 1] = (unsigned char)(rgba >> 24);
        argb[i * 4 + 2] = (unsigned char)(rgba >> 16);
        argb[i * 4 + 3] = (unsigned char)(rgba >> 8);
    }
}

static ush_tray *open_tray(uint32_t colour) {
    static const ush_tray_menu_item items[] = {
        {.id = MENU_STOP, .label = "Stop scroll", .enabled = true, .visible = true},
        {.id = MENU_DISCARD, .label = "Discard it", .enabled = true, .visible = true},
    };
    unsigned char icon[ICON * ICON * 4];
    draw_icon(colour, icon);
    ush_tray *tray = NULL;
    if (!rot_lazy_loads(ROT_SONAME_SYSTEMD) || ush_tray_open(&(ush_tray_config){.app_id = "rotulus",
                                                                                .title = "Stop scroll",
                                                                                .icon_name = "",
                                                                                .icon_argb = icon,
                                                                                .icon_width = ICON,
                                                                                .icon_height = ICON,
                                                                                .items = items,
                                                                                .item_count = 2},
                                                             &tray) != USH_OK) {
        return NULL;
    }
    return tray;
}

static void *attend(void *data) {
    rot_scroll_end *end = data;
    if (end->escape) {
        take_escape();
    }
    ush_tray *tray = end->tray ? open_tray(end->colour) : NULL;
    struct pollfd fds[2] = {{.fd = end->stop, .events = POLLIN}, {.events = POLLIN}};
    do {
        ush_tray_event event;
        while (tray && ush_tray_poll(tray, &event)) {
            bool menu = event.kind == USH_TRAY_EVENT_MENU_CLICK;
            if (menu && event.menu_item_id == MENU_DISCARD) {
                kill(getpid(), SIGTERM);
            } else if (menu || event.kind == USH_TRAY_EVENT_ACTIVATE) {
                kill(getpid(), SIGUSR1);
            }
        }
        fds[1].fd = ush_tray_fd(tray);
        poll(fds, 2, -1);
    } while (!fds[0].revents);
    ush_tray_close(tray);
    if (end->escape) {
        leave_escape();
    }
    return NULL;
}

void rot_scroll_end_open(rot_scroll_end *end, const rot_config *cfg) {
    *end = (rot_scroll_end){.escape = cfg->scroll_escape, .tray = cfg->scroll_tray, .colour = cfg->overlay_color_rgba};
    if ((!end->escape && !end->tray) || (end->stop = eventfd(0, EFD_CLOEXEC)) < 0) {
        return;
    }
    sigset_t all, before;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &before); /* The capture waits for the signals. */
    end->running = !pthread_create(&end->thread, NULL, attend, end);
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    if (!end->running) {
        close(end->stop);
    }
}

void rot_scroll_end_close(rot_scroll_end *end) {
    if (!end->running) {
        return;
    }
    end->running = false;
    (void)!write(end->stop, &(uint64_t){1}, sizeof(uint64_t));
    pthread_join(end->thread, NULL);
    close(end->stop);
}
