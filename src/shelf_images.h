#ifndef ROT_SHELF_IMAGES_H
#define ROT_SHELF_IMAGES_H

#include <pthread.h>
#include <umber-shell/layer.h>
#include "shelf_layout.h"

enum { ROT_SHELF_REFS = 255 };

typedef struct rot_shelf_thumb {
    char id[ROT_ID_LEN + 1];
    uint64_t used;
    rot_image image;
    uint32_t colour;
    uint32_t ref; /* the renderer reads IMAGE itself under this number; 0 while it does not know it */
    /* Copies in the exact size they are drawn, in a row, on the pile and under the pointer. */
    struct {
        uint32_t ref;
        int holds; /* what they show, in the words of who made them */
    } copies[3];
} rot_shelf_thumb;

typedef struct rot_shelf_images {
    rot_shelf_thumb slots[ROT_SHELF_ROWS + 4];
    uint64_t generation;
    umber_cpu *cpu; /* the renderer that holds the pictures */
    uint32_t last; /* the number given last. New pixels get a new one, so a frame shows where it changed. */
    pthread_t worker;
    int ready;
    char file[4096];
    rot_shelf_thumb pending;
} rot_shelf_images;

void rot_shelf_images_init(rot_shelf_images *images);
void rot_shelf_images_finish(rot_shelf_images *images);
/* Takes over IMAGE as the thumbnail of picture ID. */
void rot_shelf_images_add(rot_shelf_images *images, const char *id, rot_image image);
void rot_shelf_images_close(rot_shelf_images *images);
/* The decoded thumbnail, or NULL while a worker reads it. */
rot_shelf_thumb *rot_shelf_find(rot_shelf_images *images, const rot_item *item);
/* The same, known to the renderer, or NULL. */
const rot_shelf_thumb *rot_shelf_image(rot_shelf_images *images, umber_cpu *cpu, const rot_item *item);
/* Hands PIXELS over to the renderer as the copy of THUMB for PLACE. False leaves no copy. */
bool rot_shelf_copy(rot_shelf_images *images, umber_cpu *cpu, rot_shelf_thumb *thumb, size_t place, int holds,
                    int width, int height, uint8_t *pixels);
/* Lets go of the copies that only an open pile shows. */
void rot_shelf_images_rest(rot_shelf_images *images);
/* The renderer is gone, and its copies with it. */
void rot_shelf_images_forget(rot_shelf_images *images);
uint32_t *rot_shelf_icon(const rot_shelf_images *images, const char *id, uint32_t scale, ush_layer_drag_icon *icon);

#endif
