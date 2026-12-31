#include "shelf_settings.h"

#include <assert.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "shelf_button.h"
#include "shelf_colour.h"
#include "shelf_skin.h"

enum {
    WIDTH = 336,
    PAD = 12,
    INNER = WIDTH - 2 * PAD,
    TABS = 42,
    HEAD = 80,
    EDGE = 12,
    TILES = 3,
    LINE = 24,
    MAP = 176
};

static rot_part *put(rot_shelf_settings *st, rot_part_kind kind, rot_shelf_box box, const char *label) {
    assert(st->count < sizeof st->parts / sizeof *st->parts);
    rot_part *part = &st->parts[st->count++];
    *part = (rot_part){.kind = kind, .label = label, .box = box};
    return part;
}

static void choices(rot_shelf_settings *st, rot_setting setting, rot_shelf_box row, const char *const *words, int n) {
    for (int i = 0; i < n; i++) {
        int x = (row.w + 2) * i / n;
        rot_shelf_box b = rot_area(row.x + x, row.y, (row.w + 2) * (i + 1) / n - x - 2, row.h);
        rot_part *part = put(st, ROT_PART_CHOICE, b, words ? words[i] : NULL);
        part->setting = setting;
        part->value = i;
    }
}

static int heading(rot_shelf_settings *st, int x, int y, int w, const char *label) {
    put(st, ROT_PART_HEADING, rot_area(x, y - 3, w, LINE), label);
    return y + 20;
}

static int looks(rot_shelf_settings *st, int y) {
    y = heading(st, PAD, y, INNER, "Look");
    const rot_skin *skin;
    int i = 0;
    for (; (skin = rot_skin_at((size_t)i)); i++) {
        rot_shelf_box b = rot_area(PAD + i % TILES * 105, y + i / TILES * 38, 102, 36);
        rot_part *part = put(st, ROT_PART_CHOICE, b, skin->name);
        part->setting = ROT_SET_SKIN;
        part->value = i;
    }
    return y + (i + TILES - 1) / TILES * 38 + 8;
}

static int colours(rot_shelf_settings *st, int y) {
    static const char *const words[] = {"From each picture", "One colour"};
    y = heading(st, PAD, y, INNER, "Colour");
    choices(st, ROT_SET_COLOUR, rot_area(PAD, y, INNER, 28), words, 2);
    put(st, ROT_PART_FIELD, rot_area(PAD, y + 34, INNER, 84), NULL);
    put(st, ROT_PART_HUE, rot_area(PAD, y + 126, INNER, 14), NULL);
    put(st, ROT_PART_DERIVED, rot_area(PAD, y + 148, INNER, 12), NULL);
    return y + 170;
}

static int programs(rot_shelf_settings *st, const rot_config *cfg, int y) {
    static const char *const words[] = {"Off", "On"};
    if (!json_object_size(st->programs)) {
        return y;
    }
    y = heading(st, PAD, y, INNER, "Buttons of other programs");
    const char *id;
    json_t *program;
    int i = 0, on = 0;
    json_object_foreach(st->programs, id, program) {
        on += rot_actions_listed(cfg->actions_enabled, id);
        if (i == ROT_PROGRAMS_LISTED) {
            continue;
        }
        rot_part *part = put(st, ROT_PART_PROGRAM, rot_area(PAD, y, INNER - 108, 28),
                             json_string_value(json_object_get(program, "name")));
        part->aside = json_string_value(json_object_get(program, "program"));
        part->value = (int)rot_shelf_program_icon(program);
        size_t first = st->count;
        choices(st, ROT_SET_ACTIONS, rot_area(PAD + INNER - 100, y, 100, 28), words, 2);
        st->parts[first].value = 2 * i;
        st->parts[first + 1].value = 2 * i + 1;
        y += 30;
        i++;
    }
    put(st, ROT_PART_NOTE, rot_area(PAD, y - 1, INNER, LINE),
        on > ROT_ACTIONS_SHOWN ? "A picture shows the two you turned on first."
                               : "A button gets the picture you press it on.");
    return y + 30;
}

static int folders(rot_shelf_settings *st, const rot_config *cfg, int y) {
    bool folder = cfg->output_dir[0];
    unsigned hours = cfg->max_age_hours, days = hours / 24;
    bool whole = hours % 24 == 0 && days > 1;
    snprintf(st->keep, sizeof st->keep, "%u %s only", whole ? days : hours,
             whole        ? "days"
             : hours == 1 ? "hour"
                          : "hours");
    const char *words[] = {st->keep, "In Screenshots", "Other folder"};
    y = heading(st, PAD, y, INNER, "Keep scrolls");
    choices(st, ROT_SET_FOLDER, rot_area(PAD, y, INNER, 28), words, st->can_choose ? 3 : 2);
    y += 32;
    if (st->chooser) {
        put(st, ROT_PART_NOTE, rot_area(PAD, y - 3, INNER, LINE), "Choose a folder in the window that opened.");
    } else {
        put(st, folder ? ROT_PART_WARNING : ROT_PART_NOTE, rot_area(PAD, y - 3, INNER, LINE),
            folder ? "Every scroll is kept for good. Folder:" : "In a folder, every scroll is kept for good.");
        size_t n = st->home ? strlen(st->home) : 0;
        bool home = n > 1 && !strncmp(cfg->output_dir, st->home, n) && cfg->output_dir[n] == '/';
        const char *path = home ? cfg->output_dir + n : cfg->output_dir;
        size_t len = strlen(path), skip = len > 44 ? len - 44 : 0;
        while ((path[skip] & 0xc0) == 0x80) {
            skip++;
        }
        snprintf(st->folder, sizeof st->folder, "%s%s", skip ? "…" : home ? "~" : "", path + skip);
        put(st, ROT_PART_NOTE, rot_area(PAD, y + 15, INNER, LINE),
            folder ? st->folder : "Save keeps one picture in ~/Pictures/Screenshots.");
    }
    return y + 46;
}

static int reader(rot_shelf_settings *st, const rot_config *cfg, int y) {
    const rot_shelf_text_notice *now = &st->reader;
    const char *word = NULL, *note = NULL, *more = NULL;
    bool ready = now->state == ROT_TEXT_READY || now->state == ROT_TEXT_COPIED;
    snprintf(st->offer, sizeof st->offer, ready ? "Ready, with %s." : "Licence: %s", ready ? now->name : now->license);
    switch (now->state) {
    case ROT_TEXT_UNKNOWN:
    case ROT_TEXT_READER:
        break;
    case ROT_TEXT_HIDDEN:
        note = st->reader_count       ? "The chosen reader is missing or lacks a language."
               : *cfg->text_languages ? "No text reader knows these languages."
                                      : "No text reader was found.";
        break;
    case ROT_TEXT_OFFER:
        word = "Install";
        note = now->terms;
        more = st->offer;
        break;
    case ROT_TEXT_BUSY:
        note = "Installing";
        more = now->terms;
        break;
    case ROT_TEXT_READY:
    case ROT_TEXT_COPIED:
        note = st->offer;
        more = "Copy text is on every picture.";
        if (*now->lacks) {
            snprintf(st->lacks, sizeof st->lacks, "It does not know %s.", now->lacks);
            more = st->lacks;
        }
        break;
    case ROT_TEXT_FAILED:
        word = "Try again";
        note = "Could not install the text reader.";
        break;
    }
    y = heading(st, PAD, y, INNER, "Languages in your pictures");
    const char *name;
    for (int i = 0; (name = rot_settings_language(i)); i++) {
        rot_part *part = put(st, ROT_PART_CHOICE, rot_area(PAD + i % 3 * 105, y + i / 3 * 30, 102, 28), name);
        part->setting = ROT_SET_LANGUAGES;
        part->value = i;
    }
    y += 4 * 30;
    char others[48];
    rot_settings_other_languages(cfg, others, sizeof others);
    snprintf(st->others, sizeof st->others, "Also in the file: %s", others);
    const char *order =
        *cfg->text_languages ? "The one you chose first counts most." : "None chosen: the system language and English.";
    put(st, ROT_PART_NOTE, rot_area(PAD, y - 3, INNER, LINE), *others ? st->others : order);
    y = heading(st, PAD, y + 30, INNER, "Text reader");
    int x = word ? 84 : 0;
    if (word) {
        put(st, ROT_PART_READER, rot_area(PAD, y, 76, 28), word);
    }
    if (note) {
        bool bad = now->state == ROT_TEXT_FAILED || now->state == ROT_TEXT_HIDDEN;
        put(st, bad ? ROT_PART_WARNING : ROT_PART_NOTE, rot_area(PAD + x, y - 4, INNER - x, LINE), note);
    }
    if (more) {
        put(st, ROT_PART_NOTE, rot_area(PAD + x, y + 14, INNER - x, LINE), more);
    }
    y += 42; /* The same height in every state, so that nothing below moves. */
    for (size_t i = 0; i <= st->reader_count; i++) {
        rot_shelf_box b = rot_area(PAD, y + (int)i * 30, INNER, 28);
        rot_part *part = put(st, ROT_PART_CHOICE, b, i ? st->readers[i - 1].name : "Choose for me");
        part->aside = i ? st->readers[i - 1].state : NULL;
        part->setting = ROT_SET_READER;
        part->value = (int)i;
    }
    y += ((int)st->reader_count + 1) * 30;
    return y + 6;
}

static void two(rot_shelf_settings *st, int y, const char *left, const char *right) {
    heading(st, PAD, y, 190, left);
    heading(st, PAD + 202, y, 110, right);
}

static int look_tab(rot_shelf_settings *st, bool dyed, int y) {
    static const char *const sizes[] = {"Small", "Medium", "Large"}, *const hints[] = {"Show", "Hide"};
    static const char *const movement[] = {"On", "Off"};
    y = looks(st, y);
    if (dyed) {
        y = colours(st, y);
    }
    two(st, y, "Size", "Drag tip");
    choices(st, ROT_SET_SIZE, rot_area(PAD, y + 20, 190, 28), sizes, 3);
    choices(st, ROT_SET_HINT, rot_area(PAD + 202, y + 20, 110, 28), hints, 2);
    y = heading(st, PAD, y + 58, 110, "Movement");
    choices(st, ROT_SET_MOTION, rot_area(PAD, y, 110, 28), movement, 2);
    return y + 38;
}

static void describe(char *out, size_t cap, rot_spot spot) {
    static const char *const across[] = {"left", "centre", "right"}, *const down[] = {"Top", "Middle", "Bottom"};
    char words[2][24];
    float shares[] = {spot.down, spot.across};
    for (int i = 0; i < 2; i++) {
        float twice = 2 * shares[i];
        if (twice == roundf(twice)) {
            snprintf(words[i], sizeof words[i], "%s", (i ? across : down)[(int)twice]);
        } else {
            snprintf(words[i], sizeof words[i], "%.1f%% %s", (double)(100 * shares[i]), i ? "across" : "down");
        }
    }
    snprintf(out, cap, "%s, %s", words[0], words[1]);
}

/* A map of the output, a button for each way to align, and the place in words. */
static int map(rot_shelf_settings *st, rot_setting setting, bool fixed, const char *place, const char *hint, int y) {
    int w = INNER, h = st->screen_w ? INNER * st->screen_h / st->screen_w : MAP;
    if (h > MAP) {
        w = w * MAP / h;
        h = MAP;
    }
    rot_part *part = put(st, ROT_PART_MAP, rot_area(PAD + (INNER - w) / 2, y + (MAP - h) / 2, w, h), NULL);
    part->setting = setting;
    y += MAP + 6;
    if (!fixed) {
        put(st, ROT_PART_NOTE, rot_area(PAD, y, INNER, LINE), hint);
        return y + 72;
    }
    for (int i = 0; i < 6; i++) {
        int x = (INNER + 2) * i / 6;
        part = put(st, ROT_PART_ALIGN, rot_area(PAD + x, y, (INNER + 2) * (i + 1) / 6 - x - 2, 28), NULL);
        part->setting = setting;
        part->value = i;
    }
    rot_spot spot = {0};
    rot_parse_spot(place, &spot);
    describe(st->where, sizeof st->where, spot);
    put(st, ROT_PART_NOTE, rot_area(PAD, y + 30, INNER, LINE), st->where);
    put(st, ROT_PART_NOTE, rot_area(PAD, y + 48, INNER, LINE), hint);
    return y + 78;
}

static int place_tab(rot_shelf_settings *st, const rot_config *cfg, int y) {
    y = heading(st, PAD, y, INNER, "Where the pile stands") + 4;
    return map(st, ROT_SET_PLACE, true, cfg->shelf_place,
               st->alone ? "Drag the pile here." : "Drag the pile here, or the real one on your screen.", y);
}

static int capture_tab(rot_shelf_settings *st, const rot_config *cfg, int y) {
    static const char *const copies[] = {"Automatic", "Picture", "File path", "Nothing"};
    static const char *const notes[] = {
        "Copies the picture only while the pile is turned off.",
        "Copies every new picture.",
        "Copies where every new picture is stored.",
        "Copies nothing until you press Copy picture.",
    };
    static const char *const layers[] = {"Keep", "Leave out"};
    static const char *const covers[] = {
        "Pictures show the screen as you see it.",
        "Pictures show the window beneath. Hyprland only.",
    };
    y = heading(st, PAD, y, INNER, "Copy after each capture");
    choices(st, ROT_SET_COPY, rot_area(PAD, y, INNER, 28), copies, 4);
    put(st, ROT_PART_NOTE, rot_area(PAD, y + 29, INNER, LINE), notes[rot_setting_value(st, cfg, ROT_SET_COPY)]);
    y = heading(st, PAD, y + 60, INNER, "Bars and notices on a window");
    choices(st, ROT_SET_LAYERS, rot_area(PAD, y, 206, 28), layers, 2);
    put(st, ROT_PART_NOTE, rot_area(PAD, y + 29, INNER, LINE), covers[rot_setting_value(st, cfg, ROT_SET_LAYERS)]);
    y = folders(st, cfg, y + 60);
    return programs(st, cfg, y);
}

static int scroll_tab(rot_shelf_settings *st, const rot_config *cfg, int y) {
    static const char *const border[] = {"Show", "Hide"}, *const widths[] = {"Thin", "Medium", "Thick"};
    static const char *const places[] = {"Beside the box", "Fixed place"};
    two(st, y, "Thickness", "Border");
    choices(st, ROT_SET_BORDER_WIDTH, rot_area(PAD, y + 20, 190, 28), widths, 3);
    choices(st, ROT_SET_BORDER, rot_area(PAD + 202, y + 20, 110, 28), border, 2);
    y = heading(st, PAD, y + 58, INNER, "Colour of the border");
    int count = 0;
    while (rot_settings_border(count) >= 0) {
        count++;
    }
    choices(st, ROT_SET_BORDER_COLOUR, rot_area(PAD, y, INNER, 28), NULL, count);
    y = heading(st, PAD, y + 38, INNER, "Scroll and Stop button");
    choices(st, ROT_SET_BUTTON, rot_area(PAD, y, INNER, 28), places, 2);
    bool fixed = strcmp(cfg->scroll_button, "box") != 0;
    return map(st, ROT_SET_BUTTON, fixed, cfg->scroll_button,
               fixed ? "Beside the box if the box lies there." : "Drag the button to give it a fixed place.", y + 36);
}

static void rows(rot_shelf_settings *st, rot_tab tab, bool dyed, const rot_config *cfg) {
    static const char *const tabs[] = {"Look", "Place", "Capture", "Scroll", "Text"};
    static_assert(sizeof tabs / sizeof *tabs == ROT_TAB_COUNT, "one name for each tab");
    st->count = 0;
    put(st, ROT_PART_BACK, rot_area(PAD, 10, 64, 26), st->alone ? "Close" : "Back");
    put(st, st->error ? ROT_PART_WARNING : ROT_PART_HEADING, rot_area(PAD + 72, 11, INNER - 72, LINE),
        st->error ? st->error : "Settings");
    choices(st, ROT_SET_TAB, rot_area(PAD, TABS, INNER, 28), tabs, ROT_TAB_COUNT);
    int y = HEAD - st->scroll;
    switch (tab) {
    case ROT_TAB_PLACE:
        y = place_tab(st, cfg, y);
        break;
    case ROT_TAB_CAPTURE:
        y = capture_tab(st, cfg, y);
        break;
    case ROT_TAB_SCROLL:
        y = scroll_tab(st, cfg, y);
        break;
    case ROT_TAB_TEXT:
        y = reader(st, cfg, y);
        break;
    default:
        y = look_tab(st, dyed, y);
    }
    st->reach = y + st->scroll;
}

/* Every tab has the height of the tallest of those that never grow, so the card stays as it is. */
static int full_height(rot_shelf_settings *st, const rot_config *cfg) {
    int most = 0;
    static const rot_tab still[] = {ROT_TAB_LOOK, ROT_TAB_PLACE, ROT_TAB_SCROLL};
    for (size_t i = 0; i < sizeof still / sizeof *still; i++) {
        rows(st, still[i], true, cfg);
        most = st->reach > most ? st->reach : most;
    }
    return most;
}

static bool overlaps(rot_shelf_box a, rot_shelf_box b) {
    return a.w && b.w && a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

/* Between B and the corner that the pile hangs in, how far B reaches from it. */
static int extent(const rot_shelf_layout *l, rot_shelf_box b, bool across) {
    b = rot_shelf_outer(l, b);
    if (!b.w) {
        return 0;
    }
    return across   ? l->left ? b.x + b.w - l->corner_x : l->corner_x - b.x
           : l->top ? b.y + b.h - l->corner_y
                    : l->corner_y - b.y;
}

static int clamp(int value, int most) {
    return value < EDGE ? EDGE : value > most ? (most > EDGE ? most : EDGE) : value;
}

/* Beside the pile, on the side where the output has more room. */
static void settle(rot_shelf_settings *st, const rot_shelf_layout *l, const rot_shelf_box *places, size_t count) {
    int offset = 0, lift = extent(l, l->hint, false) + 6 + l->skin->margin;
    for (size_t i = 0; i < count; i++) {
        int reach = extent(l, places[i], true);
        offset = reach > offset ? reach : offset;
    }
    offset += 6 + l->skin->margin;
    int spare = (l->left ? l->surface_width - l->corner_x : l->corner_x) - EDGE - offset;
    st->fit = spare < WIDTH ? (float)spare / (float)WIDTH : 1;
    int w = (int)((float)WIDTH * st->fit), h = (int)ceilf((float)st->reach * st->fit);
    st->at_x = l->left ? l->corner_x + offset : l->corner_x - offset - w;
    st->at_y = clamp(l->top ? l->corner_y + lift : l->corner_y - lift - h, l->surface_height - EDGE - h);
    st->set = true;
}

void rot_settings_arrange(rot_shelf_settings *st, rot_shelf_layout *l, const rot_shelf_model *m) {
    const rot_config *cfg = m->shown;
    rot_shelf_box places[5 + ROT_SHELF_ROWS] = {l->pile[0], l->pile[1], l->pile[2], l->close, l->settings};
    size_t count = 5 + l->rows;
    memcpy(places + 5, l->cards, l->rows * sizeof *l->cards);
    st->screen_w = l->surface_width;
    st->screen_h = l->surface_height;
    st->half[0] = st->tab == ROT_TAB_SCROLL ? 56 : (float)l->skin->center * l->size;
    st->half[1] = st->tab == ROT_TAB_SCROLL ? 29 : (float)l->skin->middle * l->size;
    int scroll = st->scroll;
    st->scroll = 0;
    int full = full_height(st, cfg);
    st->reach = full;
    bool clear = st->set;
    for (size_t i = 0; i < count; i++) {
        rot_shelf_box card = rot_area(st->at_x, st->at_y, (int)((float)WIDTH * st->fit), (int)((float)full * st->fit));
        clear &= !overlaps(rot_shelf_outer(l, places[i]), card);
    }
    if (!st->set || (!clear && !st->held)) {
        settle(st, l, places, count);
    }
    int room = l->surface_height - st->at_y - EDGE, tall = (int)ceilf((float)full * st->fit);
    int height = tall < room ? full : (int)((float)room / st->fit);
    st->scroll = scroll;
    rows(st, st->tab, l->skin->dyed, cfg);
    if (st->scroll && st->scroll > st->reach - height) {
        st->scroll = st->reach > height ? st->reach - height : 0;
        rows(st, st->tab, l->skin->dyed, cfg);
    }
    st->body = rot_area(0, HEAD - 6, WIDTH, height - HEAD + 6);
    l->panel = rot_area(st->at_x, st->at_y, (int)((float)WIDTH * st->fit), tall < room ? tall : room);
    if (overlaps(rot_shelf_outer(l, l->hint), l->panel)) {
        l->hint = (rot_shelf_box){0};
    }
}

static const rot_card_style *style_of(const rot_skin *skin) {
    static const rot_card_style plain = {.paper = 0x1c1e22,
                                         .ink = 0xffffff,
                                         .quiet = 0xb8bec8,
                                         .field = 0x363a42,
                                         .chosen = 0x0a62d6,
                                         .warning = 0xffb27a,
                                         .radius = 6,
                                         .text = 14,
                                         .weight = 600};
    return skin->card.text ? &skin->card : &plain;
}

static uint32_t chosen(rot_canvas *c, const rot_card_style *style) {
    if (!c->l->skin->dyed) {
        return style->chosen;
    }
    if (c->m->colour_rgba) {
        return c->m->colour_rgba >> 8;
    }
    const rot_shelf_thumb *thumb = c->m->count ? rot_shelf_image(c->images, c->cpu, &c->m->items[0]) : NULL;
    return thumb ? thumb->colour : ROT_SLATE;
}

static void words(rot_canvas *c, rot_shelf_box b, const char *text, int px, uint32_t rgb, bool centred) {
    int weight = style_of(c->l->skin)->weight;
    rot_label(c, b, text, px, weight, 0, rot_paint(rgb));
    if (!centred) {
        c->commands[c->count - 1].x = roundf((float)b.x * c->scale);
    }
}

/* Words that a program chose. What does not fit at a readable size is cut. */
static void given(rot_canvas *c, rot_shelf_box b, const char *text, int px, uint32_t rgb) {
    words(c, b, text, px, rgb, false);
    umber_command *k = &c->commands[c->count - 1];
    float least = roundf(10 * c->scale);
    if (k->p[0] >= least) {
        return;
    }
    k->p[0] = least;
    while (k->length > 1 &&
           (((unsigned char)text[k->length] & 0xc0) == 0x80 ||
            umber_measure(c->core, text, k->length, least, (int)k->p[1], k->ref, 0, NULL, 0).width > k->w)) {
        k->length--;
    }
}

static float round_of(const rot_card_style *style, rot_shelf_box b) {
    return fminf((float)style->radius, (float)(b.h < b.w ? b.h : b.w) / 2);
}

static void plate(rot_canvas *c, rot_shelf_box b, uint32_t fill, const rot_card_style *style) {
    float r = round_of(style, b);
    rot_put(c, b, UMBER_FILL, style->glass && fill == style->field ? 0x24ffffffU : rot_paint(fill), r);
    if (style->line) {
        rot_put(c, b, UMBER_BORDER, rot_paint(style->edge), r)->p[0] = (float)style->line * c->scale;
    }
}

/* The choices of these settings stand side by side, so the mark of the chosen one can go from one to the next. */
static bool glides(rot_setting setting) {
    return setting != ROT_SET_ACTIONS && setting != ROT_SET_LANGUAGES && setting != ROT_SET_PLACE;
}

static const rot_part *choice_of(const rot_shelf_settings *st, int setting, int value) {
    for (size_t i = 0; i < st->count; i++) {
        const rot_part *part = &st->parts[i];
        if (part->kind == ROT_PART_CHOICE && (int)part->setting == setting && part->value == value) {
            return part;
        }
    }
    return NULL;
}

bool rot_settings_glide(rot_shelf_settings *st, const rot_config *shown, float ms) {
    bool moving = false;
    for (int i = 0; i <= ROT_SET_TAB; i++) {
        if (!glides((rot_setting)i)) {
            continue;
        }
        int value = rot_setting_value(st, shown, (rot_setting)i);
        const rot_part *from = choice_of(st, i, st->marks[i].value), *to = choice_of(st, i, value);
        if (st->marks[i].known && value != st->marks[i].value && from && to) {
            st->marks[i].x += (float)(from->box.x - to->box.x);
            st->marks[i].y += (float)(from->box.y - to->box.y);
            st->marks[i].w += (float)(from->box.w - to->box.w);
            st->marks[i].h += (float)(from->box.h - to->box.h);
        }
        st->marks[i].known = true;
        st->marks[i].value = value;
        float *rest[] = {&st->marks[i].x, &st->marks[i].y, &st->marks[i].w, &st->marks[i].h};
        for (int k = 0; k < 4; k++) {
            *rest[k] = rot_approach(*rest[k], 0, .5f, ms, 38);
            moving |= *rest[k] != 0;
        }
    }
    return moving;
}

/* Where the mark of a chosen part is drawn. */
static rot_shelf_box mark(const rot_canvas *c, const rot_part *part) {
    rot_shelf_box b = part->box;
    if (!c->m->moves || !glides(part->setting)) {
        return b;
    }
    const rot_shelf_settings *st = c->m->settings;
    int i = (int)part->setting;
    return rot_area(b.x + (int)roundf(st->marks[i].x), b.y + (int)roundf(st->marks[i].y),
                    b.w + (int)roundf(st->marks[i].w), b.h + (int)roundf(st->marks[i].h));
}

static rot_shelf_box swatch(rot_shelf_box b) {
    return rot_area(b.x, b.y, 42, b.h);
}

static void look(rot_canvas *c, const rot_part *part, bool on, const rot_card_style *style) {
    const rot_skin *skin = rot_skin_at((size_t)part->value);
    rot_shelf_box b = part->box, sample = rot_expand(swatch(b), -4);
    if (skin->sample) {
        skin->sample(c, sample);
    } else {
        const rot_card_style *own = style_of(skin);
        for (int i = 2; i >= 0; i--) {
            rot_shelf_box sheet = rot_area(sample.x + 4 * i, sample.y + 4 * i, sample.w - 8, sample.h - 8);
            plate(c, sheet, i ? own->field : own->paper, own);
        }
        rot_put(c, rot_area(sample.x + 6, sample.y + 11, 20, 5), UMBER_FILL, rot_paint(own->chosen), 2);
    }
    char *name = c->looks[part->value % ROT_LOOKS];
    snprintf(name, sizeof c->looks[0], "%s", part->label);
    for (char *p = name; *p; p++) {
        *p = *p == '-' ? ' ' : *p;
    }
    *name = (char)toupper((unsigned char)*name);
    words(c, rot_area(b.x + 43, b.y, b.w - 37, b.h), name, style->text - 2, on ? style->ink : style->quiet, false);
}

/* All fields come first, then the marks, then the words, so that a mark can pass beneath the words of others. */
enum { FIELDS, MARKS, WORDS };

static void bed(rot_canvas *c, const rot_part *part, int layer, const rot_card_style *style, uint32_t accent) {
    const rot_shelf_settings *st = c->m->settings;
    bool on = rot_settings_chose(st, c->m->shown, part);
    rot_shelf_box b = part->box, at = on ? mark(c, part) : b;
    if (part->setting == ROT_SET_TAB) {
        if (on && layer == MARKS) {
            rot_put(c, rot_area(at.x + 6, at.y + at.h - 4, at.w - 12, 2), UMBER_FILL, rot_paint(accent), 1);
        }
        return;
    }
    if (layer == MARKS) {
        if (on && part->setting == ROT_SET_BORDER_COLOUR) {
            rot_put(c, rot_expand(at, -1), UMBER_BORDER, rot_paint(style->ink), round_of(style, at))->p[0] =
                2 * c->scale;
        } else if (on && part->setting == ROT_SET_SKIN) {
            at = swatch(at);
            rot_put(c, at, UMBER_BORDER, rot_paint(style->ink), round_of(style, at))->p[0] = 2 * c->scale;
        } else if (on) {
            plate(c, at, accent, style);
        }
        return;
    }
    if (part->setting == ROT_SET_SKIN || (on && !memcmp(&at, &b, sizeof b))) {
        return;
    }
    plate(c, b, style->field, style);
    bool near =
        st->hover.kind == ROT_PART_CHOICE && st->hover.setting == part->setting && st->hover.value == part->value;
    float lit = !near || on ? 0 : c->m->moves ? c->m->moves->near : 1;
    if (lit > 0 && style->glass) {
        rot_put(c, b, UMBER_FILL, rot_mix(0xffffffU, 0x24ffffffU, lit), round_of(style, b));
    } else if (lit > 0) {
        int w = (int)((float)(b.w - 8) * lit);
        rot_put(c, rot_area(b.x + (b.w - w) / 2, b.y + b.h - 4, w, 2), UMBER_FILL, rot_paint(style->ink), 0);
    }
}

static void choice(rot_canvas *c, const rot_part *part, const rot_card_style *style, uint32_t accent) {
    bool on = rot_settings_chose(c->m->settings, c->m->shown, part);
    if (part->setting == ROT_SET_SKIN) {
        look(c, part, on, style);
        return;
    }
    uint32_t ink = on ? rot_stripe_ink(accent) : style->ink;
    rot_shelf_box b = part->box;
    if (part->setting == ROT_SET_TAB) {
        bool near = c->m->settings->hover.setting == ROT_SET_TAB && c->m->settings->hover.value == part->value;
        words(c, b, part->label, style->text, on || near ? style->ink : style->quiet, true);
    } else if (part->setting == ROT_SET_BORDER_COLOUR) {
        rot_shelf_box spot = rot_expand(b, -7);
        float r = round_of(style, spot);
        rot_put(c, spot, UMBER_FILL, rot_paint((uint32_t)rot_settings_border(part->value)), r);
        rot_put(c, spot, UMBER_BORDER, 0x40000000U, r)->p[0] = c->scale;
    } else if (part->aside) {
        int split = b.w / 2;
        words(c, rot_area(b.x + 8, b.y, split - 8, b.h), part->label, style->text, ink, false);
        words(c, rot_area(b.x + split, b.y, b.w - split - 4, b.h), part->aside, style->text - 1,
              on ? ink : style->quiet, true);
    } else {
        words(c, b, part->label, style->text, ink, true);
    }
}

/* A line, and two bars that keep to it. */
static void align_icon(rot_canvas *c, rot_shelf_box b, int value, uint32_t ink) {
    int x = b.x + b.w / 2, y = b.y + b.h / 2, side = value % 3 - 1;
    bool upright = value < 3;
    for (int i = -1; i < 2; i++) {
        int length = !i ? 16 : i < 0 ? 12 : 7, thick = i ? 4 : 2;
        int along = !i         ? -8
                    : side < 0 ? -5
                    : side > 0 ? 5 - length
                               : -length / 2,
            across = i ? 5 * i - 2 : 7 * side - 1;
        /* The line lies across the bars. */
        bool flat = upright == (i != 0);
        rot_shelf_box bar =
            flat ? rot_area(x + along, y + across, length, thick) : rot_area(x + across, y + along, thick, length);
        rot_put(c, bar, UMBER_FILL, ink, 0);
    }
}

static int across_map(float at, int screen, int length) {
    return (int)roundf(at * (float)length / (float)screen);
}

/* The output in small, with what is dragged in it. */
static void screen(rot_canvas *c, const rot_part *part, const rot_card_style *style, uint32_t accent) {
    const rot_shelf_settings *st = c->m->settings;
    const rot_config *cfg = c->m->shown;
    rot_shelf_box b = part->box;
    float r = style->radius ? 6 : 0;
    rot_put(c, b, UMBER_FILL, style->glass ? 0x24ffffffU : rot_paint(style->field), r);
    rot_put(c, b, UMBER_BORDER, rot_paint(style->quiet), r)->p[0] = c->scale;
    bool button = part->setting == ROT_SET_BUTTON;
    float w = (float)st->screen_w, h = (float)st->screen_h, x, y;
    rot_spot spot;
    rot_shelf_box mark = rot_area(0, 0, 24, 16);
    if (!button) {
        mark.w = across_map(150 * c->l->size, st->screen_w, b.w);
        mark.h = across_map(100 * c->l->size, st->screen_w, b.w);
    }
    mark.w = mark.w < 14 ? 14 : mark.w;
    mark.h = mark.h < 10 ? 10 : mark.h;
    if (button) {
        rot_shelf_box region = rot_area(b.x + b.w * 3 / 10, b.y + b.h / 5, b.w * 2 / 5, b.h / 2);
        rot_put(c, region, UMBER_FILL, rot_paint(style->paper), 0);
        if (cfg->overlay_enabled) {
            int line = cfg->overlay_width > 6 ? 3 : cfg->overlay_width > 3 ? 2 : 1;
            rot_put(c, rot_expand(region, line), UMBER_BORDER, rot_paint(cfg->overlay_color_rgba >> 8), 0)->p[0] =
                (float)line * c->scale;
        }
        mark.x = region.x + region.w - mark.w;
        mark.y = region.y + region.h + 5;
    }
    if (rot_parse_spot(button ? cfg->scroll_button : cfg->shelf_place, &spot)) {
        x = st->half[0] + spot.across * (w - 2 * st->half[0]);
        y = st->half[1] + spot.down * (h - 2 * st->half[1]);
        mark.x = b.x + across_map(x, st->screen_w, b.w) - mark.w / 2;
        mark.y = b.y + across_map(y, st->screen_h, b.h) - mark.h / 2;
        mark.x = mark.x < b.x + 2 ? b.x + 2 : mark.x > b.x + b.w - mark.w - 2 ? b.x + b.w - mark.w - 2 : mark.x;
        mark.y = mark.y < b.y + 2 ? b.y + 2 : mark.y > b.y + b.h - mark.h - 2 ? b.y + b.h - mark.h - 2 : mark.y;
        bool held = st->pressed.kind == ROT_PART_MAP;
        if (held && st->snapped[0]) {
            int at = spot.across < .5f ? mark.x : spot.across > .5f ? mark.x + mark.w - 1 : mark.x + mark.w / 2;
            rot_put(c, rot_area(at, b.y + 1, 1, b.h - 2), UMBER_FILL, rot_paint(accent), 0);
        }
        if (held && st->snapped[1]) {
            int at = spot.down < .5f ? mark.y : spot.down > .5f ? mark.y + mark.h - 1 : mark.y + mark.h / 2;
            rot_put(c, rot_area(b.x + 1, at, b.w - 2, 1), UMBER_FILL, rot_paint(accent), 0);
        }
    }
    float round = fminf(r, (float)mark.h / 2);
    rot_put(c, mark, UMBER_FILL, rot_paint(accent), round);
    rot_put(c, mark, UMBER_BORDER, rot_paint(style->ink), round)->p[0] = c->scale;
}

static void draw_part(rot_canvas *c, const rot_part *part, const rot_card_style *style, uint32_t accent) {
    const rot_shelf_settings *st = c->m->settings;
    bool near = st->hover.kind == part->kind;
    switch (part->kind) {
    case ROT_PART_NONE:
        break;
    case ROT_PART_HEADING:
        words(c, part->box, part->label, style->text, style->ink, false);
        break;
    case ROT_PART_NOTE:
        words(c, part->box, part->label, style->text - 1, style->quiet, false);
        break;
    case ROT_PART_WARNING:
        words(c, part->box, part->label, style->text - 1, style->warning, false);
        break;
    case ROT_PART_DERIVED:
        rot_draw_derived(c, part->box, rot_from_hsv(st->hue));
        break;
    case ROT_PART_PROGRAM: {
        rot_shelf_box b = part->box;
        rot_icon(c, (rot_shelf_action)part->value, b.x + 9, b.y + b.h / 2, rot_paint(style->ink));
        given(c, rot_area(b.x + 24, b.y, 112, b.h), part->label, style->text, style->ink);
        given(c, rot_area(b.x + 138, b.y, b.w - 138, b.h), part->aside, style->text - 1, style->quiet);
        break;
    }
    case ROT_PART_FIELD:
        rot_draw_field(c, part->box, st->hue);
        break;
    case ROT_PART_HUE:
        rot_draw_hue(c, part->box, st->hue);
        break;
    case ROT_PART_CHOICE:
        choice(c, part, style, accent);
        break;
    case ROT_PART_MAP:
        screen(c, part, style, accent);
        break;
    case ROT_PART_ALIGN: {
        rot_spot spot = {.across = -1, .down = -1};
        rot_parse_spot(part->setting == ROT_SET_BUTTON ? c->m->shown->scroll_button : c->m->shown->shelf_place, &spot);
        bool on = 2 * (part->value < 3 ? spot.across : spot.down) == (float)(part->value % 3);
        near &= st->hover.value == part->value;
        uint32_t fill = on ? accent : rot_mix(style->field, accent, near ? .5f : 0);
        plate(c, part->box, on || near ? fill : style->field, style);
        align_icon(c, part->box, part->value, rot_paint(on ? rot_stripe_ink(accent) : style->ink));
        break;
    }
    case ROT_PART_BACK:
    case ROT_PART_READER:
        plate(c, part->box, near ? rot_mix(style->field, accent, c->m->moves ? c->m->moves->near : 1) : style->field,
              style);
        words(c, part->box, part->label, style->text, near ? rot_stripe_ink(accent) : style->ink, true);
        break;
    }
}

void rot_sliders(rot_canvas *c, rot_shelf_box b, uint32_t ink, bool round) {
    int in = b.w / 4, thick = b.w < 20 ? 1 : 2, knob = b.w < 20 ? 3 : 6;
    for (int i = 0; i < 2; i++) {
        int y = b.y + b.h * (i ? 13 : 7) / 20, x = i ? b.x + in + 1 : b.x + b.w - in - knob - 1;
        rot_put(c, rot_area(b.x + in, y - thick / 2, b.w - 2 * in, thick), UMBER_FILL, ink, 0);
        rot_put(c, rot_area(x, y - knob / 2, knob, knob), UMBER_FILL, ink, round ? (float)knob / 2 : 0);
    }
}

static void gear(rot_canvas *c, const rot_card_style *style) {
    rot_shelf_box b = c->l->settings;
    float on = c->m->settings ? 1 : rot_glow(c, ROT_SHELF_SETTINGS);
    plate(c, b, rot_mix(style->paper, style->ink, on), style);
    rot_sliders(c, b, rot_paint(on > .5f ? style->paper : style->ink), style->radius > 0);
}

static void move(rot_canvas *c, uint32_t first, uint32_t pane, float dx, float dy) {
    for (uint32_t i = first; i < c->count; i++) {
        c->commands[i].x += dx;
        c->commands[i].y += dy;
    }
    for (uint32_t i = pane; i < c->pane_count; i++) {
        c->panes[i].x += dx / c->surface;
        c->panes[i].y += dy / c->surface;
    }
}

static void sheet(rot_canvas *c, rot_shelf_box card, const rot_card_style *style) {
    float r = (float)style->radius;
    if (style->blur) {
        rot_shadow(c, card, r, 4, style->blur, style->glass ? 0x40000000U : 0x69000000U);
    } else if (style->drop) {
        rot_put(c, rot_area(style->drop, style->drop, card.w, card.h), UMBER_FILL, rot_paint(style->edge), 0);
    }
    if (style->glass && c->has_glass) {
        rot_pane(c, card, r, (uint32_t)style->glass - 1);
        /* Small words need more shade than a button does, over a white page above all. */
        rot_put(c, card, UMBER_FILL, 0x26000000U, r);
    } else {
        plate(c, card, style->paper, style);
    }
    if (style->glass) {
        rot_rim(c, card, r, 0x9effffffU, 0x1fffffffU, 1);
    }
}

/* The lines that a carried pile keeps to. */
static void guides(rot_canvas *c, const rot_shelf_settings *st, const rot_card_style *style, float unit) {
    float x = roundf(((float)c->l->corner_x + (c->l->left ? st->half[0] : -st->half[0])) * unit);
    float y = roundf(((float)c->l->corner_y + (c->l->top ? st->half[1] : -st->half[1])) * unit);
    c->aside = true;
    c->scale = 1;
    rot_carry(c, 0, 0, 1);
    uint32_t line = rot_paint(chosen(c, style));
    if (st->snapped[0]) {
        rot_put(c, rot_area((int)x, 0, 2, (int)((float)c->l->surface_height * unit)), UMBER_FILL, line, 0);
    }
    if (st->snapped[1]) {
        rot_put(c, rot_area(0, (int)y, (int)((float)c->l->surface_width * unit), 2), UMBER_FILL, line, 0);
    }
}

void rot_settings_draw(rot_canvas *c) {
    const rot_card_style *style = style_of(c->l->skin);
    float unit = c->scale / c->l->size;
    float left = roundf((float)c->l->origin_x * unit), top = roundf((float)c->l->origin_y * unit);
    if (c->l->settings.w && !style->glass) {
        gear(c, style);
    }
    move(c, 0, 0, left, top);
    c->clip[0] += (int)left;
    c->clip[1] += (int)top;
    c->clip[8] += (int)left;
    c->clip[9] += (int)top;
    if (c->m->carried && c->m->carried->carried) {
        guides(c, c->m->carried, style, unit);
    }
    const rot_shelf_settings *st = c->m->settings;
    if (!st) {
        c->scale = unit * c->l->size;
        rot_carry_none(c);
        return;
    }
    c->aside = true;
    if (c->l->sample.w) {
        /* The button as it will stand there, which only the map moves. */
        rot_shelf_box b = rot_button_box(c->l->skin), at = c->l->sample;
        c->scale = unit;
        c->colour = c->m->shown->overlay_color_rgba >> 8;
        rot_carry(c, 0, 0, c->m->moves ? c->m->moves->panel : 1);
        c->l->skin->button(c, rot_area(at.x + b.x, at.y + b.y, b.w, b.h), ROT_SHELF_STOP, "Stop");
    }
    rot_shelf_box p = c->l->panel;
    uint32_t accent = chosen(c, style), first = c->count, pane = c->pane_count;
    c->scale = unit * st->fit;
    c->snap = true;
    rot_shelf_box card = rot_area(0, 0, WIDTH, st->body.y + st->body.h);
    /* The card comes out from behind the pile. */
    float shown = c->m->moves ? c->m->moves->panel : 1;
    rot_carry(c, (c->l->left ? -18 : 18) * (1 - shown), 0, shown);
    sheet(c, card, style);
    float dx = roundf((float)p.x * unit), dy = roundf((float)p.y * unit);
    c->clip[4] = (int)dx;
    c->clip[5] = (int)(dy + roundf((float)st->body.y * c->scale));
    c->clip[6] = (int)roundf((float)WIDTH * c->scale);
    c->clip[7] = (int)roundf((float)(st->body.h - style->line) * c->scale);
    for (int layer = FIELDS; layer <= WORDS; layer++) {
        for (size_t i = 0; i < st->count; i++) {
            const rot_part *part = &st->parts[i];
            bool header = i < ROT_HEADER_PARTS, chosen_one = part->kind == ROT_PART_CHOICE;
            if ((layer != WORDS && !chosen_one) || (!header && (part->box.y + part->box.h <= st->body.y - 40 ||
                                                                part->box.y >= st->body.y + st->body.h + 40))) {
                continue;
            }
            uint32_t from = c->count;
            if (layer == WORDS) {
                draw_part(c, part, style, accent);
            } else {
                bed(c, part, layer, style, accent);
            }
            for (uint32_t j = from; !header && j < c->count; j++) {
                c->commands[j].clip = 2;
            }
        }
    }
    if (st->reach > card.h) {
        int length = st->body.h * card.h / st->reach, way = st->body.h - length - 4;
        int y = st->body.y + 2 + way * st->scroll / (st->reach - card.h);
        rot_put(c, rot_area(WIDTH - 7, y, 3, length), UMBER_FILL, rot_paint(style->quiet), 1);
    }
    move(c, first, pane, dx, dy);
    c->scale = unit * c->l->size;
    rot_carry_none(c);
}
