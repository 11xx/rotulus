#include "shelf_ground.h"

#include "shelf_skin.h"

#include <stdlib.h>

enum { COVERED = 128, STEP = 2 };

/* The cell at AT along an axis of LENGTH pixels with COUNT cells, or -1. FORWARD: they count from its start. */
static int along(int at, int length, bool forward, int count) {
    int n = (forward ? at : length - 1 - at) / ROT_GROUND_CELL;
    return at >= 0 && at < length && n < count ? n : -1;
}

/* The index of the cell at X and Y, or -1. */
static int cell(const rot_shelf_layout *l, int x, int y) {
    int row = along(y, l->surface_height, l->top, ROT_GROUND_ROWS);
    int column = along(x, l->surface_width, l->left, ROT_GROUND_COLUMNS);
    return row >= 0 && column >= 0 ? row * ROT_GROUND_COLUMNS + column : -1;
}

void rot_ground_reset(rot_shelf_ground *g) {
    ush_layer_capture_close(g->capture);
    *g = (rot_shelf_ground){0};
}

bool rot_ground_pending(const rot_shelf_ground *g) {
    return ush_layer_capture_state_get(g->capture) == USH_LAYER_CAPTURE_PENDING;
}

static void cover(rot_shelf_ground *g, const rot_shelf_layout *l) {
    rot_shelf_box boxes[ROT_SHELF_BOXES];
    size_t n = l->skin ? rot_shelf_boxes(l, boxes) : 0;
    for (size_t i = 0; i < n; i++) {
        rot_shelf_box b = rot_expand(boxes[i], rot_shelf_reach(l));
        int right = b.x + b.w - 1, bottom = b.y + b.h - 1;
        for (int y = b.y; y < bottom + ROT_GROUND_CELL; y += ROT_GROUND_CELL) {
            for (int x = b.x; x < right + ROT_GROUND_CELL; x += ROT_GROUND_CELL) {
                int at = cell(l, x < right ? x : right, y < bottom ? y : bottom);
                if (at >= 0) {
                    g->cells[at] |= COVERED;
                }
            }
        }
    }
}

void rot_ground_cover(rot_shelf_ground *g, const rot_shelf_layout *l) {
    g->drawn = *l;
    if (rot_ground_pending(g)) {
        cover(g, l);
    }
}

void rot_ground_sample(rot_shelf_ground *g, ush_layer *host, const char *output, ush_layer_rect screen,
                       rot_shelf_box area, const rot_shelf_layout *l) {
    ush_layer_capture_config config = {
        .output_name = output,
        .region = screen,
        .target_width = (uint32_t)(area.w / STEP),
        .target_height = (uint32_t)(area.h / STEP),
        .timeout_ms = 60,
        .prefer_wlr_screencopy = true,
    };
    g->area = area;
    g->sampled = *l;
    for (int i = 0; i < ROT_GROUND_CELLS; i++) {
        g->cells[i] &= COVERED - 1;
    }
    cover(g, &g->drawn);
    cover(g, l);
    if (ush_layer_capture_start(host, &config, NULL, NULL, &g->capture) != USH_OK) {
        g->answered = true;
    }
}

void rot_ground_follow(rot_shelf_ground *g, ush_layer *host, const char *output, int left, int top,
                       const rot_shelf_layout *l, size_t count) {
    /* An open card hides the ground of the controls. It is read again as soon as a frame without the card is out. */
    if (l->panel.w || g->drawn.panel.w) {
        g->opened = false;
        g->answered = true;
        return;
    }
    if (g->capture || (g->opened && g->first == l->first && g->count == count && g->size == l->size)) {
        return;
    }
    g->opened = true;
    g->first = l->first;
    g->count = count;
    g->size = l->size;
    /* The controls lie beside the column of pictures. */
    int column = 2 * l->skin->center - 2 * l->skin->margin;
    rot_shelf_box area = rot_shelf_outer(l, rot_area(l->left ? column : 0, 0, l->width - column, l->height));
    ush_layer_rect screen = {.x = left + area.x, .y = top + area.y, .width = area.w, .height = area.h};
    rot_ground_sample(g, host, output, screen, area, l);
}

void rot_ground_read(rot_shelf_ground *g, const uint32_t *pixels, int width, int height) {
    uint32_t sum[ROT_GROUND_CELLS] = {0}, samples[ROT_GROUND_CELLS] = {0};
    const rot_shelf_layout *l = &g->sampled;
    for (int row = 0; row < height; row++) {
        int y = g->area.y + (2 * row + 1) * g->area.h / (2 * height);
        int cells = along(y, l->surface_height, l->top, ROT_GROUND_ROWS) * ROT_GROUND_COLUMNS;
        /* X is the middle of the sample: area.w * (2 * i + 1) / (2 * width), carried from one to the next. */
        int x = g->area.x + g->area.w / (2 * width), part = g->area.w % (2 * width);
        for (int i = 0; i < width && cells >= 0; i++) {
            int column = along(x, l->surface_width, l->left, ROT_GROUND_COLUMNS);
            if (column >= 0 && !(g->cells[cells + column] & COVERED)) {
                uint32_t p = pixels[row * width + i];
                sum[cells + column] += (54 * (p >> 16 & 255) + 183 * (p >> 8 & 255) + 19 * (p & 255)) >> 9;
                samples[cells + column]++;
            }
            for (part += 2 * g->area.w; part >= 2 * width; part -= 2 * width) {
                x++;
            }
        }
    }
    int compared = 0, changed = 0;
    for (int i = 0; i < ROT_GROUND_CELLS; i++) {
        if (samples[i]) {
            int before = g->cells[i], mean = (int)(sum[i] / samples[i]);
            compared += before > 0;
            changed += before && abs(mean - before) > 12;
            g->cells[i] = (uint8_t)(mean ? mean : 1);
        }
    }
    /* A covered cell keeps its last reading only while the page around it stays the same. */
    for (int i = 0; i < ROT_GROUND_CELLS && 4 * changed > compared; i++) {
        g->cells[i] &= g->cells[i] & COVERED ? COVERED : COVERED - 1;
    }
}

bool rot_ground_finish(rot_shelf_ground *g) {
    ush_layer_capture_check_timeout(g->capture, 0);
    if (!g->capture || rot_ground_pending(g)) {
        return false;
    }
    ush_layer_capture_result result;
    if (ush_layer_capture_result_get(g->capture, &result) && result.stride == (size_t)result.width * 4) {
        rot_ground_read(g, (const uint32_t *)(const void *)result.pixels, (int)result.width, (int)result.height);
    }
    ush_layer_capture_close(g->capture);
    g->capture = NULL;
    g->answered = true;
    return true;
}

rot_ground_tone rot_ground_under(const rot_shelf_ground *g, const rot_shelf_layout *l, rot_shelf_box b) {
    b = rot_shelf_outer(l, b);
    int cells = 0, light = 0, dark = 0, known = 0;
    for (int y = b.y + ROT_GROUND_CELL / 2; y < b.y + b.h; y += ROT_GROUND_CELL) {
        for (int x = b.x + ROT_GROUND_CELL / 2; x < b.x + b.w; x += ROT_GROUND_CELL) {
            int at = cell(l, x, y);
            int brightness = at < 0 ? 0 : g->cells[at] & (COVERED - 1);
            cells++;
            known += brightness > 0;
            /* 4.5 to 1 against dark ink needs 130 of 255 beneath it, against white at most 118. */
            light += brightness >= 65;
            dark += brightness && brightness <= 59;
        }
    }
    /* The end next to the pile may stay unseen. One cell in sixteen may disagree. */
    if (2 * known < cells || !known) {
        return ROT_GROUND_MIXED;
    }
    int most = known - known / 16;
    return light >= most ? ROT_GROUND_LIGHT : dark >= most ? ROT_GROUND_DARK : ROT_GROUND_MIXED;
}
