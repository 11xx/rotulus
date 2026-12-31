#include "shelf_stage.h"

#include <string.h>

/* Preparing one costs about as much as a frame, so only the outputs next to a usual desk get it. */
enum { PREPARED = 3 };

static ush_layer_rect whole(const ush_layer_output_info *output) {
    return (ush_layer_rect){.width = (int)output->logical_w, .height = (int)output->logical_h};
}

void rot_shelf_stages_open(rot_shelf_stages *stages, rot_shelf_layer *layer, const rot_shelf_view *pile) {
    if (stages->count) {
        return;
    }
    size_t outputs = ush_layer_output_count(layer->host);
    for (size_t i = 0; i < outputs && stages->count < PREPARED; i++) {
        ush_layer_output_info output;
        if (!ush_layer_output_info_at(layer->host, i, &output) || !strcmp(output.name, pile->output.name)) {
            continue;
        }
        rot_shelf_stage *stage = &stages->all[stages->count];
        *stage = (rot_shelf_stage){0};
        if (rot_shelf_view_begin(layer, &stage->view, &output, whole(&output), "rotulus-shelf")) {
            stages->count++;
        } else {
            rot_shelf_view_close(&stage->view);
        }
    }
    stages->due = false;
}

void rot_shelf_stages_step(rot_shelf_stages *stages, rot_shelf_layer *layer, const rot_shelf_model *model,
                           rot_shelf_images *images, const rot_shelf_ground *ground) {
    stages->due = false;
    for (size_t i = 0; i < stages->count; i++) {
        rot_shelf_stage *stage = &stages->all[i];
        rot_shelf_view *v = &stage->view;
        if (stage->ready || !ush_layer_surface_is_configured(v->target.surface)) {
            continue;
        }
        if (!v->target.cpu) {
            stage->ready = !rot_shelf_view_dress(layer, v);
        } else {
            rot_shelf_images_swap(images, &stage->known);
            rot_shelf_warm(v, model, images, ground);
            rot_shelf_images_swap(images, &stage->known);
            stage->ready = true;
        }
        stages->due = true;
        return;
    }
}

static void empty(const rot_shelf_view *v, bool grabbed) {
    /* The grabbed one would lose the pointer without a place that takes it. */
    ush_layer_surface_set_input_region(v->target.surface, grabbed ? USH_LAYER_INPUT_FULL : USH_LAYER_INPUT_NONE, NULL,
                                       0);
    ush_layer_surface_set_glass(v->target.surface, NULL);
    ush_layer_cpu_target_draw(v->target.cpu, &(umber_frame){0});
}

bool rot_shelf_stages_enter(rot_shelf_stages *stages, rot_shelf_layer *layer, rot_shelf_view *pile,
                            rot_shelf_images *images, const ush_layer_output_info *output) {
    size_t i = 0;
    while (i < stages->count && strcmp(stages->all[i].view.output.name, output->name)) {
        i++;
    }
    if (i == ROT_STAGES) {
        return false;
    }
    rot_shelf_stage *stage = &stages->all[i];
    if (i == stages->count) {
        *stage = (rot_shelf_stage){0};
        stages->count++;
    }
    rot_shelf_view next = stage->view;
    /* The pointer can be faster than the compositor. */
    if (next.target.surface && !next.target.cpu &&
        (ush_layer_roundtrip(layer->host) != USH_OK || !ush_layer_surface_is_configured(next.target.surface) ||
         !rot_shelf_view_dress(layer, &next))) {
        rot_shelf_view_close(&next);
    }
    if (!next.target.surface || ush_layer_surface_is_closed(next.target.surface)) {
        rot_shelf_view_close(&next);
        stage->known = (rot_shelf_known){0};
        next = (rot_shelf_view){.output = *output};
    }
    empty(pile, pile->target.surface == stages->grabbed);
    rot_shelf_images_swap(images, &stage->known);
    stage->view = *pile;
    stage->view.drawn = false;
    stage->ready = true;
    *pile = next;
    return true;
}

const rot_shelf_view *rot_shelf_stages_held(const rot_shelf_stages *stages) {
    for (size_t i = 0; i < stages->count; i++) {
        if (stages->grabbed && stages->all[i].view.target.surface == stages->grabbed) {
            return &stages->all[i].view;
        }
    }
    return NULL;
}

void rot_shelf_stages_close(rot_shelf_stages *stages) {
    for (size_t i = 0; i < stages->count; i++) {
        rot_shelf_view_close(&stages->all[i].view);
    }
    stages->count = 0;
    stages->grabbed = NULL;
    stages->due = false;
}
