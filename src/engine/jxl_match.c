#include "engine/jxl_match.h"

#include <stdlib.h>
#include <string.h>

enum {
    HASH_BITS = 15,
    WINDOW = 1 << 19, /* pixels back to which the search goes, further only by a distance used before */
    SEARCH_STEPS = 48,
    MANY_COLOURS = 1024,
    MANY_COLOURS_SEARCH_STEPS = 16, /* where four equal pixels in a row are less often a coincidence */
    PREDICTED_SEARCH_STEPS = 8, /* where values are differences, which repeat by chance */
    GOOD_MATCH = 16, /* leaves a quarter of the search */
    LONG_MATCH = 32, /* taken at once, without weighing it against shorter ones */
    ENOUGH_MATCH = 4000, /* ends the search */
    SURE_MATCH = 12, /* leaves only copies of nearly its length worth weighing */
    SURE_SLACK = 6,
    SEGMENT = 4096,
    TRIM = 2, /* pixels a long copy may give up at its end to what follows */
    PATIENCE = 16, /* fruitless searches until the search begins to skip pixels */
    MAX_PAUSE = 7,
    RECENT = 4,
    STEP_MASK = (1 << 21) - 1,
    NEAR_ROWS = 8,
    NEAR_COLUMNS = 16,
    COST_NONE = UINT32_MAX / 2U,
    SHORT_LENGTHS = LONG_MATCH + 1,
    USUAL_LENGTH_COST = 6 * ROT_JXL_COST_SCALE,
    FIRST_REFRESH = 128, /* copies until the first estimate of what they cost */
    REFRESH = 2048,
};

typedef struct arrival {
    uint16_t length; /* 0 for a literal */
    uint32_t distance;
} arrival;

struct rot_jxl_matcher {
    uint32_t head[1U << HASH_BITS]; /* position + 1 */
    uint32_t previous[WINDOW]; /* by position modulo the window, the one before it with the same start, plus one */
    uint8_t near_code[NEAR_ROWS][NEAR_COLUMNS]; /* column + 7 */
    /* The segment being decided. */
    uint32_t cost[SEGMENT + 2 * LONG_MATCH + 1];
    arrival from[SEGMENT + 2 * LONG_MATCH + 1];
    /* What symbols cost, from the ones chosen so far. */
    uint16_t literal_cost[ROT_JXL_ALPHABET];
    uint16_t length_cost[SHORT_LENGTHS];
    uint16_t length_token_cost[ROT_JXL_LENGTH_TOKENS];
    uint16_t distance_token_cost[ROT_JXL_DISTANCE_TOKENS];
    uint32_t next_refresh;
};

typedef struct search {
    rot_jxl_matcher *m;
    const rot_jxl_plane *plane;
    const uint16_t *pixels;
    uint32_t n;
    uint32_t width;
    uint32_t unit;
    uint32_t steps; /* places looked at in one search */
    rot_jxl_plan *plan;
    uint32_t inserted;
    uint32_t literals; /* since the last copy */
    uint32_t matches;
    uint32_t usual_literal; /* what one costs on average */
    uint32_t misses; /* searches since one was worth its time */
    uint32_t pause; /* pixels until the next search */
    uint32_t recent[RECENT]; /* distances of the last long copies that were neither the row above nor a run */
} search;

typedef struct match {
    uint32_t length;
    uint32_t distance; /* as written */
    uint32_t cost;
} match;

/* Column and row of each short distance code, as in lossless WebP. */
static const int8_t near_places[ROT_JXL_NEAR_DISTANCES][2] = {
    {0, 1},  {1, 0},  {1, 1},  {-1, 1}, {0, 2},  {2, 0},  {1, 2},  {-1, 2}, {2, 1},  {-2, 1}, {2, 2}, {-2, 2},
    {0, 3},  {3, 0},  {1, 3},  {-1, 3}, {3, 1},  {-3, 1}, {2, 3},  {-2, 3}, {3, 2},  {-3, 2}, {0, 4}, {4, 0},
    {1, 4},  {-1, 4}, {4, 1},  {-4, 1}, {3, 3},  {-3, 3}, {2, 4},  {-2, 4}, {4, 2},  {-4, 2}, {0, 5}, {3, 4},
    {-3, 4}, {4, 3},  {-4, 3}, {5, 0},  {1, 5},  {-1, 5}, {5, 1},  {-5, 1}, {2, 5},  {-2, 5}, {5, 2}, {-5, 2},
    {4, 4},  {-4, 4}, {3, 5},  {-3, 5}, {5, 3},  {-5, 3}, {0, 6},  {6, 0},  {1, 6},  {-1, 6}, {6, 1}, {-6, 1},
    {2, 6},  {-2, 6}, {6, 2},  {-6, 2}, {4, 5},  {-4, 5}, {5, 4},  {-5, 4}, {3, 6},  {-3, 6}, {6, 3}, {-6, 3},
    {0, 7},  {7, 0},  {1, 7},  {-1, 7}, {5, 5},  {-5, 5}, {7, 1},  {-7, 1}, {4, 6},  {-4, 6}, {6, 4}, {-6, 4},
    {2, 7},  {-2, 7}, {7, 2},  {-7, 2}, {3, 7},  {-3, 7}, {7, 3},  {-7, 3}, {5, 6},  {-5, 6}, {6, 5}, {-6, 5},
    {8, 0},  {4, 7},  {-4, 7}, {7, 4},  {-7, 4}, {8, 1},  {8, 2},  {6, 6},  {-6, 6}, {8, 3},  {5, 7}, {-5, 7},
    {7, 5},  {-7, 5}, {8, 4},  {6, 7},  {-6, 7}, {7, 6},  {-7, 6}, {8, 5},  {7, 7},  {-7, 7}, {8, 6}, {8, 7},
};

rot_jxl_matcher *rot_jxl_matcher_open(void) {
    rot_jxl_matcher *m = malloc(sizeof *m);
    if (m == NULL) {
        return NULL;
    }
    memset(m->near_code, UINT8_MAX, sizeof m->near_code);
    for (uint32_t i = 0; i < ROT_JXL_NEAR_DISTANCES; ++i) {
        m->near_code[near_places[i][1]][near_places[i][0] + 7] = (uint8_t)i;
    }
    return m;
}

void rot_jxl_matcher_close(rot_jxl_matcher *m) {
    free(m);
}

static uint64_t load_four(const uint16_t *p) {
    uint64_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static uint32_t written_distance(const search *s, uint32_t distance) {
    if (distance <= (NEAR_ROWS - 1U) * s->unit + 8U) {
        uint32_t row = (distance + 7U) / s->unit;
        uint32_t column = distance + 7U - row * s->unit;
        if (row < NEAR_ROWS && column < NEAR_COLUMNS && s->m->near_code[row][column] != UINT8_MAX) {
            return s->m->near_code[row][column];
        }
    }
    return distance + ROT_JXL_NEAR_DISTANCES - 1U;
}

static uint32_t distance_cost(const rot_jxl_matcher *m, uint32_t written) {
    if (written < ROT_JXL_NEAR_DISTANCES) {
        return m->distance_token_cost[written];
    }
    rot_jxl_token t = rot_jxl_tokenize(rot_jxl_distance_config, written);
    return m->distance_token_cost[t.token] + t.extra_bits * ROT_JXL_COST_SCALE;
}

static uint32_t length_cost(const rot_jxl_matcher *m, uint32_t length) {
    if (length < SHORT_LENGTHS) {
        return m->length_cost[length];
    }
    rot_jxl_token t = rot_jxl_tokenize(rot_jxl_length_config, length - ROT_JXL_MIN_MATCH);
    return m->length_token_cost[t.token] + t.extra_bits * ROT_JXL_COST_SCALE;
}

typedef uint16_t pixels16 __attribute__((vector_size(32)));

static uint32_t match_length(const uint16_t *a, const uint16_t *b, uint32_t limit) {
    uint32_t n = 0;
    for (; n + 4U <= limit; n += 4U) {
        uint64_t diff = load_four(a + n) ^ load_four(b + n);
        if (diff != 0U) {
            return n + ((uint32_t)__builtin_ctzll(diff) >> 4U);
        }
        if (n >= 32U) {
            break;
        }
    }
    for (; n + 16U <= limit; n += 16U) {
        pixels16 left;
        pixels16 right;
        memcpy(&left, a + n, sizeof left);
        memcpy(&right, b + n, sizeof right);
        left ^= right;
        uint64_t parts[4];
        memcpy(parts, &left, sizeof parts);
        if ((parts[0] | parts[1] | parts[2] | parts[3]) != 0U) {
            break;
        }
    }
    while (n < limit && a[n] == b[n]) {
        n += 1U;
    }
    return n;
}

static void price(const uint32_t *freq, uint32_t symbols, uint32_t total, uint32_t least, uint16_t *cost) {
    uint32_t whole = rot_jxl_log2_units(total + 1U);
    for (uint32_t i = 0; i < symbols; ++i) {
        uint32_t units = (freq[i] == 0U) ? whole + ROT_JXL_COST_SCALE : whole - rot_jxl_log2_units(freq[i]);
        cost[i] = (uint16_t)((units < least) ? least : units);
    }
}

static void price_lengths(rot_jxl_matcher *m) {
    for (uint32_t n = ROT_JXL_MIN_MATCH; n < SHORT_LENGTHS; ++n) {
        rot_jxl_token t = rot_jxl_tokenize(rot_jxl_length_config, n - ROT_JXL_MIN_MATCH);
        m->length_cost[n] = (uint16_t)(m->length_token_cost[t.token] + t.extra_bits * ROT_JXL_COST_SCALE);
    }
}

static void set_first_prices(rot_jxl_matcher *m, uint32_t alphabet, uint32_t symbols) {
    uint32_t literal = rot_jxl_log2_units(alphabet) + 2U * ROT_JXL_COST_SCALE;
    for (uint32_t i = 0; i < symbols; ++i) {
        m->literal_cost[i] = (uint16_t)literal;
    }
    for (uint32_t i = 0; i < ROT_JXL_LENGTH_TOKENS; ++i) {
        m->length_token_cost[i] = (uint16_t)((4U + i / 8U) * ROT_JXL_COST_SCALE);
    }
    for (uint32_t i = 0; i < ROT_JXL_DISTANCE_TOKENS; ++i) {
        m->distance_token_cost[i] = (uint16_t)(((i < 2U)                       ? 3U
                                                : (i < ROT_JXL_NEAR_DISTANCES) ? 6U
                                                                               : 7U) *
                                               ROT_JXL_COST_SCALE);
    }
    price_lengths(m);
    m->next_refresh = FIRST_REFRESH;
}

static void refresh_prices(search *s) {
    rot_jxl_plan *plan = s->plan;
    const uint32_t symbols = s->plane->symbols;
    uint32_t literals = 0;
    uint64_t literal_sum = 0;
    for (uint32_t level = 0; level < s->plane->level_count; ++level) {
        const uint32_t *freq = plan->literal_freq + level * symbols;
        uint16_t *cost = s->m->literal_cost + level * symbols;
        uint32_t total = s->matches / s->plane->level_count;
        for (uint32_t i = 0; i < symbols; ++i) {
            total += freq[i];
            literals += freq[i];
        }
        price(freq, symbols, total, plan->least_cost, cost);
        for (uint32_t i = 0; i < symbols; ++i) {
            literal_sum += (uint64_t)freq[i] * cost[i];
        }
    }
    s->usual_literal = (uint32_t)(literal_sum / (literals + 1U));
    price(plan->length_freq, ROT_JXL_LENGTH_TOKENS, literals + s->matches, plan->least_cost, s->m->length_token_cost);
    price(plan->distance_freq, ROT_JXL_DISTANCE_TOKENS, s->matches, plan->least_cost, s->m->distance_token_cost);
    price_lengths(s->m);
    uint32_t next = s->matches * 2U;
    s->m->next_refresh = (next < s->matches + REFRESH) ? next : s->matches + REFRESH;
}

/* Where a pixel's symbol is counted and priced. */
static inline uint32_t literal_at(const rot_jxl_plane *p, uint32_t at) {
    return (p->levels == NULL) ? p->values[at] : p->levels[at] * p->symbols + p->values[at];
}

static bool add_step(search *s, uint32_t length, uint32_t distance) {
    rot_jxl_plan *plan = s->plan;
    if (plan->count == plan->capacity) {
        size_t capacity = (plan->capacity == 0U) ? 4096U : plan->capacity + plan->capacity / 2U;
        rot_jxl_step *grown = realloc(plan->steps, capacity * sizeof *grown);
        if (grown == NULL) {
            return false;
        }
        plan->steps = grown;
        plan->capacity = capacity;
    }
    plan->steps[plan->count++] = (rot_jxl_step){
        .literals = s->literals & STEP_MASK,
        .length = length & STEP_MASK,
        .distance = distance & STEP_MASK,
    };
    s->literals = 0;
    if (length != 0U) {
        plan->length_freq[rot_jxl_tokenize(rot_jxl_length_config, length - ROT_JXL_MIN_MATCH).token] += 1U;
        plan->distance_freq[rot_jxl_tokenize(rot_jxl_distance_config, distance).token] += 1U;
        s->matches += 1U;
    }
    return true;
}

/* Where to look for the pixels that start here. Longer matches are all that pay where single pixels are cheap. */
static uint32_t *chain_at(const search *s, uint32_t at) {
    uint64_t key = load_four(s->pixels + at) * UINT64_C(0x9E3779B97F4A7C15);
    if (s->plane->levels != NULL) {
        key = (key ^ key >> 29U ^ load_four(s->pixels + at + 4U)) * UINT64_C(0xD6E8FEB86659FD93);
    }
    return &s->m->head[key >> (64 - HASH_BITS)];
}

static bool all_equal(uint64_t four) {
    return four == (four & 0xFFFFU) * UINT64_C(0x0001000100010001);
}

/* Remembers what starts here. A run is found without this. */
static void insert(search *s, uint32_t at) {
    if (all_equal(load_four(s->pixels + at))) {
        return;
    }
    uint32_t *slot = chain_at(s, at);
    s->m->previous[at % WINDOW] = *slot;
    *slot = at + 1U;
}

typedef struct candidates {
    match by_length[SHORT_LENGTHS]; /* the cheapest copy of exactly this length */
    uint32_t longest;
    match best;
    uint32_t best_pixels; /* the distance of best in pixels */
} candidates;

static inline void add_candidate(const search *s, candidates *c, uint32_t length, uint32_t distance) {
    uint32_t written = written_distance(s, distance);
    match found = {.length = length, .distance = written, .cost = distance_cost(s->m, written)};
    if (length > c->best.length || (length == c->best.length && found.cost < c->best.cost)) {
        c->best = found;
        c->best_pixels = distance;
    }
    if (length < LONG_MATCH) {
        while (c->longest < length) {
            c->by_length[++c->longest].cost = COST_NONE;
        }
        if (found.cost < c->by_length[length].cost) {
            c->by_length[length] = found;
        }
    }
}

/* Looks for copies of what is at this pixel. c still holds what was found for the one before. */
static void find_matches(const search *s, uint32_t at, candidates *c) {
    const uint16_t *here = s->pixels + at;
    const uint32_t limit = s->n - at;
    const uint64_t four = load_four(here);
    const uint32_t carried = c->best.length;
    const uint32_t carried_pixels = c->best_pixels;
    c->longest = 0;
    c->best = (match){0};
    const uint32_t likely[] = {s->width, 1U, s->recent[0], s->recent[1], s->recent[2], s->recent[3]};
    static_assert(sizeof likely / sizeof *likely == 2 + RECENT, "every recent distance is tried");
    for (size_t i = 0; i < sizeof likely / sizeof *likely; ++i) {
        if (likely[i] == 0U || likely[i] > at || ((load_four(here - likely[i]) ^ four) << 16U) != 0U) {
            continue;
        }
        uint32_t length = match_length(here, here - likely[i], limit);
        if (length >= ROT_JXL_MIN_MATCH) {
            add_candidate(s, c, length, likely[i]);
        }
    }
    if (c->best.length >= ENOUGH_MATCH || limit < 4U || all_equal(four)) {
        return;
    }
    uint32_t found = 3U;
    if (carried > 4U && carried_pixels != s->width && carried_pixels != 1U) {
        found = carried - 1U;
        add_candidate(s, c, found, carried_pixels);
    }
    uint32_t next = *chain_at(s, at);
    const uint32_t most = (c->best.length >= GOOD_MATCH) ? s->steps / 4U : s->steps;
    for (uint32_t steps = most; steps > 0U && next != 0U && found < limit; --steps) {
        const uint16_t *there = s->pixels + next - 1U;
        const uint32_t distance = at + 1U - next;
        if (distance >= WINDOW) {
            break;
        }
        next = s->m->previous[(next - 1U) % WINDOW];
        if (load_four(there + found - 3U) != load_four(here + found - 3U)) {
            continue;
        }
        uint32_t length = match_length(here, there, limit);
        if (length > found) {
            found = length;
            add_candidate(s, c, length, distance);
            if (length >= ENOUGH_MATCH) {
                break;
            }
        }
    }
}

/* Lets the search pause for longer and longer while what it finds is not cheaper than the pixels themselves. */
static void judge_search(search *s, match best) {
    if (best.length * s->usual_literal > best.cost + USUAL_LENGTH_COST) {
        s->misses = 0;
        return;
    }
    s->misses += 1U;
    s->pause = (s->misses / PATIENCE < MAX_PAUSE) ? s->misses / PATIENCE : MAX_PAUSE;
}

static void remember_distance(search *s, uint32_t distance) {
    if (distance == s->width || distance == 1U) {
        return;
    }
    uint32_t last = 0;
    while (last + 1U < RECENT && s->recent[last] != distance) {
        last += 1U;
    }
    for (; last > 0U; --last) {
        s->recent[last] = s->recent[last - 1U];
    }
    s->recent[0] = distance;
}

/* Writes the cheapest way to a node of the segment, after the long copy before it, less what that gives up. */
static bool take_path(search *s, uint32_t base, uint32_t end, match pending, uint32_t trim) {
    rot_jxl_matcher *m = s->m;
    /* Turned around, a node says how to go on instead of how it was reached. */
    uint32_t node = end;
    arrival step = {0};
    while (m->cost[node] != 0U) {
        arrival arrived = m->from[node];
        m->from[node] = step;
        node -= (arrived.length == 0U) ? 1U : arrived.length;
        step = arrived;
    }
    if (pending.length != 0U && !add_step(s, pending.length - trim + node, pending.distance)) {
        return false;
    }
    while (node < end) {
        if (step.length == 0U) {
            s->plan->literal_freq[literal_at(s->plane, base + node)] += 1U;
            s->literals += 1U;
            node += 1U;
        } else {
            if (!add_step(s, step.length, step.distance)) {
                return false;
            }
            node += step.length;
        }
        step = m->from[node];
    }
    if (s->matches >= m->next_refresh) {
        refresh_prices(s);
    }
    return true;
}

static void relax(rot_jxl_matcher *m, uint32_t node, uint32_t cost, uint32_t length, uint32_t distance) {
    if (cost < m->cost[node]) {
        m->cost[node] = cost;
        m->from[node] = (arrival){.length = (uint16_t)length, .distance = distance};
    }
}

/* A segment of the picture up to a long copy or, without one, to its end. */
typedef struct segment {
    uint32_t base;
    uint32_t trim; /* it may begin this many pixels further on */
    uint32_t reach; /* the last node with a cost */
    uint32_t end;
    match jump;
} segment;

static inline void reach_node(rot_jxl_matcher *m, segment *g, uint32_t node) {
    while (g->reach < node) {
        m->cost[++g->reach] = COST_NONE;
    }
}

/* Finds the cheapest way to every node that a copy or a literal ends at. */
static segment weigh_segment(search *s, uint32_t base, uint32_t trim) {
    rot_jxl_matcher *m = s->m;
    segment g = {.base = base, .trim = trim, .reach = trim};
    for (uint32_t i = 0; i <= trim; ++i) {
        m->cost[i] = 0U; /* only the nodes where the segment may begin cost nothing */
    }
    candidates c;
    c.best.length = 0;
    uint32_t node = 0;
    for (; base + node < s->n; ++node) {
        const uint32_t at = base + node;
        const uint32_t cost = m->cost[node];
        if (cost >= COST_NONE) {
            c.best.length = 0;
            insert(s, at);
            continue;
        }
        if (node >= SEGMENT) {
            break;
        }
        const uint32_t literal = cost + m->literal_cost[literal_at(s->plane, at)];
        if (s->pause > 0U) {
            s->pause -= 1U;
            c.best.length = 0;
            reach_node(m, &g, node + 1U);
            relax(m, node + 1U, literal, 0U, 0U);
            continue;
        }
        find_matches(s, at, &c);
        judge_search(s, c.best);
        insert(s, at);
        if (c.best.length >= LONG_MATCH) {
            g.jump = c.best;
            remember_distance(s, c.best_pixels);
            break;
        }
        reach_node(m, &g, node + ((c.longest > 1U) ? c.longest : 1U));
        uint32_t shortest = ROT_JXL_MIN_MATCH;
        if (c.longest >= SURE_MATCH) {
            shortest = c.longest - SURE_SLACK;
        } else {
            relax(m, node + 1U, literal, 0U, 0U);
        }
        match cheapest = {.cost = COST_NONE};
        for (uint32_t length = c.longest; length >= shortest; --length) {
            cheapest = (c.by_length[length].cost < cheapest.cost) ? c.by_length[length] : cheapest;
            relax(m, node + length, cost + cheapest.cost + m->length_cost[length], length, cheapest.distance);
        }
    }
    g.end = node;
    return g;
}

/* Other ways through the segment may enter its long copy further on. Returns the node of the cheapest one. */
static uint32_t enter_jump(const search *s, const segment *g) {
    rot_jxl_matcher *m = s->m;
    const uint32_t stop = g->end + g->jump.length;
    uint32_t enter = g->end;
    uint32_t least = COST_NONE;
    for (uint32_t i = g->end; i <= g->reach && i + LONG_MATCH / 2U <= stop; ++i) {
        uint32_t cost = m->cost[i] + length_cost(m, stop - i);
        if (cost < least) {
            least = cost;
            enter = i;
        }
        if (i < g->reach) {
            relax(m, i + 1U, m->cost[i] + m->literal_cost[literal_at(s->plane, g->base + i)], 0U, 0U);
        }
    }
    return enter;
}

bool rot_jxl_plan_matches(rot_jxl_matcher *m, const rot_jxl_plane *plane, rot_jxl_plan *plan) {
    const uint32_t symbols = plane->symbols * plane->level_count;
    assert(symbols <= ROT_JXL_ALPHABET);
    memset(m->head, 0, sizeof m->head);
    memset(plan->literal_freq, 0, symbols * sizeof *plan->literal_freq);
    memset(plan->length_freq, 0, sizeof plan->length_freq);
    memset(plan->distance_freq, 0, sizeof plan->distance_freq);
    set_first_prices(m, plane->symbols, symbols);
    search s = {
        .m = m,
        .plane = plane,
        .pixels = plane->values,
        .n = plane->width * plane->height,
        .width = plane->width,
        .unit = plane->unit,
        .steps = (plane->levels != NULL)           ? PREDICTED_SEARCH_STEPS
                 : (plane->symbols > MANY_COLOURS) ? MANY_COLOURS_SEARCH_STEPS
                                                   : SEARCH_STEPS,
        .plan = plan,
        .usual_literal = m->literal_cost[0],
    };
    match pending = {0};
    uint32_t trim = 0;
    uint32_t base = 0;
    while (base < s.n) {
        const segment g = weigh_segment(&s, base, trim);
        const uint32_t enter = (g.jump.length == 0U) ? g.end : enter_jump(&s, &g);
        if (!take_path(&s, base, enter, pending, trim)) {
            return false;
        }
        if (g.jump.length == 0U) {
            base += g.end;
            pending = (match){0};
            trim = 0;
            continue;
        }
        const uint32_t stop = g.end + g.jump.length;
        for (uint32_t i = g.end + 1U; i < stop - TRIM; i += 2U) {
            insert(&s, base + i);
        }
        pending = (match){.length = stop - enter, .distance = g.jump.distance};
        trim = TRIM;
        base += stop - TRIM;
    }
    if (pending.length != 0U && !add_step(&s, pending.length, pending.distance)) {
        return false;
    }
    return add_step(&s, 0U, 0U);
}
