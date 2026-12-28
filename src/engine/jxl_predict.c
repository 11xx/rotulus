#include "engine/jxl_predict.h"

#include <stdlib.h>

enum {
    SLOPES = 512,
    TRANSFORMS = 3,
    PREDICTORS = 3,
    SAMPLE_ROWS = 32,
    SMALL_GROUP = 64 * 1024, /* pixels below which a large tree costs more than it saves */
    TINY_GROUP = 4 * 1024,
    TOKENS = 64, /* of differences */
};

static const rot_jxl_transform transforms[TRANSFORMS] = {ROT_JXL_TRANSFORM_NONE, ROT_JXL_FROM_GREEN, ROT_JXL_YCOCG};
static const rot_jxl_predictor predictors[PREDICTORS] = {
    ROT_JXL_PREDICT_GRADIENT,
    ROT_JXL_PREDICT_WIDE,
    ROT_JXL_PREDICT_MEAN,
};

typedef int16_t lanes __attribute__((vector_size(16)));

static lanes load_lanes(const int16_t *p) {
    lanes v;
    memcpy(&v, p, sizeof v);
    return v;
}

static lanes choose(lanes mask, lanes yes, lanes no) {
    return (yes & mask) | (no & ~mask);
}

/* One of the four bytes of each pixel, or that byte less another. */
static void read_bytes(const uint8_t *in, uint32_t width, uint32_t byte, int16_t *out) {
    for (uint32_t x = 0; x < width; ++x) {
        uint32_t pixel;
        memcpy(&pixel, in + (size_t)x * 4U, sizeof pixel);
        out[x] = (int16_t)(pixel >> (byte * 8U) & 255U);
    }
}

static void read_difference(const uint8_t *in, uint32_t width, uint32_t byte, uint32_t less, int16_t *out) {
    for (uint32_t x = 0; x < width; ++x) {
        uint32_t pixel;
        memcpy(&pixel, in + (size_t)x * 4U, sizeof pixel);
        out[x] = (int16_t)((int32_t)(pixel >> (byte * 8U) & 255U) - (int32_t)(pixel >> (less * 8U) & 255U));
    }
}

static void read_row(const rot_jxl_channel *c, uint32_t y, int16_t *out) {
    enum { RED = 0, GREEN = 1, BLUE = 2, ALPHA = 3 };
    const uint8_t *in = c->group->rgba + y * c->group->stride;
    const uint32_t width = c->group->width;
    const rot_jxl_transform transform = c->prediction.transform;
    if (transform == ROT_JXL_TRANSFORM_NONE || c->number == ALPHA) {
        read_bytes(in, width, c->number, out);
    } else if (transform == ROT_JXL_FROM_GREEN && c->number == 0U) {
        read_bytes(in, width, GREEN, out);
    } else if (transform == ROT_JXL_FROM_GREEN) {
        read_difference(in, width, (c->number == 1U) ? BLUE : RED, GREEN, out);
    } else if (c->number == 1U) {
        read_difference(in, width, RED, BLUE, out);
    } else {
        int16_t orange[ROT_JXL_GROUP_DIM];
        int16_t blue[ROT_JXL_GROUP_DIM];
        read_difference(in, width, RED, BLUE, orange);
        read_bytes(in, width, BLUE, blue);
        read_bytes(in, width, GREEN, out);
        const bool brightness = c->number == 0U;
        for (uint32_t x = 0; x < width; ++x) {
            const int16_t middle = (int16_t)(blue[x] + (orange[x] >> 1));
            const int16_t green = (int16_t)(out[x] - middle);
            out[x] = brightness ? (int16_t)(middle + (green >> 1)) : green;
        }
    }
    for (uint32_t i = 0; i < ROT_JXL_ROW_PADDING; ++i) {
        out[width + i] = out[width - 1U];
    }
}

static const int16_t *row_at(rot_jxl_channel *c, uint32_t y) {
    rot_jxl_channel_row *row = &c->rows[y % 3U];
    if (row->loaded != y + 1U) {
        read_row(c, y, row->padded + ROT_JXL_ROW_PADDING);
        row->loaded = y + 1U;
    }
    return row->padded + ROT_JXL_ROW_PADDING;
}

/* A row and the two above it. At the top of the group a missing one is stood in for by the row below it. */
typedef struct neighbourhood {
    const int16_t *row;
    const int16_t *up;
    const int16_t *above;
} neighbourhood;

static neighbourhood look_at(rot_jxl_channel *c, uint32_t y) {
    neighbourhood n = {.row = row_at(c, y)};
    n.up = (y > 0U) ? row_at(c, y - 1U) : n.row;
    n.above = (y > 1U) ? row_at(c, y - 2U) : n.up;
    return n;
}

/* Prediction next to an edge, where missing neighbours are stood in for as the format says. */
static uint16_t edge_difference(rot_jxl_predictor predictor, const neighbourhood *r, uint32_t x, uint32_t y) {
    int32_t w = (x > 0U) ? r->row[x - 1U] : (y > 0U) ? r->up[0] : 0;
    int32_t n = (y > 0U) ? r->up[x] : w;
    int32_t nw = (x > 0U && y > 0U) ? r->up[x - 1U] : w;
    int32_t ne = (y > 0U) ? r->up[x + 1U] : n;
    int32_t nee = (y > 0U) ? r->up[x + 2U] : ne;
    int32_t nn = (y > 1U) ? r->above[x] : n;
    int32_t ww = (x > 1U) ? r->row[x - 2U] : w;
    int32_t guess = (predictor == ROT_JXL_PREDICT_GRADIENT) ? rot_jxl_gradient(n, w, nw)
                    : (predictor == ROT_JXL_PREDICT_MEAN)   ? (n + w) / 2
                                                            : (6 * n - 2 * nn + 7 * w + ww + nee + 3 * ne + 8) / 16;
    return (uint16_t)rot_jxl_pack_signed(r->row[x] - guess);
}

static lanes guess_lanes(rot_jxl_predictor predictor, const neighbourhood *r, uint32_t x) {
    lanes w = load_lanes(r->row + x - 1U);
    lanes n = load_lanes(r->up + x);
    if (predictor == ROT_JXL_PREDICT_GRADIENT) {
        lanes nw = load_lanes(r->up + x - 1U);
        lanes up_lower = n < w;
        lanes low = choose(up_lower, n, w);
        lanes high = choose(up_lower, w, n);
        return choose(nw < low, high, choose(nw > high, low, n + w - nw));
    }
    if (predictor == ROT_JXL_PREDICT_MEAN) {
        lanes sum = n + w;
        return (sum - (sum >> 15)) >> 1;
    }
    lanes sum = 6 * n - 2 * load_lanes(r->above + x) + 7 * w + load_lanes(r->row + x - 2U) +
                load_lanes(r->up + x + 2U) + 3 * load_lanes(r->up + x + 1U) + 8;
    return (sum + ((sum >> 15) & 15)) >> 4;
}

/* The packed differences of a row from what is predicted. */
static void predict_row(rot_jxl_predictor predictor, const neighbourhood *r, uint32_t y, uint32_t width,
                        uint16_t *out) {
    const uint32_t scalar = (y == 0U) ? width : 2U;
    for (uint32_t x = scalar; x < width; x += 8U) {
        lanes difference = load_lanes(r->row + x) - guess_lanes(predictor, r, x);
        difference = (difference << 1) ^ (difference >> 15);
        memcpy(out + x, &difference, sizeof difference);
    }
    for (uint32_t x = 0; x < scalar && x < width; ++x) {
        out[x] = edge_difference(predictor, r, x, y);
    }
}

/* How many thresholds the two slopes beside each pixel pass, added up. */
static void grade_row(const rot_jxl_channel *c, const neighbourhood *r, uint32_t y, uint8_t *out) {
    const uint32_t width = c->group->width;
    if (y == 0U || c->threshold_count == 0U) {
        memset(out, 0, width);
        return;
    }
    for (uint32_t x = 1; x < width; x += 8U) {
        lanes corner = load_lanes(r->up + x - 1U);
        lanes left = load_lanes(r->row + x - 1U) - corner;
        lanes top = corner - load_lanes(r->up + x);
        left = choose(left < 0, -left, left);
        top = choose(top < 0, -top, top);
        lanes level = {0};
        for (uint32_t i = 0; i < c->threshold_count; ++i) {
            level -= (left >= c->thresholds[i]) + (top >= c->thresholds[i]);
        }
        typedef uint8_t narrow __attribute__((vector_size(8)));
        narrow bytes = __builtin_convertvector(level, narrow);
        memcpy(out + x, &bytes, sizeof bytes);
    }
    out[0] = 0;
}

void rot_jxl_channel_get(rot_jxl_channel *c, uint32_t y, uint16_t *differences, uint8_t *levels) {
    const neighbourhood r = look_at(c, y);
    predict_row(c->prediction.predictor, &r, y, c->group->width, differences);
    grade_row(c, &r, y, levels);
}

/* Roughly the bits that these counts take in a code of their own. */
static uint64_t estimate_bits(const uint32_t *counts) {
    uint32_t tokens[TOKENS] = {0};
    uint64_t bits = 0;
    uint32_t total = 0;
    for (uint32_t v = 0; v < ROT_JXL_DIFFERENCES; ++v) {
        if (counts[v] != 0U) {
            rot_jxl_token t = rot_jxl_tokenize(rot_jxl_difference_config, v);
            tokens[t.token] += counts[v];
            bits += (uint64_t)counts[v] * t.extra_bits;
            total += counts[v];
        }
    }
    uint64_t units = 0;
    for (uint32_t i = 0; i < TOKENS; ++i) {
        units +=
            (tokens[i] == 0U) ? 0U : (uint64_t)tokens[i] * (rot_jxl_log2_units(total) - rot_jxl_log2_units(tokens[i]));
    }
    return bits + units / ROT_JXL_COST_SCALE;
}

static uint32_t sample_step(const rot_jxl_group *g) {
    return (g->height > SAMPLE_ROWS) ? g->height / SAMPLE_ROWS : 1U;
}

/* True when more than one pixel in eight of the sampled rows is like those to its left and above. */
static bool repeats(rot_jxl_channel *c) {
    const uint32_t width = c->group->width;
    const uint32_t step = sample_step(c->group);
    uint32_t repeated = 0;
    uint32_t seen = 0;
    for (uint32_t y = 1U + step / 2U; y < c->group->height; y += step) {
        const neighbourhood r = look_at(c, y);
        for (uint32_t x = 1; x < width; ++x) {
            repeated += (r.row[x] == r.row[x - 1U] && r.row[x] == r.up[x]) ? 1U : 0U;
        }
        seen += width;
    }
    return repeated > seen / 8U;
}

uint64_t rot_jxl_plan_prediction(const rot_jxl_group *g, rot_jxl_prediction *best) {
    uint64_t least = UINT64_MAX;
    const uint32_t step = sample_step(g);
    uint32_t sampled = 0;
    bool copies = false;
    for (uint32_t t = 0; t < TRANSFORMS; ++t) {
        uint64_t cost[PREDICTORS] = {0};
        for (uint32_t number = 0; number < 3U; ++number) {
            rot_jxl_channel c = {.group = g, .prediction.transform = transforms[t], .number = number};
            uint32_t counts[PREDICTORS][ROT_JXL_DIFFERENCES] = {{0}};
            sampled = 0;
            for (uint32_t y = step / 2U; y < g->height; y += step) {
                const neighbourhood r = look_at(&c, y);
                uint16_t differences[ROT_JXL_GROUP_DIM + ROT_JXL_ROW_PADDING];
                for (uint32_t p = 0; p < PREDICTORS; ++p) {
                    predict_row(predictors[p], &r, y, g->width, differences);
                    for (uint32_t x = 0; x < g->width; ++x) {
                        counts[p][differences[x]] += 1U;
                    }
                }
                sampled += 1U;
            }
            copies = (t == 0U && number == 0U) ? repeats(&c) : copies;
            for (uint32_t p = 0; p < PREDICTORS; ++p) {
                cost[p] += estimate_bits(counts[p]);
            }
        }
        for (uint32_t p = 0; p < PREDICTORS; ++p) {
            if (cost[p] < least) {
                least = cost[p];
                *best = (rot_jxl_prediction){.transform = transforms[t], .predictor = predictors[p]};
            }
        }
    }
    best->copies = copies;
    return least * g->height / sampled;
}

/* The thresholds split the slopes into parts of similar weight, the flattest being the largest. */
void rot_jxl_channel_open(rot_jxl_channel *c, const rot_jxl_group *g, rot_jxl_prediction prediction, uint32_t number) {
    static const uint8_t percent[ROT_JXL_THRESHOLDS] = {35U, 60U, 80U, 94U};
    const uint32_t pixels = g->width * g->height;
    *c = (rot_jxl_channel){.group = g, .prediction = prediction, .number = number};
    c->threshold_count = (pixels < TINY_GROUP) ? 0U : (pixels < SMALL_GROUP) ? 2U : ROT_JXL_THRESHOLDS;
    uint32_t counts[SLOPES] = {0};
    uint32_t total = 0;
    for (uint32_t y = 0; y < g->height; y += sample_step(g)) {
        const int16_t *row = row_at(c, y);
        for (uint32_t x = 1; x < g->width; ++x) {
            uint32_t slope = (uint32_t)abs(row[x] - row[x - 1U]);
            counts[slope] += 1U;
            total += (slope != 0U) ? 1U : 0U;
        }
    }
    uint32_t slope = 1;
    uint32_t below = 0;
    for (uint32_t i = 0; i < c->threshold_count; ++i) {
        uint32_t wanted = total * percent[(c->threshold_count == 2U) ? i * 2U + 1U : i] / 100U;
        for (; slope + ROT_JXL_THRESHOLDS < SLOPES && below < wanted; ++slope) {
            below += counts[slope];
        }
        c->thresholds[i] = (int16_t)slope;
        below += counts[slope++]; /* a reader refuses a question that is already answered */
    }
}
