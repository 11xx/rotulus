#ifndef ROT_SHELF_IMAGES_H
#define ROT_SHELF_IMAGES_H

#include <pthread.h>
#include <umber-shell/layer.h>
#include "shelf_layout.h"

typedef struct rot_shelf_thumb {
    char id[ROT_ID_LEN + 1];
    uint64_t used;
    rot_image image;
    uint32_t colour;
    bool uploaded;
    int mono_height[2];
} rot_shelf_thumb;

typedef struct rot_shelf_images {
    rot_shelf_thumb slots[ROT_SHELF_ROWS + 4];
    uint64_t generation;
    pthread_t worker;
    int ready;
    char file[4096];
    rot_shelf_thumb pending;
} rot_shelf_images;

void rot_shelf_images_init(rot_shelf_images *images);
void rot_shelf_images_finish(rot_shelf_images *images);
void rot_shelf_images_close(rot_shelf_images *images);
uint32_t rot_shelf_image(rot_shelf_images *images, ush_layer_cpu_target *target, const rot_item *item);
uint32_t *rot_shelf_icon(const rot_shelf_images *images, const char *id, uint32_t scale, ush_layer_drag_icon *icon);

#endif
