#include "shelf_picker.h"

#include <math.h>

#include "shelf_colour.h"
#include "shelf_skin.h"

static float unit(float x) {
    return fminf(1, fmaxf(0, x));
}

rot_hsv rot_to_hsv(uint32_t rgb, rot_hsv before) {
    if (rot_from_hsv(before) == rgb) {
        return before;
    }
    float r = (float)(rgb >> 16 & 255) / 255, g = (float)(rgb >> 8 & 255) / 255, b = (float)(rgb & 255) / 255;
    float top = fmaxf(r, fmaxf(g, b)), span = top - fminf(r, fminf(g, b));
    if (span <= 0) {
        return (rot_hsv){.hue = before.hue, .value = top};
    }
    float sector = top == r ? fmodf((g - b) / span + 6, 6) : top == g ? (b - r) / span + 2 : (r - g) / span + 4;
    return (rot_hsv){.hue = sector / 6, .saturation = span / top, .value = top};
}

uint32_t rot_from_hsv(rot_hsv c) {
    uint32_t rgb = 0;
    for (int i = 0; i < 3; i++) {
        float sector = fmodf(c.hue * 6 + (i == 0 ? 5 : i == 1 ? 3 : 1), 6);
        float x = c.value * (1 - c.saturation * unit(fminf(sector, 4 - sector)));
        rgb = rgb << 8 | (uint32_t)lroundf(255 * x);
    }
    return rgb;
}

void rot_pick_field(rot_hsv *colour, rot_shelf_box b, float x, float y) {
    colour->saturation = unit((x - (float)b.x) / (float)b.w);
    colour->value = 1 - unit((y - (float)b.y) / (float)b.h);
}

void rot_pick_hue(rot_hsv *colour, rot_shelf_box b, float x) {
    colour->hue = fminf(.9999f, unit((x - (float)b.x) / (float)b.w));
}

static void ring(rot_canvas *c, rot_shelf_box b, float x, float y) {
    rot_shelf_box at = rot_area(b.x + (int)roundf(x * (float)b.w), b.y + (int)roundf(y * (float)b.h), 0, 0);
    rot_put(c, rot_expand(at, 7), UMBER_BORDER, 0xff000000U, 7)->p[0] = c->scale;
    rot_put(c, rot_expand(at, 6), UMBER_BORDER, UINT32_MAX, 6)->p[0] = 2 * c->scale;
}

void rot_draw_field(rot_canvas *c, rot_shelf_box b, rot_hsv colour) {
    rot_put(c, b, UMBER_FILL, rot_paint(rot_from_hsv((rot_hsv){.hue = colour.hue, .saturation = 1, .value = 1})), 0);
    rot_put(c, b, UMBER_GRADIENT, UINT32_MAX, 0)->colour2 = 0xffffff;
    umber_command *dark = rot_put(c, b, UMBER_GRADIENT, 0, 0);
    dark->colour2 = 0xff000000U;
    dark->p[0] = 90;
    ring(c, b, colour.saturation, 1 - colour.value);
}

void rot_draw_hue(rot_canvas *c, rot_shelf_box b, rot_hsv colour) {
    for (int i = 0; i < 6; i++) {
        int x = b.w * i / 6;
        rot_hsv end = {.hue = (float)i / 6, .saturation = 1, .value = 1};
        rot_shelf_box part = rot_area(b.x + x, b.y, b.w * (i + 1) / 6 - x, b.h);
        umber_command *k = rot_put(c, part, UMBER_GRADIENT, rot_paint(rot_from_hsv(end)), 0);
        end.hue = (float)(i + 1) / 6;
        k->colour2 = rot_paint(rot_from_hsv(end));
    }
    ring(c, b, colour.hue, .5f);
}

void rot_draw_derived(rot_canvas *c, rot_shelf_box b, uint32_t rgb) {
    uint32_t newer = rgb;
    for (int i = 0; i < 6; i++) {
        int x = b.w * i / 6;
        newer = i ? rot_distinct(rot_derived(rgb, (size_t)i), newer) : rgb;
        rot_put(c, rot_area(b.x + x, b.y, b.w * (i + 1) / 6 - x, b.h), UMBER_FILL, rot_paint(newer), 0);
    }
}
