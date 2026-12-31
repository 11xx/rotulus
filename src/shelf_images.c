#include "shelf_images.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include "shelf.h"
#include "shelf_colour.h"
#include "shelf_socket.h"

/* Limit memory for long scrolls to a row and the visible crop, independent of page length. */
bool rot_shelf_thumbnail(rot_row_source src, rot_image *out) {
    uint32_t w = src.width, h = src.height;
    if (h > 2 * w) {
        h = 2 * w;
    }
    if (w > 3 * h) {
        w = 3 * h;
    }
    uint32_t tw = w > ROT_SHELF_THUMB_WIDTH ? ROT_SHELF_THUMB_WIDTH : w;
    uint32_t th = h * tw / w;
    uint8_t *row = malloc((size_t)src.width * 4);
    if (!row || rot_image_alloc(tw, th ? th : 1, out) != ROT_OK) {
        free(row);
        return false;
    }
    for (uint32_t y = 0; y < out->height; y++) {
        uint32_t sy = y * h / out->height;
        if (src.read(src.context, sy, 1, row, (size_t)src.width * 4) != ROT_OK) {
            free(row);
            rot_image_free(out);
            return false;
        }
        for (uint32_t x = 0; x < tw; x++) {
            uint32_t sx = (src.width - w) / 2 + x * w / tw;
            memcpy(out->rgba + y * out->stride + x * 4, row + sx * 4, 4);
        }
    }
    free(row);
    return true;
}

static void *decode(void *data) {
    rot_shelf_images *images = data;
    rot_picture *pic = NULL;
    rot_row_source src = {0};
    if (rot_picture_open(images->file, &pic, &src) == ROT_OK) {
        rot_shelf_thumbnail(src, &images->pending.image);
        rot_picture_close(pic);
        images->pending.colour = rot_thumbnail_colour(images->pending.image);
    }
    while (eventfd_write(images->ready, 1) && errno == EINTR) {
    }
    return NULL;
}

void rot_shelf_images_init(rot_shelf_images *images) {
    *images = (rot_shelf_images){.ready = -1};
}

static void discard(rot_shelf_images *images, rot_shelf_thumb *thumb);

static void keep(rot_shelf_images *images, const rot_shelf_thumb *thumb) {
    rot_shelf_thumb *oldest = &images->slots[0];
    for (size_t i = 1; i < sizeof images->slots / sizeof *images->slots; i++) {
        if (images->slots[i].used < oldest->used) {
            oldest = &images->slots[i];
        }
    }
    discard(images, oldest);
    *oldest = *thumb;
    oldest->used = ++images->generation;
}

void rot_shelf_images_finish(rot_shelf_images *images) {
    pthread_join(images->worker, NULL);
    close(images->ready);
    images->ready = -1;
    keep(images, &images->pending);
    images->pending = (rot_shelf_thumb){0};
}

void rot_shelf_images_add(rot_shelf_images *images, const char *id, rot_image image) {
    rot_shelf_thumb thumb = {.image = image, .colour = rot_thumbnail_colour(image)};
    memcpy(thumb.id, id, sizeof thumb.id);
    keep(images, &thumb);
}

void rot_shelf_images_close(rot_shelf_images *images) {
    if (images->ready >= 0) {
        rot_shelf_images_finish(images);
    }
    for (size_t i = 0; i < sizeof images->slots / sizeof *images->slots; i++) {
        discard(images, &images->slots[i]);
    }
}

rot_shelf_thumb *rot_shelf_find(rot_shelf_images *images, const rot_item *item) {
    for (size_t i = 0; i < sizeof images->slots / sizeof *images->slots; i++) {
        rot_shelf_thumb *slot = &images->slots[i];
        if (!strcmp(slot->id, item->id)) {
            slot->used = ++images->generation;
            return slot;
        }
    }
    if (images->ready < 0) {
        memcpy(images->file, item->path, strlen(item->path) + 1);
        memcpy(images->pending.id, item->id, sizeof item->id);
        images->ready = eventfd(0, EFD_CLOEXEC);
        if (images->ready >= 0 && pthread_create(&images->worker, NULL, decode, images)) {
            close(images->ready);
            images->ready = -1;
        }
    }
    return NULL;
}

static bool taken(const rot_shelf_images *images, uint32_t ref) {
    for (size_t i = 0; i < sizeof images->slots / sizeof *images->slots; i++) {
        const rot_shelf_thumb *t = &images->slots[i];
        if (t->ref == ref || t->copies[0].ref == ref || t->copies[1].ref == ref || t->copies[2].ref == ref) {
            return true;
        }
    }
    return false;
}

static uint32_t new_ref(rot_shelf_images *images) {
    do {
        images->last = images->last % ROT_SHELF_REFS + 1;
    } while (taken(images, images->last));
    return images->last;
}

static void borrowed(void *context, uint8_t *pixels) {
    (void)context;
    (void)pixels;
}

const rot_shelf_thumb *rot_shelf_image(rot_shelf_images *images, umber_cpu *cpu, const rot_item *item) {
    rot_shelf_thumb *slot = rot_shelf_find(images, item);
    if (slot && !slot->ref && slot->image.rgba) {
        rot_image img = slot->image;
        uint32_t ref = new_ref(images);
        images->cpu = cpu;
        slot->ref =
            umber_cpu_set_image_take(cpu, ref, (int)img.width, (int)img.height, img.rgba, borrowed, NULL, 0) ? ref : 0;
    }
    return slot && slot->ref ? slot : NULL;
}

static void drop(const rot_shelf_images *images, uint32_t *ref) {
    if (*ref) {
        umber_cpu_drop_image(images->cpu, *ref);
        *ref = 0;
    }
}

bool rot_shelf_copy(rot_shelf_images *images, umber_cpu *cpu, rot_shelf_thumb *thumb, size_t place, int holds,
                    int width, int height, uint8_t *pixels) {
    images->cpu = cpu;
    drop(images, &thumb->copies[place].ref);
    uint32_t ref = new_ref(images);
    if (!umber_cpu_set_image_take(cpu, ref, width, height, pixels, NULL, NULL, 0)) {
        return false;
    }
    thumb->copies[place].ref = ref;
    thumb->copies[place].holds = holds;
    return true;
}

static void discard(rot_shelf_images *images, rot_shelf_thumb *thumb) {
    drop(images, &thumb->ref);
    for (size_t i = 0; i < sizeof thumb->copies / sizeof *thumb->copies; i++) {
        drop(images, &thumb->copies[i].ref);
    }
    rot_image_free(&thumb->image);
}

void rot_shelf_images_rest(rot_shelf_images *images) {
    for (size_t i = 0; i < sizeof images->slots / sizeof *images->slots; i++) {
        drop(images, &images->slots[i].copies[2].ref);
    }
}

void rot_shelf_images_forget(rot_shelf_images *images) {
    images->cpu = NULL;
    for (size_t i = 0; i < sizeof images->slots / sizeof *images->slots; i++) {
        images->slots[i].ref = 0;
        memset(images->slots[i].copies, 0, sizeof images->slots[i].copies);
    }
}

void rot_shelf_images_swap(rot_shelf_images *images, rot_shelf_known *known) {
    umber_cpu *cpu = known->cpu;
    known->cpu = images->cpu;
    images->cpu = cpu;
    for (size_t i = 0; i < ROT_SHELF_SLOTS; i++) {
        rot_shelf_thumb *slot = &images->slots[i];
        rot_shelf_thumb was = *slot;
        const uint8_t *pixels = known->slots[i].pixels;
        slot->ref = known->slots[i].ref;
        memcpy(slot->copies, known->slots[i].copies, sizeof slot->copies);
        known->slots[i].pixels = was.image.rgba;
        known->slots[i].ref = was.ref;
        memcpy(known->slots[i].copies, was.copies, sizeof was.copies);
        if (pixels != was.image.rgba) { /* Another picture has taken the place meanwhile. */
            drop(images, &slot->ref);
            for (size_t at = 0; at < 3; at++) {
                drop(images, &slot->copies[at].ref);
            }
        }
    }
}

uint32_t *rot_shelf_icon(const rot_shelf_images *images, const char *id, uint32_t scale, ush_layer_drag_icon *icon) {
    for (size_t i = 0; i < sizeof images->slots / sizeof *images->slots; i++) {
        const rot_shelf_thumb *slot = &images->slots[i];
        if (strcmp(slot->id, id) || !slot->image.rgba) {
            continue;
        }
        *icon = (ush_layer_drag_icon){.width = 92, .height = 68, .hotspot_x = 8, .hotspot_y = 8, .scale_num = scale};
        uint32_t w = ush_layer_scale_pixels(icon->width, scale), h = ush_layer_scale_pixels(icon->height, scale);
        if (!w || !h || w > 2048 || h > 2048) {
            return NULL;
        }
        uint32_t *pixels = calloc((size_t)w * h, sizeof *pixels);
        if (!pixels) {
            return NULL;
        }
        rot_image img = slot->image;
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < w; x++) {
                const uint8_t *p = img.rgba + (y * img.height / h) * img.stride + (x * img.width / w) * 4;
                pixels[y * w + x] = 0xff000000U | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
            }
        }
        icon->pixels = pixels;
        return pixels;
    }
    return NULL;
}
