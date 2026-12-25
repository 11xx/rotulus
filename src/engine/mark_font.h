#ifndef ROT_ENGINE_MARK_FONT_H
#define ROT_ENGINE_MARK_FONT_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static const float mf_pi = 3.14159265358979323846f;
static const float mf_deg_to_rad = 3.14159265358979323846f / 180.0f;
static const float mf_mono_advance = 0.60f;

typedef enum mf_prim_kind {
    MF_PRIM_LINE = 0,
    MF_PRIM_ARC,
    MF_PRIM_DOT,
} mf_prim_kind;

typedef struct mf_prim {
    mf_prim_kind kind;
    union {
        struct {
            float x0, y0, x1, y1;
        } line;
        struct {
            float cx, cy, rx, ry, a0, a1;
        } arc;
        struct {
            float cx, cy, scale;
        } dot;
    } u;
} mf_prim;

enum {
    MF_MAX_PRIMS = 7,
};

typedef struct mf_glyph {
    uint8_t ch;
    uint8_t count;
    float advance;
    float ink_center;
    mf_prim prims[MF_MAX_PRIMS];
} mf_glyph;

typedef struct mf_style {
    float em_px;
    bool bold;
    bool mono;
    uint32_t color;
} mf_style;

typedef struct mf_canvas {
    uint8_t *rgba;
    uint32_t width;
    uint32_t height;
    size_t stride;
} mf_canvas;

#define MF_LN(ax, ay, bx, by)                                                                                          \
    {                                                                                                                  \
        .kind = MF_PRIM_LINE,                                                                                          \
        .u.line = {.x0 = (ax), .y0 = (ay), .x1 = (bx), .y1 = (by)},                                                    \
    }
#define MF_AR(acx, acy, arx, ary, aa0, aa1)                                                                            \
    {                                                                                                                  \
        .kind = MF_PRIM_ARC,                                                                                           \
        .u.arc = {.cx = (acx), .cy = (acy), .rx = (arx), .ry = (ary), .a0 = (aa0), .a1 = (aa1)},                       \
    }
#define MF_DT(acx, acy, asc)                                                                                           \
    {                                                                                                                  \
        .kind = MF_PRIM_DOT,                                                                                           \
        .u.dot = {.cx = (acx), .cy = (acy), .scale = (asc)},                                                           \
    }

/* Geometric sans stroke glyphs in em coordinates: y=0 baseline, y=0.53 x-height, y=0.72 cap. */
static const mf_glyph mf_glyphs[] = {
    {' ', 0, 0.28f, 0.14f, {{0}}},
    {'A',
     3,
     0.62f,
     0.31f,
     {MF_LN(0.07f, 0.05f, 0.31f, 0.67f), MF_LN(0.31f, 0.67f, 0.55f, 0.05f), MF_LN(0.15f, 0.25f, 0.47f, 0.25f)}},
    {'B',
     6,
     0.59f,
     0.30f,
     {MF_LN(0.10f, 0.67f, 0.10f, 0.05f), MF_LN(0.10f, 0.67f, 0.31f, 0.67f), MF_LN(0.10f, 0.38f, 0.33f, 0.38f),
      MF_LN(0.10f, 0.05f, 0.33f, 0.05f), MF_AR(0.31f, 0.525f, 0.16f, 0.145f, -90.0f, 90.0f),
      MF_AR(0.33f, 0.215f, 0.17f, 0.165f, -90.0f, 90.0f)}},
    {'C', 1, 0.62f, 0.31f, {MF_AR(0.34f, 0.36f, 0.255f, 0.322f, 40.0f, 320.0f)}},
    {'D',
     4,
     0.63f,
     0.31f,
     {MF_LN(0.10f, 0.67f, 0.10f, 0.05f), MF_LN(0.10f, 0.67f, 0.26f, 0.67f), MF_LN(0.10f, 0.05f, 0.26f, 0.05f),
      MF_AR(0.26f, 0.36f, 0.28f, 0.31f, -90.0f, 90.0f)}},
    {'E',
     4,
     0.54f,
     0.27f,
     {MF_LN(0.10f, 0.67f, 0.10f, 0.05f), MF_LN(0.10f, 0.67f, 0.46f, 0.67f), MF_LN(0.10f, 0.37f, 0.42f, 0.37f),
      MF_LN(0.10f, 0.05f, 0.47f, 0.05f)}},
    {'F',
     3,
     0.51f,
     0.26f,
     {MF_LN(0.10f, 0.67f, 0.10f, 0.05f), MF_LN(0.10f, 0.67f, 0.45f, 0.67f), MF_LN(0.10f, 0.37f, 0.40f, 0.37f)}},
    {'G',
     3,
     0.66f,
     0.33f,
     {MF_AR(0.34f, 0.36f, 0.255f, 0.322f, 38.0f, 336.0f), MF_LN(0.36f, 0.33f, 0.573f, 0.33f),
      MF_LN(0.573f, 0.33f, 0.573f, 0.05f)}},
    {'H',
     3,
     0.64f,
     0.32f,
     {MF_LN(0.10f, 0.67f, 0.10f, 0.05f), MF_LN(0.54f, 0.67f, 0.54f, 0.05f), MF_LN(0.10f, 0.37f, 0.54f, 0.37f)}},
    {'I', 1, 0.26f, 0.13f, {MF_LN(0.13f, 0.67f, 0.13f, 0.05f)}},
    {'J', 2, 0.46f, 0.24f, {MF_LN(0.36f, 0.67f, 0.36f, 0.20f), MF_AR(0.21f, 0.20f, 0.15f, 0.162f, 195.0f, 360.0f)}},
    {'K',
     3,
     0.58f,
     0.29f,
     {MF_LN(0.10f, 0.67f, 0.10f, 0.05f), MF_LN(0.50f, 0.67f, 0.11f, 0.30f), MF_LN(0.24f, 0.42f, 0.52f, 0.05f)}},
    {'L', 2, 0.50f, 0.25f, {MF_LN(0.10f, 0.67f, 0.10f, 0.05f), MF_LN(0.10f, 0.05f, 0.45f, 0.05f)}},
    {'M',
     4,
     0.78f,
     0.39f,
     {MF_LN(0.10f, 0.05f, 0.10f, 0.67f), MF_LN(0.10f, 0.67f, 0.39f, 0.17f), MF_LN(0.39f, 0.17f, 0.68f, 0.67f),
      MF_LN(0.68f, 0.67f, 0.68f, 0.05f)}},
    {'N',
     3,
     0.65f,
     0.325f,
     {MF_LN(0.10f, 0.05f, 0.10f, 0.67f), MF_LN(0.10f, 0.67f, 0.55f, 0.05f), MF_LN(0.55f, 0.05f, 0.55f, 0.67f)}},
    {'O', 1, 0.68f, 0.34f, {MF_AR(0.34f, 0.36f, 0.255f, 0.322f, 0.0f, 360.0f)}},
    {'P',
     4,
     0.57f,
     0.29f,
     {MF_LN(0.10f, 0.67f, 0.10f, 0.05f), MF_LN(0.10f, 0.67f, 0.32f, 0.67f), MF_LN(0.10f, 0.34f, 0.32f, 0.34f),
      MF_AR(0.32f, 0.505f, 0.17f, 0.165f, -90.0f, 90.0f)}},
    {'Q', 2, 0.68f, 0.34f, {MF_AR(0.34f, 0.36f, 0.255f, 0.322f, 0.0f, 360.0f), MF_LN(0.39f, 0.21f, 0.58f, 0.02f)}},
    {'R',
     5,
     0.59f,
     0.30f,
     {MF_LN(0.10f, 0.67f, 0.10f, 0.05f), MF_LN(0.10f, 0.67f, 0.32f, 0.67f), MF_LN(0.10f, 0.36f, 0.32f, 0.36f),
      MF_AR(0.32f, 0.515f, 0.165f, 0.155f, -90.0f, 90.0f), MF_LN(0.34f, 0.36f, 0.50f, 0.05f)}},
    {'S',
     3,
     0.56f,
     0.28f,
     {MF_AR(0.28f, 0.52f, 0.18f, 0.162f, 25.0f, 250.0f), MF_LN(0.218f, 0.368f, 0.347f, 0.352f),
      MF_AR(0.28f, 0.20f, 0.195f, 0.162f, 205.0f, 430.0f)}},
    {'T', 2, 0.56f, 0.28f, {MF_LN(0.04f, 0.67f, 0.52f, 0.67f), MF_LN(0.28f, 0.67f, 0.28f, 0.05f)}},
    {'U',
     3,
     0.63f,
     0.315f,
     {MF_LN(0.10f, 0.67f, 0.10f, 0.25f), MF_AR(0.315f, 0.25f, 0.215f, 0.212f, 180.0f, 360.0f),
      MF_LN(0.53f, 0.25f, 0.53f, 0.67f)}},
    {'V', 2, 0.58f, 0.29f, {MF_LN(0.06f, 0.67f, 0.29f, 0.05f), MF_LN(0.29f, 0.05f, 0.52f, 0.67f)}},
    {'W',
     4,
     0.78f,
     0.39f,
     {MF_LN(0.06f, 0.67f, 0.22f, 0.05f), MF_LN(0.22f, 0.05f, 0.39f, 0.54f), MF_LN(0.39f, 0.54f, 0.56f, 0.05f),
      MF_LN(0.56f, 0.05f, 0.72f, 0.67f)}},
    {'X', 2, 0.56f, 0.28f, {MF_LN(0.07f, 0.67f, 0.49f, 0.05f), MF_LN(0.49f, 0.67f, 0.07f, 0.05f)}},
    {'Y',
     3,
     0.56f,
     0.28f,
     {MF_LN(0.06f, 0.67f, 0.28f, 0.33f), MF_LN(0.50f, 0.67f, 0.28f, 0.33f), MF_LN(0.28f, 0.33f, 0.28f, 0.05f)}},
    {'Z',
     3,
     0.56f,
     0.28f,
     {MF_LN(0.08f, 0.67f, 0.48f, 0.67f), MF_LN(0.48f, 0.67f, 0.08f, 0.05f), MF_LN(0.08f, 0.05f, 0.48f, 0.05f)}},
    {'a', 2, 0.54f, 0.27f, {MF_AR(0.265f, 0.265f, 0.185f, 0.227f, 0.0f, 360.0f), MF_LN(0.45f, 0.48f, 0.45f, 0.05f)}},
    {'b', 2, 0.56f, 0.28f, {MF_LN(0.10f, 0.71f, 0.10f, 0.05f), MF_AR(0.285f, 0.265f, 0.185f, 0.227f, 0.0f, 360.0f)}},
    {'c', 1, 0.50f, 0.26f, {MF_AR(0.27f, 0.265f, 0.19f, 0.227f, 40.0f, 320.0f)}},
    {'d', 2, 0.56f, 0.28f, {MF_AR(0.275f, 0.265f, 0.185f, 0.227f, 0.0f, 360.0f), MF_LN(0.46f, 0.71f, 0.46f, 0.05f)}},
    {'e',
     2,
     0.53f,
     0.265f,
     {MF_LN(0.085f, 0.285f, 0.458f, 0.285f), MF_AR(0.268f, 0.265f, 0.19f, 0.227f, 5.0f, 318.0f)}},
    {'f',
     3,
     0.34f,
     0.18f,
     {MF_LN(0.16f, 0.58f, 0.16f, 0.05f), MF_AR(0.27f, 0.58f, 0.11f, 0.13f, 75.0f, 180.0f),
      MF_LN(0.06f, 0.46f, 0.29f, 0.46f)}},
    {'g',
     3,
     0.56f,
     0.28f,
     {MF_AR(0.275f, 0.265f, 0.185f, 0.227f, 0.0f, 360.0f), MF_LN(0.46f, 0.48f, 0.46f, -0.02f),
      MF_AR(0.28f, -0.02f, 0.18f, 0.145f, 212.0f, 360.0f)}},
    {'h',
     3,
     0.53f,
     0.265f,
     {MF_LN(0.10f, 0.71f, 0.10f, 0.05f), MF_AR(0.265f, 0.32f, 0.165f, 0.172f, 0.0f, 180.0f),
      MF_LN(0.43f, 0.32f, 0.43f, 0.05f)}},
    {'i', 2, 0.24f, 0.12f, {MF_LN(0.12f, 0.48f, 0.12f, 0.05f), MF_DT(0.12f, 0.66f, 1.25f)}},
    {'j',
     3,
     0.27f,
     0.14f,
     {MF_LN(0.16f, 0.48f, 0.16f, -0.05f), MF_AR(0.06f, -0.05f, 0.10f, 0.11f, 250.0f, 360.0f),
      MF_DT(0.16f, 0.66f, 1.25f)}},
    {'k',
     3,
     0.50f,
     0.26f,
     {MF_LN(0.10f, 0.71f, 0.10f, 0.05f), MF_LN(0.43f, 0.48f, 0.12f, 0.23f), MF_LN(0.22f, 0.31f, 0.44f, 0.05f)}},
    {'l', 1, 0.24f, 0.12f, {MF_LN(0.12f, 0.71f, 0.12f, 0.05f)}},
    {'m',
     5,
     0.77f,
     0.385f,
     {MF_LN(0.10f, 0.48f, 0.10f, 0.05f), MF_AR(0.242f, 0.34f, 0.142f, 0.152f, 0.0f, 180.0f),
      MF_LN(0.385f, 0.34f, 0.385f, 0.05f), MF_AR(0.527f, 0.34f, 0.142f, 0.152f, 0.0f, 180.0f),
      MF_LN(0.67f, 0.34f, 0.67f, 0.05f)}},
    {'n',
     3,
     0.53f,
     0.265f,
     {MF_LN(0.10f, 0.48f, 0.10f, 0.05f), MF_AR(0.265f, 0.32f, 0.165f, 0.172f, 0.0f, 180.0f),
      MF_LN(0.43f, 0.32f, 0.43f, 0.05f)}},
    {'o', 1, 0.55f, 0.275f, {MF_AR(0.275f, 0.265f, 0.195f, 0.227f, 0.0f, 360.0f)}},
    {'p', 2, 0.56f, 0.28f, {MF_LN(0.10f, 0.48f, 0.10f, -0.16f), MF_AR(0.285f, 0.265f, 0.185f, 0.227f, 0.0f, 360.0f)}},
    {'q', 2, 0.56f, 0.28f, {MF_AR(0.275f, 0.265f, 0.185f, 0.227f, 0.0f, 360.0f), MF_LN(0.46f, 0.48f, 0.46f, -0.16f)}},
    {'r', 2, 0.35f, 0.19f, {MF_LN(0.10f, 0.48f, 0.10f, 0.05f), MF_AR(0.26f, 0.32f, 0.16f, 0.172f, 75.0f, 180.0f)}},
    {'s',
     3,
     0.47f,
     0.235f,
     {MF_AR(0.235f, 0.38f, 0.142f, 0.112f, 18.0f, 250.0f), MF_LN(0.186f, 0.275f, 0.288f, 0.255f),
      MF_AR(0.235f, 0.15f, 0.155f, 0.112f, 198.0f, 430.0f)}},
    {'t',
     3,
     0.35f,
     0.18f,
     {MF_LN(0.16f, 0.63f, 0.16f, 0.16f), MF_AR(0.27f, 0.16f, 0.11f, 0.122f, 180.0f, 290.0f),
      MF_LN(0.06f, 0.46f, 0.29f, 0.46f)}},
    {'u',
     3,
     0.53f,
     0.265f,
     {MF_LN(0.10f, 0.48f, 0.10f, 0.21f), MF_AR(0.265f, 0.21f, 0.165f, 0.172f, 180.0f, 360.0f),
      MF_LN(0.43f, 0.48f, 0.43f, 0.05f)}},
    {'v', 2, 0.48f, 0.24f, {MF_LN(0.06f, 0.48f, 0.24f, 0.05f), MF_LN(0.24f, 0.05f, 0.42f, 0.48f)}},
    {'w',
     4,
     0.70f,
     0.35f,
     {MF_LN(0.06f, 0.48f, 0.19f, 0.05f), MF_LN(0.19f, 0.05f, 0.35f, 0.43f), MF_LN(0.35f, 0.43f, 0.51f, 0.05f),
      MF_LN(0.51f, 0.05f, 0.64f, 0.48f)}},
    {'x', 2, 0.48f, 0.24f, {MF_LN(0.07f, 0.48f, 0.41f, 0.05f), MF_LN(0.41f, 0.48f, 0.07f, 0.05f)}},
    {'y',
     3,
     0.49f,
     0.245f,
     {MF_LN(0.06f, 0.48f, 0.245f, 0.05f), MF_LN(0.43f, 0.48f, 0.20f, -0.09f),
      MF_AR(0.13f, -0.09f, 0.07f, 0.07f, 240.0f, 360.0f)}},
    {'z',
     3,
     0.46f,
     0.23f,
     {MF_LN(0.07f, 0.48f, 0.39f, 0.48f), MF_LN(0.39f, 0.48f, 0.07f, 0.05f), MF_LN(0.07f, 0.05f, 0.39f, 0.05f)}},
    {'0', 1, 0.56f, 0.28f, {MF_AR(0.28f, 0.36f, 0.19f, 0.322f, 0.0f, 360.0f)}},
    {'1',
     3,
     0.56f,
     0.28f,
     {MF_LN(0.14f, 0.56f, 0.28f, 0.67f), MF_LN(0.28f, 0.67f, 0.28f, 0.05f), MF_LN(0.14f, 0.05f, 0.42f, 0.05f)}},
    {'2',
     3,
     0.56f,
     0.28f,
     {MF_AR(0.28f, 0.515f, 0.18f, 0.167f, -20.0f, 175.0f), MF_LN(0.449f, 0.458f, 0.095f, 0.05f),
      MF_LN(0.095f, 0.05f, 0.475f, 0.05f)}},
    {'3',
     3,
     0.56f,
     0.28f,
     {MF_AR(0.27f, 0.525f, 0.17f, 0.157f, -90.0f, 162.0f), MF_LN(0.22f, 0.368f, 0.27f, 0.368f),
      MF_AR(0.27f, 0.205f, 0.195f, 0.167f, -162.0f, 90.0f)}},
    {'4',
     3,
     0.56f,
     0.28f,
     {MF_LN(0.38f, 0.05f, 0.38f, 0.67f), MF_LN(0.38f, 0.67f, 0.08f, 0.24f), MF_LN(0.08f, 0.24f, 0.49f, 0.24f)}},
    {'5',
     4,
     0.56f,
     0.28f,
     {MF_LN(0.13f, 0.67f, 0.45f, 0.67f), MF_LN(0.13f, 0.67f, 0.11f, 0.39f), MF_LN(0.11f, 0.39f, 0.155f, 0.39f),
      MF_AR(0.275f, 0.235f, 0.195f, 0.197f, -158.0f, 128.0f)}},
    {'6',
     2,
     0.56f,
     0.28f,
     {MF_AR(0.285f, 0.235f, 0.19f, 0.197f, 0.0f, 360.0f), MF_AR(0.34f, 0.365f, 0.245f, 0.317f, 65.0f, 200.0f)}},
    {'7', 2, 0.56f, 0.28f, {MF_LN(0.09f, 0.67f, 0.48f, 0.67f), MF_LN(0.48f, 0.67f, 0.21f, 0.05f)}},
    {'8',
     2,
     0.56f,
     0.28f,
     {MF_AR(0.28f, 0.525f, 0.165f, 0.157f, 0.0f, 360.0f), MF_AR(0.28f, 0.205f, 0.195f, 0.167f, 0.0f, 360.0f)}},
    {'9',
     2,
     0.56f,
     0.28f,
     {MF_AR(0.275f, 0.485f, 0.19f, 0.197f, 0.0f, 360.0f), MF_AR(0.22f, 0.355f, 0.245f, 0.317f, 245.0f, 380.0f)}},
    {'.', 1, 0.25f, 0.125f, {MF_DT(0.125f, 0.06f, 1.35f)}},
    {',', 2, 0.26f, 0.13f, {MF_DT(0.135f, 0.07f, 1.25f), MF_LN(0.145f, 0.06f, 0.095f, -0.07f)}},
    {':', 2, 0.26f, 0.13f, {MF_DT(0.13f, 0.42f, 1.3f), MF_DT(0.13f, 0.06f, 1.3f)}},
    {';',
     3,
     0.27f,
     0.135f,
     {MF_DT(0.14f, 0.42f, 1.3f), MF_DT(0.14f, 0.07f, 1.25f), MF_LN(0.15f, 0.06f, 0.10f, -0.07f)}},
    {'-', 1, 0.36f, 0.18f, {MF_LN(0.07f, 0.29f, 0.29f, 0.29f)}},
    {'_', 1, 0.52f, 0.26f, {MF_LN(0.04f, -0.08f, 0.48f, -0.08f)}},
    {'/', 1, 0.40f, 0.20f, {MF_LN(0.08f, -0.04f, 0.32f, 0.72f)}},
    {'(', 1, 0.32f, 0.16f, {MF_AR(0.36f, 0.33f, 0.24f, 0.44f, 130.0f, 230.0f)}},
    {')', 1, 0.32f, 0.16f, {MF_AR(-0.04f, 0.33f, 0.24f, 0.44f, -50.0f, 50.0f)}},
    {'#',
     4,
     0.58f,
     0.29f,
     {MF_LN(0.18f, 0.05f, 0.25f, 0.67f), MF_LN(0.36f, 0.05f, 0.43f, 0.67f), MF_LN(0.07f, 0.46f, 0.51f, 0.46f),
      MF_LN(0.05f, 0.25f, 0.49f, 0.25f)}},
    {'=', 2, 0.54f, 0.27f, {MF_LN(0.08f, 0.42f, 0.46f, 0.42f), MF_LN(0.08f, 0.22f, 0.46f, 0.22f)}},
    {'+', 2, 0.54f, 0.27f, {MF_LN(0.08f, 0.32f, 0.46f, 0.32f), MF_LN(0.27f, 0.13f, 0.27f, 0.51f)}},
    {'!', 2, 0.26f, 0.13f, {MF_LN(0.13f, 0.67f, 0.13f, 0.22f), MF_DT(0.13f, 0.06f, 1.3f)}},
    {'?',
     3,
     0.48f,
     0.24f,
     {MF_AR(0.24f, 0.525f, 0.155f, 0.157f, -90.0f, 170.0f), MF_LN(0.24f, 0.368f, 0.24f, 0.22f),
      MF_DT(0.24f, 0.06f, 1.3f)}},
};

#undef MF_LN
#undef MF_AR
#undef MF_DT

typedef struct mf_kern_pair {
    uint8_t left;
    uint8_t right;
    float delta;
} mf_kern_pair;

static const mf_kern_pair mf_kerns[] = {
    {'T', 'h', -0.02f}, {'T', 'e', -0.05f}, {'T', 'o', -0.05f},  {'T', 'a', -0.05f}, {'T', 'r', -0.04f},
    {'W', 'h', -0.02f}, {'W', 'a', -0.04f}, {'W', 'e', -0.04f},  {'W', 'o', -0.04f}, {'R', 'o', -0.02f},
    {'r', 'e', -0.02f}, {'r', 'o', -0.02f}, {'r', 'a', -0.02f},  {'r', '.', -0.06f}, {'r', ',', -0.06f},
    {'f', 'o', -0.02f}, {'f', '.', -0.04f}, {'v', 'e', -0.02f},  {'w', 'e', -0.02f}, {'w', 's', -0.02f},
    {'y', ' ', -0.02f}, {'y', '.', -0.05f}, {'y', ',', -0.05f},  {'t', 'o', -0.02f}, {'t', 'e', -0.02f},
    {'a', 'v', -0.02f}, {'a', 'y', -0.02f}, {'o', 'w', -0.015f}, {'e', 'r', -0.01f}, {'B', 'r', -0.015f},
};

static const mf_glyph *mf_find_glyph(uint8_t ch) {
    size_t n = sizeof mf_glyphs / sizeof mf_glyphs[0];
    for (size_t i = 0; i < n; ++i) {
        if (mf_glyphs[i].ch == ch) {
            return &mf_glyphs[i];
        }
    }
    return &mf_glyphs[0];
}

static float mf_kern(uint8_t left, uint8_t right, bool mono) {
    if (mono || left == 0U || right == 0U) {
        return 0.0f;
    }
    size_t n = sizeof mf_kerns / sizeof mf_kerns[0];
    for (size_t i = 0; i < n; ++i) {
        if (mf_kerns[i].left == left && mf_kerns[i].right == right) {
            return mf_kerns[i].delta;
        }
    }
    return 0.0f;
}

static float mf_stroke_radius(const mf_style *style) {
    float frac = style->bold ? (style->mono ? 0.052f : 0.056f) : 0.044f;
    float r = style->em_px * frac;
    float floor_r = style->bold ? 0.68f : 0.56f;
    return r < floor_r ? floor_r : r;
}

static float mf_measure_text(const char *text, size_t len, const mf_style *style) {
    float x = 0.0f;
    uint8_t prev = 0U;
    for (size_t i = 0; i < len; ++i) {
        uint8_t ch = (uint8_t)text[i];
        const mf_glyph *g = mf_find_glyph(ch);
        x += mf_kern(prev, ch, style->mono) * style->em_px;
        x += (style->mono ? mf_mono_advance : g->advance) * style->em_px;
        prev = ch;
    }
    return x;
}

/* Pre-transformed primitive in pixel coordinates for fast inner-loop SDF evaluation. */
typedef struct mf_px_prim {
    mf_prim_kind kind;
    float a, b, c, d;
    float a0, a1;
    float ex0, ey0, ex1, ey1;
    bool full_circle;
} mf_px_prim;

static float mf_dist_line(float px, float py, const mf_px_prim *p) {
    float vx = p->c - p->a;
    float vy = p->d - p->b;
    float wx = px - p->a;
    float wy = py - p->b;
    float len2 = vx * vx + vy * vy;
    float t = (len2 > 1e-8f) ? ((wx * vx + wy * vy) / len2) : 0.0f;
    if (t < 0.0f) {
        t = 0.0f;
    } else if (t > 1.0f) {
        t = 1.0f;
    }
    float dx = wx - t * vx;
    float dy = wy - t * vy;
    return sqrtf(dx * dx + dy * dy);
}

static float mf_dist_arc(float px, float py, const mf_px_prim *p) {
    float dx = px - p->a;
    float dy = p->b - py; /* flipped back to y-up math space */
    float rx = p->c;
    float ry = p->d;
    float t = atan2f(dy * rx, dx * ry);
    float two_pi = 2.0f * mf_pi;
    while (t < p->a0) {
        t += two_pi;
    }
    while (t >= p->a0 + two_pi) {
        t -= two_pi;
    }
    if (!p->full_circle && t > p->a1) {
        float mid = 0.5f * (p->a1 + p->a0 + two_pi);
        t = (t < mid) ? p->a1 : p->a0;
    }
    if (fabsf(rx - ry) > 1e-3f && (p->full_circle || (t > p->a0 && t < p->a1))) {
        for (int iter = 0; iter < 2; ++iter) {
            float ct = cosf(t);
            float st = sinf(t);
            float ex = rx * ct - dx;
            float ey = ry * st - dy;
            float g = -ex * rx * st + ey * ry * ct;
            float gp = rx * rx * st * st + ry * ry * ct * ct - ex * rx * ct - ey * ry * st;
            if (gp > 1e-4f) {
                t -= g / gp;
                if (!p->full_circle) {
                    if (t < p->a0) {
                        t = p->a0;
                    } else if (t > p->a1) {
                        t = p->a1;
                    }
                }
            }
        }
    }
    float cx = rx * cosf(t) - dx;
    float cy = ry * sinf(t) - dy;
    float best = cx * cx + cy * cy;
    if (!p->full_circle) {
        float d0x = px - p->ex0;
        float d0y = py - p->ey0;
        float d0 = d0x * d0x + d0y * d0y;
        float d1x = px - p->ex1;
        float d1y = py - p->ey1;
        float d1 = d1x * d1x + d1y * d1y;
        if (d0 < best) {
            best = d0;
        }
        if (d1 < best) {
            best = d1;
        }
    }
    return sqrtf(best);
}

static float mf_glyph_sdf(float px, float py, const mf_px_prim *prims, uint8_t count, float r) {
    float best = 1e6f;
    for (uint8_t i = 0; i < count; ++i) {
        float d = 1e6f;
        if (prims[i].kind == MF_PRIM_LINE) {
            d = mf_dist_line(px, py, &prims[i]) - r;
        } else if (prims[i].kind == MF_PRIM_ARC) {
            d = mf_dist_arc(px, py, &prims[i]) - r;
        } else {
            float dx = px - prims[i].a;
            float dy = py - prims[i].b;
            d = sqrtf(dx * dx + dy * dy) - prims[i].c;
        }
        if (d < best) {
            best = d;
        }
    }
    return best;
}

static void mf_blend_px(uint8_t *dst, uint32_t col, float cov) {
    if (cov <= 0.0f) {
        return;
    }
    if (cov >= 1.0f) {
        dst[0] = (uint8_t)(col & 0xFFU);
        dst[1] = (uint8_t)((col >> 8) & 0xFFU);
        dst[2] = (uint8_t)((col >> 16) & 0xFFU);
        dst[3] = 255U;
        return;
    }
    /* Gamma-2.0 linear-light blend keeps dark ink crisp against light parchment. */
    float fg_r = (float)(col & 0xFFU);
    float fg_g = (float)((col >> 8) & 0xFFU);
    float fg_b = (float)((col >> 16) & 0xFFU);
    float bg_r = (float)dst[0];
    float bg_g = (float)dst[1];
    float bg_b = (float)dst[2];
    float inv = 1.0f - cov;
    dst[0] = (uint8_t)lroundf(sqrtf(bg_r * bg_r * inv + fg_r * fg_r * cov));
    dst[1] = (uint8_t)lroundf(sqrtf(bg_g * bg_g * inv + fg_g * fg_g * cov));
    dst[2] = (uint8_t)lroundf(sqrtf(bg_b * bg_b * inv + fg_b * fg_b * cov));
    dst[3] = 255U;
}

static void mf_prepare_glyph(const mf_glyph *g, float origin_x, float baseline_y, float em, float r,
                             mf_px_prim out[MF_MAX_PRIMS], int *min_x, int *min_y, int *max_x, int *max_y) {
    float x0 = 1e6f;
    float y0 = 1e6f;
    float x1 = -1e6f;
    float y1 = -1e6f;
    for (uint8_t i = 0; i < g->count; ++i) {
        const mf_prim *s = &g->prims[i];
        mf_px_prim *p = &out[i];
        *p = (mf_px_prim){.kind = s->kind};
        if (s->kind == MF_PRIM_LINE) {
            p->a = origin_x + s->u.line.x0 * em;
            p->b = baseline_y - s->u.line.y0 * em;
            p->c = origin_x + s->u.line.x1 * em;
            p->d = baseline_y - s->u.line.y1 * em;
            float lx0 = p->a < p->c ? p->a : p->c;
            float lx1 = p->a > p->c ? p->a : p->c;
            float ly0 = p->b < p->d ? p->b : p->d;
            float ly1 = p->b > p->d ? p->b : p->d;
            if (lx0 - r < x0) {
                x0 = lx0 - r;
            }
            if (lx1 + r > x1) {
                x1 = lx1 + r;
            }
            if (ly0 - r < y0) {
                y0 = ly0 - r;
            }
            if (ly1 + r > y1) {
                y1 = ly1 + r;
            }
        } else if (s->kind == MF_PRIM_ARC) {
            p->a = origin_x + s->u.arc.cx * em;
            p->b = baseline_y - s->u.arc.cy * em;
            p->c = s->u.arc.rx * em;
            p->d = s->u.arc.ry * em;
            p->a0 = s->u.arc.a0 * mf_deg_to_rad;
            p->a1 = s->u.arc.a1 * mf_deg_to_rad;
            p->full_circle = (s->u.arc.a1 - s->u.arc.a0) >= 359.5f;
            p->ex0 = p->a + p->c * cosf(p->a0);
            p->ey0 = p->b - p->d * sinf(p->a0);
            p->ex1 = p->a + p->c * cosf(p->a1);
            p->ey1 = p->b - p->d * sinf(p->a1);
            if (p->a - p->c - r < x0) {
                x0 = p->a - p->c - r;
            }
            if (p->a + p->c + r > x1) {
                x1 = p->a + p->c + r;
            }
            if (p->b - p->d - r < y0) {
                y0 = p->b - p->d - r;
            }
            if (p->b + p->d + r > y1) {
                y1 = p->b + p->d + r;
            }
        } else {
            p->a = origin_x + s->u.dot.cx * em;
            p->b = baseline_y - s->u.dot.cy * em;
            p->c = r * s->u.dot.scale;
            if (p->a - p->c < x0) {
                x0 = p->a - p->c;
            }
            if (p->a + p->c > x1) {
                x1 = p->a + p->c;
            }
            if (p->b - p->c < y0) {
                y0 = p->b - p->c;
            }
            if (p->b + p->c > y1) {
                y1 = p->b + p->c;
            }
        }
    }
    *min_x = (int)floorf(x0 - 1.0f);
    *min_y = (int)floorf(y0 - 1.0f);
    *max_x = (int)ceilf(x1 + 1.0f);
    *max_y = (int)ceilf(y1 + 1.0f);
}

static void mf_draw_glyph(const mf_canvas *cv, const mf_glyph *g, float origin_x, float baseline_y,
                          const mf_style *style, float clip_x1) {
    if (g->count == 0U) {
        return;
    }
    float r = mf_stroke_radius(style);
    mf_px_prim prims[MF_MAX_PRIMS];
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
    mf_prepare_glyph(g, origin_x, baseline_y, style->em_px, r, prims, &x0, &y0, &x1, &y1);

    int max_w = (int)cv->width;
    int clip_end = (int)ceilf(clip_x1);
    if (clip_end < max_w) {
        max_w = clip_end;
    }
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 > max_w) {
        x1 = max_w;
    }
    if (y1 > (int)cv->height) {
        y1 = (int)cv->height;
    }

    for (int py = y0; py < y1; ++py) {
        uint8_t *row = cv->rgba + (size_t)py * cv->stride;
        float cy = (float)py + 0.5f;
        for (int px = x0; px < x1; ++px) {
            float cx = (float)px + 0.5f;
            float dc = mf_glyph_sdf(cx, cy, prims, g->count, r);
            if (dc > 0.72f) {
                continue;
            }
            if (dc < -0.72f) {
                mf_blend_px(row + (size_t)px * 4U, style->color, 1.0f);
                continue;
            }
            uint32_t hits = 0U;
            for (int sy = 0; sy < 4; ++sy) {
                float qy = (float)py + ((float)sy + 0.5f) * 0.25f;
                for (int sx = 0; sx < 4; ++sx) {
                    float qx = (float)px + ((float)sx + 0.5f) * 0.25f;
                    if (mf_glyph_sdf(qx, qy, prims, g->count, r) <= 0.0f) {
                        hits += 1U;
                    }
                }
            }
            if (hits > 0U) {
                mf_blend_px(row + (size_t)px * 4U, style->color, (float)hits * (1.0f / 16.0f));
            }
        }
    }
}

static void mf_draw_text(const mf_canvas *cv, float x, float baseline_y, float max_w, const char *text, size_t len,
                         const mf_style *style) {
    float pen = x;
    float clip_x1 = x + max_w;
    float snapped_y = floorf(baseline_y + 0.5f);
    uint8_t prev = 0U;
    for (size_t i = 0; i < len; ++i) {
        uint8_t ch = (uint8_t)text[i];
        const mf_glyph *g = mf_find_glyph(ch);
        pen += mf_kern(prev, ch, style->mono) * style->em_px;
        float adv = (style->mono ? mf_mono_advance : g->advance) * style->em_px;
        float gx = pen;
        if (style->mono) {
            gx += (0.5f * mf_mono_advance - g->ink_center) * style->em_px;
        }
        mf_draw_glyph(cv, g, gx, snapped_y, style, clip_x1);
        pen += adv;
        prev = ch;
        if (pen > clip_x1 + style->em_px) {
            break;
        }
    }
}

static void mf_ellipsize_text(const char *src, float max_w, const mf_style *style, char *out, size_t cap) {
    if (cap == 0U) {
        return;
    }
    size_t slen = strlen(src);
    if (mf_measure_text(src, slen, style) <= max_w) {
        size_t n = slen < cap - 1U ? slen : cap - 1U;
        memcpy(out, src, n);
        out[n] = '\0';
        return;
    }
    float dots_w = mf_measure_text("...", 3U, style);
    if (dots_w > max_w || cap < 4U) {
        out[0] = '\0';
        return;
    }
    size_t best = 0U;
    for (size_t k = 1U; k <= slen && k + 3U < cap; ++k) {
        if (mf_measure_text(src, k, style) + dots_w <= max_w) {
            best = k;
        } else {
            break;
        }
    }
    while (best > 0U && src[best - 1U] == ' ') {
        best -= 1U;
    }
    if (best > 0U) {
        memcpy(out, src, best);
    }
    memcpy(out + best, "...", 4U);
}

static float mf_rounded_rect_sdf(float px, float py, float cx, float cy, float hx, float hy, float rad) {
    float qx = fabsf(px - cx) - (hx - rad);
    float qy = fabsf(py - cy) - (hy - rad);
    float ox = qx > 0.0f ? qx : 0.0f;
    float oy = qy > 0.0f ? qy : 0.0f;
    float inside = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (inside < 0.0f ? inside : 0.0f) - rad;
}

static void mf_draw_rounded_border(const mf_canvas *cv, float x, float y, float w, float h, float rad, float border_w,
                                   uint32_t color) {
    float cx = x + w * 0.5f;
    float cy = y + h * 0.5f;
    float hx = w * 0.5f;
    float hy = h * 0.5f;
    float half_b = border_w * 0.5f;
    int x0 = (int)floorf(x - 1.0f);
    int y0 = (int)floorf(y - 1.0f);
    int x1 = (int)ceilf(x + w + 1.0f);
    int y1 = (int)ceilf(y + h + 1.0f);
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 > (int)cv->width) {
        x1 = (int)cv->width;
    }
    if (y1 > (int)cv->height) {
        y1 = (int)cv->height;
    }

    for (int py = y0; py < y1; ++py) {
        uint8_t *row = cv->rgba + (size_t)py * cv->stride;
        float qcy = (float)py + 0.5f;
        for (int px = x0; px < x1; ++px) {
            float qcx = (float)px + 0.5f;
            float d = fabsf(mf_rounded_rect_sdf(qcx, qcy, cx, cy, hx, hy, rad) + half_b) - half_b;
            if (d > 0.72f) {
                continue;
            }
            if (d < -0.72f) {
                mf_blend_px(row + (size_t)px * 4U, color, 1.0f);
                continue;
            }
            uint32_t hits = 0U;
            for (int sy = 0; sy < 4; ++sy) {
                float syf = (float)py + ((float)sy + 0.5f) * 0.25f;
                for (int sx = 0; sx < 4; ++sx) {
                    float sxf = (float)px + ((float)sx + 0.5f) * 0.25f;
                    float sd = fabsf(mf_rounded_rect_sdf(sxf, syf, cx, cy, hx, hy, rad) + half_b) - half_b;
                    if (sd <= 0.0f) {
                        hits += 1U;
                    }
                }
            }
            if (hits > 0U) {
                mf_blend_px(row + (size_t)px * 4U, color, (float)hits * (1.0f / 16.0f));
            }
        }
    }
}

#endif
