#define _GNU_SOURCE
#include "shelf_drag.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static char *protect(const rot_config *cfg, const rot_item *items, size_t count) {
    ush_text_view *paths = calloc(count, sizeof *paths);
    rot_store store = {0};
    if (!paths || !rot_store_open(&store, cfg)) {
        free(paths);
        return NULL;
    }
    char *uris = NULL;
    for (size_t i = 0; i < count; i++) {
        rot_item *item = rot_store_find(&store, items[count - 1 - i].id);
        if (!item || !rot_store_update(&store, item, "keep_until", json_integer(store.now + ROT_KEEP_MS))) {
            goto done;
        }
        paths[i] = (ush_text_view){.data = item->path, .len = strlen(item->path)};
    }
    ush_layer_drag_uri_list(paths, count, &uris);
done:
    rot_store_close(&store);
    free(paths);
    return uris;
}

static void *map_png(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        return MAP_FAILED;
    }
    struct stat st;
    void *bytes = MAP_FAILED;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 && (uint64_t)st.st_size <= SIZE_MAX) {
        *len = (size_t)st.st_size;
        bytes = mmap(NULL, *len, PROT_READ, MAP_PRIVATE, fd, 0);
    }
    close(fd);
    return bytes;
}

bool rot_shelf_drag(ush_layer *layer, uint32_t scale, const rot_shelf_images *images, const rot_config *cfg,
                    const rot_item *items, size_t count, ush_layer_drag_fn callback, void *user) {
    char *uris = protect(cfg, items, count);
    if (!uris) {
        return false;
    }
    size_t len = 0;
    void *png = count == 1 ? map_png(items->path, &len) : MAP_FAILED;
    if (count == 1 && png == MAP_FAILED) {
        free(uris);
        return false;
    }
    ush_layer_drag_offer offers[] = {
        {.mime_type = "text/uri-list", .bytes = {.data = (const unsigned char *)uris, .len = strlen(uris)}},
        {.mime_type = "image/png", .bytes = {.data = png, .len = len}},
    };
    ush_layer_drag_icon icon = {0};
    uint32_t *pixels = rot_shelf_icon(images, items->id, scale, &icon);
    ush_status status = ush_layer_drag_start(layer, offers, count == 1 ? 2 : 1, pixels ? &icon : NULL, callback, user);
    free(pixels);
    if (png != MAP_FAILED) {
        munmap(png, len);
    }
    free(uris);
    return status == USH_OK;
}
