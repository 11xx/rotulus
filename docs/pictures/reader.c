/* Reader window for the README pictures: an article on paper-coloured ground, scrolled by commands on standard input.
 * Usage: reader ARTICLE plain|bars              show the window, then scroll to each logical row read from stdin
 *        reader ARTICLE plain|bars page FILE    write the whole page as a PNG, the picture a perfect capture gives
 *        reader wallpaper FILE                  write the wallpaper
 * "plain" keeps a header in place while the page scrolls; "bars" keeps a header and a footer. */
#define _GNU_SOURCE
#include "xdg-shell-client.h"

#include <cairo.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

/* Logical pixels. The captured region is the page view, VIEW_X,VIEW_Y with PAGE_W x VIEW_H, inside the dark window. */
enum {
    SCALE = 2,
    PAGE_W = 520,
    VIEW_H = 432,
    VIEW_X = 28,
    VIEW_Y = 48,
    WINDOW_W = PAGE_W + 2 * VIEW_X,
    WINDOW_H = VIEW_Y + VIEW_H + 28,
    HEADER_H = 46,
    FOOTER_H = 40,
    MARGIN = 42,
    PAGE_MAX = 4000,
    WALL_W = 1280,
    WALL_H = 720,
};

typedef struct rgb {
    double r, g, b;
} rgb;

static const rgb paper = {0.953, 0.914, 0.835};
static const rgb paper_bar = {0.918, 0.867, 0.769};
static const rgb paper_edge = {0.796, 0.718, 0.584};
static const rgb ink = {0.180, 0.137, 0.118};
static const rgb ink_soft = {0.435, 0.353, 0.290};
static const rgb rubric = {0.624, 0.196, 0.137};
static const rgb leaf = {0.988, 0.965, 0.910};
static const rgb wood = {0.451, 0.286, 0.184};

typedef struct app {
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *shell;
    struct wl_surface *surface;
    struct wl_buffer *buffers[2];
    cairo_surface_t *images[2];
    cairo_surface_t *page;
    double page_h;
    int turn;
    bool bars, configured, shown;
} app;

static void use(cairo_t *c, rgb v) {
    cairo_set_source_rgb(c, v.r, v.g, v.b);
}

static void box(cairo_t *c, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(c);
    cairo_arc(c, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(c, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(c, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(c, x + r, y + r, r, M_PI, 1.5 * M_PI);
    cairo_close_path(c);
}

/* Draws words wrapped to width at x,y and returns their height. Whole-pixel lines keep every row reproducible. */
static double words(cairo_t *c, double x, double y, double width, const char *font, double lead, PangoAlignment align,
                    const char *text) {
    PangoLayout *layout = pango_cairo_create_layout(c);
    PangoFontDescription *desc = pango_font_description_from_string(font);
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_width(layout, (int)(width * PANGO_SCALE));
    pango_layout_set_alignment(layout, align);
    pango_layout_set_wrap(layout, PANGO_WRAP_WORD);
    pango_layout_set_text(layout, text, -1);
    int count = pango_layout_get_line_count(layout);
    PangoLayoutIter *iter = pango_layout_get_iter(layout);
    for (int i = 0; i < count; i++) {
        PangoRectangle at;
        pango_layout_iter_get_line_extents(iter, NULL, &at);
        cairo_move_to(c, x + (double)at.x / PANGO_SCALE, y + lead * i + lead * 0.74);
        pango_cairo_show_layout_line(c, pango_layout_iter_get_line_readonly(iter));
        pango_layout_iter_next_line(iter);
    }
    pango_layout_iter_free(iter);
    pango_font_description_free(desc);
    g_object_unref(layout);
    return lead * count;
}

/* Rows of writing, the last one short. */
static void writing(cairo_t *c, double x, double y, double w, int rows, double gap, double thick) {
    static const double lengths[] = {1, 0.94, 0.98, 0.9, 1, 0.96};
    use(c, ink_soft);
    for (int i = 0; i < rows; i++) {
        double len = i == rows - 1 ? 0.55 : lengths[i % 6];
        box(c, x, y + i * gap, w * len, thick, thick / 2);
        cairo_fill(c);
    }
}

static void capital(cairo_t *c, double x, double y, double s) {
    use(c, rubric);
    box(c, x, y, s, s, 2);
    cairo_fill(c);
    use(c, leaf);
    cairo_arc(c, x + s / 2, y + s / 2, s * 0.24, 0, 2 * M_PI);
    cairo_set_line_width(c, s * 0.12);
    cairo_stroke(c);
}

/* A roller seen from the side of its length, with a knob at either end. */
static void roller(cairo_t *c, double x, double y, double length, double thick, bool upright) {
    cairo_save(c);
    cairo_translate(c, x, y);
    if (upright) {
        cairo_rotate(c, M_PI / 2);
        cairo_translate(c, 0, -thick);
    }
    use(c, wood);
    box(c, -9, thick * 0.28, length + 18, thick * 0.44, thick * 0.2);
    cairo_fill(c);
    box(c, -14, thick * 0.14, 8, thick * 0.72, 3);
    cairo_fill(c);
    box(c, length + 6, thick * 0.14, 8, thick * 0.72, 3);
    cairo_fill(c);
    cairo_pattern_t *round = cairo_pattern_create_linear(0, 0, 0, thick);
    cairo_pattern_add_color_stop_rgb(round, 0, 0.93, 0.87, 0.76);
    cairo_pattern_add_color_stop_rgb(round, 0.35, 0.98, 0.95, 0.88);
    cairo_pattern_add_color_stop_rgb(round, 1, 0.77, 0.68, 0.54);
    cairo_set_source(c, round);
    box(c, 0, 0, length, thick, thick * 0.32);
    cairo_fill_preserve(c);
    cairo_pattern_destroy(round);
    use(c, paper_edge);
    cairo_set_line_width(c, 1);
    cairo_stroke(c);
    cairo_restore(c);
}

static void sheet(cairo_t *c, double x, double y, double w, double h) {
    use(c, leaf);
    cairo_rectangle(c, x, y, w, h);
    cairo_fill_preserve(c);
    use(c, paper_edge);
    cairo_set_line_width(c, 1);
    cairo_stroke(c);
}

static void seam(cairo_t *c, double x, double y, double w) {
    use(c, wood);
    cairo_set_line_width(c, 1.4);
    cairo_set_line_cap(c, CAIRO_LINE_CAP_ROUND);
    for (double at = x + 7; at < x + w - 6; at += 11) {
        cairo_move_to(c, at, y - 4);
        cairo_line_to(c, at + 4, y + 4);
    }
    cairo_stroke(c);
}

static double draw_hanging(cairo_t *c, double y) {
    double w = 210, x = (PAGE_W - w) / 2, h = 236;
    sheet(c, x + 5, y + 14, w - 10, h - 24);
    capital(c, x + 26, y + 36, 24);
    writing(c, x + 58, y + 39, w - 84, 3, 10, 3);
    writing(c, x + 26, y + 70, w - 52, 5, 10, 3);
    seam(c, x + 5, y + 130, w - 10);
    capital(c, x + 26, y + 146, 14);
    writing(c, x + 48, y + 148, w - 74, 2, 10, 3);
    writing(c, x + 26, y + 168, w - 52, 4, 10, 3);
    roller(c, x, y, w, 24, false);
    roller(c, x, y + h - 24, w, 30, false);
    return h + 6;
}

static double draw_layouts(cairo_t *c, double y) {
    double x = MARGIN + 12, w = 252, h = 116;
    sheet(c, x + 10, y + 34, w - 20, h - 12);
    for (int i = 0; i < 3; i++) {
        writing(c, x + 38 + i * 61, y + 50, 50, 8, 9.5, 2.6);
    }
    roller(c, x, y + 28, h, 22, true);
    roller(c, x + w - 22, y + 28, h, 22, true);

    double s = 104, left = PAGE_W - MARGIN - 12 - s;
    sheet(c, left + 4, y + 10, s - 8, 156);
    writing(c, left + 18, y + 32, s - 36, 12, 9.5, 2.6);
    roller(c, left, y, s, 20, false);
    roller(c, left, y + 152, s, 24, false);
    return 180;
}

static void draw_header(cairo_t *c) {
    use(c, paper_bar);
    cairo_rectangle(c, 0, 0, PAGE_W, HEADER_H);
    cairo_fill(c);
    use(c, paper_edge);
    cairo_rectangle(c, 0, HEADER_H - 1, PAGE_W, 1);
    cairo_fill(c);
    use(c, rubric);
    words(c, MARGIN, 11, 260, "P052 Bold 18px", 24, PANGO_ALIGN_LEFT, "The Reading Room");
    use(c, ink_soft);
    words(c, PAGE_W - MARGIN - 200, 11, 200, "P052 16px", 24, PANGO_ALIGN_RIGHT, "Contents   Search");
}

static void draw_footer(cairo_t *c, double y) {
    use(c, paper_bar);
    cairo_rectangle(c, 0, y, PAGE_W, FOOTER_H);
    cairo_fill(c);
    use(c, paper_edge);
    cairo_rectangle(c, 0, y, PAGE_W, 1);
    cairo_fill(c);
    use(c, ink_soft);
    words(c, MARGIN, y + 8, 200, "P052 16px", 24, PANGO_ALIGN_LEFT, "Share");
    words(c, PAGE_W - MARGIN - 200, y + 8, 200, "P052 16px", 24, PANGO_ALIGN_RIGHT, "Next article");
}

/* Lays the article out below the header and returns the height of the page. */
static double draw_article(cairo_t *c, FILE *article) {
    double y = HEADER_H + 30, inner = PAGE_W - 2 * MARGIN;
    char line[4096];
    while (fgets(line, sizeof line, article) != NULL) {
        line[strcspn(line, "\n")] = '\0';
        if (line[0] == '\0') {
            continue;
        }
        if (strncmp(line, "## ", 3) == 0) {
            use(c, rubric);
            y += 12;
            y += words(c, MARGIN, y, inner, "P052 Bold 23px", 30, PANGO_ALIGN_LEFT, line + 3) + 6;
        } else if (strncmp(line, "# ", 2) == 0) {
            use(c, ink);
            y += words(c, MARGIN, y, inner, "P052 Bold 42px", 46, PANGO_ALIGN_LEFT, line + 2) + 6;
        } else if (strncmp(line, "> ", 2) == 0) {
            use(c, ink_soft);
            y += words(c, MARGIN, y, inner, "P052 Italic 20px", 27, PANGO_ALIGN_LEFT, line + 2) + 16;
        } else if (strcmp(line, "! hanging") == 0) {
            y += 8 + draw_hanging(c, y + 8) + 14;
        } else if (strcmp(line, "! layouts") == 0) {
            y += 6 + draw_layouts(c, y + 6) + 14;
        } else {
            use(c, ink);
            y += words(c, MARGIN, y, inner, "P052 18px", 27, PANGO_ALIGN_LEFT, line) + 14;
        }
    }
    return ceil(y + 24);
}

static cairo_surface_t *canvas(double w, double h, cairo_t **out) {
    cairo_surface_t *image = cairo_image_surface_create(CAIRO_FORMAT_RGB24, (int)(w * SCALE), (int)(h * SCALE));
    *out = cairo_create(image);
    cairo_scale(*out, SCALE, SCALE);
    use(*out, paper);
    cairo_paint(*out);
    return image;
}

/* The page without its fixed parts; the footer, when there is one, leaves its height free below the article. */
static bool load_page(app *a, const char *path) {
    FILE *article = fopen(path, "r");
    if (article == NULL) {
        return false;
    }
    cairo_t *c = NULL;
    cairo_surface_t *tall = canvas(PAGE_W, PAGE_MAX, &c);
    a->page_h = draw_article(c, article) + (a->bars ? FOOTER_H : 0);
    cairo_destroy(c);
    fclose(article);
    a->page = tall;
    return a->page_h < PAGE_MAX;
}

static bool write_page(const app *a, const char *path) {
    cairo_t *c = NULL;
    cairo_surface_t *image = canvas(PAGE_W, a->page_h, &c);
    cairo_save(c);
    cairo_identity_matrix(c);
    cairo_set_source_surface(c, a->page, 0, 0);
    cairo_paint(c);
    cairo_restore(c);
    draw_header(c);
    if (a->bars) {
        draw_footer(c, a->page_h - FOOTER_H);
    }
    cairo_destroy(c);
    bool ok = cairo_surface_write_to_png(image, path) == CAIRO_STATUS_SUCCESS;
    cairo_surface_destroy(image);
    return ok;
}

static bool write_wallpaper(const char *path) {
    cairo_t *c = NULL;
    cairo_surface_t *image = canvas(WALL_W, WALL_H, &c);
    cairo_pattern_t *sky = cairo_pattern_create_linear(0, 0, WALL_W * 0.35, WALL_H);
    cairo_pattern_add_color_stop_rgb(sky, 0, 0.075, 0.098, 0.180);
    cairo_pattern_add_color_stop_rgb(sky, 0.55, 0.196, 0.169, 0.298);
    cairo_pattern_add_color_stop_rgb(sky, 1, 0.376, 0.227, 0.329);
    cairo_set_source(c, sky);
    cairo_paint(c);
    cairo_pattern_destroy(sky);
    static const rgb hills[] = {{0.255, 0.204, 0.337},
                                {0.204, 0.176, 0.306},
                                {0.153, 0.145, 0.267},
                                {0.106, 0.114, 0.216},
                                {0.067, 0.082, 0.161}};
    for (int i = 0; i < 5; i++) {
        double base = 300 + i * 92;
        cairo_move_to(c, 0, WALL_H);
        for (int x = 0; x <= WALL_W; x += 4) {
            double t = (double)x / WALL_W * 2 * M_PI;
            double rise = 52 * sin(t * (0.8 + 0.22 * i) + i * 1.9) + 20 * sin(t * (1.9 + 0.3 * i) + i * 0.7);
            cairo_line_to(c, x, base + rise);
        }
        cairo_line_to(c, WALL_W, WALL_H);
        cairo_close_path(c);
        cairo_pattern_t *fade = cairo_pattern_create_linear(0, base - 70, 0, base + 230);
        cairo_pattern_add_color_stop_rgb(fade, 0, hills[i].r * 1.22, hills[i].g * 1.18, hills[i].b * 1.14);
        cairo_pattern_add_color_stop_rgb(fade, 1, hills[i].r * 0.86, hills[i].g * 0.88, hills[i].b * 0.92);
        cairo_set_source(c, fade);
        cairo_fill(c);
        cairo_pattern_destroy(fade);
    }
    cairo_destroy(c);
    bool ok = cairo_surface_write_to_png(image, path) == CAIRO_STATUS_SUCCESS;
    cairo_surface_destroy(image);
    return ok;
}

static void draw_window(app *a, cairo_surface_t *image, int row) {
    cairo_t *c = cairo_create(image);
    cairo_set_operator(c, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(c, 0, 0, 0, 0);
    cairo_paint(c);
    cairo_set_operator(c, CAIRO_OPERATOR_OVER);
    cairo_scale(c, SCALE, SCALE);
    box(c, 0, 0, WINDOW_W, WINDOW_H, 14);
    cairo_set_source_rgb(c, 0.098, 0.090, 0.122);
    cairo_fill(c);
    box(c, 0.5, 0.5, WINDOW_W - 1, WINDOW_H - 1, 13.5);
    cairo_set_source_rgba(c, 1, 1, 1, 0.12);
    cairo_set_line_width(c, 1);
    cairo_stroke(c);
    for (int i = 0; i < 3; i++) {
        cairo_arc(c, VIEW_X + 6 + i * 20, 23, 5.5, 0, 2 * M_PI);
        cairo_set_source_rgba(c, 1, 1, 1, 0.2);
        cairo_fill(c);
    }
    double travel = a->page_h - VIEW_H, thumb = VIEW_H * VIEW_H / a->page_h;
    box(c, WINDOW_W - 14, VIEW_Y + (VIEW_H - thumb) * row / travel, 5, thumb, 2.5);
    cairo_set_source_rgba(c, 1, 1, 1, 0.3);
    cairo_fill(c);

    cairo_translate(c, VIEW_X, VIEW_Y);
    cairo_rectangle(c, 0, 0, PAGE_W, VIEW_H);
    cairo_clip(c);
    cairo_save(c);
    cairo_scale(c, 1.0 / SCALE, 1.0 / SCALE);
    cairo_set_source_surface(c, a->page, 0, -row * SCALE);
    cairo_pattern_set_filter(cairo_get_source(c), CAIRO_FILTER_NEAREST);
    cairo_paint(c);
    cairo_restore(c);
    draw_header(c);
    if (a->bars) {
        draw_footer(c, VIEW_H - FOOTER_H);
    }
    cairo_destroy(c);
    cairo_surface_flush(image);
}

static bool open_buffers(app *a) {
    int w = WINDOW_W * SCALE, h = WINDOW_H * SCALE;
    size_t size = (size_t)w * (size_t)h * 4U;
    int fd = memfd_create("pixels", 0);
    if (fd < 0 || ftruncate(fd, (off_t)(2 * size)) != 0) {
        return false;
    }
    unsigned char *pixels = mmap(NULL, 2 * size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
        return false;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(a->shm, fd, (int32_t)(2 * size));
    for (int i = 0; i < 2; i++) {
        a->images[i] = cairo_image_surface_create_for_data(pixels + (size_t)i * size, CAIRO_FORMAT_ARGB32, w, h, w * 4);
        a->buffers[i] =
            wl_shm_pool_create_buffer(pool, (int32_t)((size_t)i * size), w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
    }
    return true;
}

static void on_frame(void *data, struct wl_callback *callback, uint32_t time) {
    (void)time;
    app *a = data;
    a->shown = true;
    wl_callback_destroy(callback);
}
static const struct wl_callback_listener frame_listener = {.done = on_frame};

/* Shows the page from row on and returns once the compositor asked for the next frame. */
static bool show(app *a, struct wl_display *display, int row) {
    a->turn = 1 - a->turn;
    draw_window(a, a->images[a->turn], row);
    a->shown = false;
    wl_callback_add_listener(wl_surface_frame(a->surface), &frame_listener, a);
    wl_surface_set_buffer_scale(a->surface, SCALE);
    wl_surface_attach(a->surface, a->buffers[a->turn], 0, 0);
    wl_surface_damage_buffer(a->surface, 0, 0, INT32_MAX, INT32_MAX);
    wl_surface_commit(a->surface);
    while (!a->shown) {
        if (wl_display_dispatch(display) < 0) {
            return false;
        }
    }
    return true;
}

static void on_ping(void *data, struct xdg_wm_base *shell, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(shell, serial);
}
static const struct xdg_wm_base_listener shell_listener = {.ping = on_ping};

static void on_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface,
                      uint32_t version) {
    (void)version;
    app *a = data;
    if (strcmp(interface, wl_compositor_interface.name) == 0) {
        a->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
    } else if (strcmp(interface, wl_shm_interface.name) == 0) {
        a->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
        a->shell = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(a->shell, &shell_listener, NULL);
    }
}
static void on_global_gone(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data, (void)registry, (void)name;
}
static const struct wl_registry_listener registry_listener = {.global = on_global, .global_remove = on_global_gone};

static void on_surface_configure(void *data, struct xdg_surface *surface, uint32_t serial) {
    app *a = data;
    xdg_surface_ack_configure(surface, serial);
    a->configured = true;
}
static const struct xdg_surface_listener surface_listener = {.configure = on_surface_configure};

static void on_configure(void *data, struct xdg_toplevel *top, int32_t w, int32_t h, struct wl_array *states) {
    (void)data, (void)top, (void)w, (void)h, (void)states;
}
static void on_close(void *data, struct xdg_toplevel *top) {
    (void)data, (void)top;
    _exit(0);
}
static const struct xdg_toplevel_listener toplevel_listener = {.configure = on_configure, .close = on_close};

static int run_window(app *a) {
    struct wl_display *display = wl_display_connect(NULL);
    if (display == NULL) {
        return 2;
    }
    wl_registry_add_listener(wl_display_get_registry(display), &registry_listener, a);
    wl_display_roundtrip(display);
    if (a->compositor == NULL || a->shm == NULL || a->shell == NULL || !open_buffers(a)) {
        return 1;
    }
    a->surface = wl_compositor_create_surface(a->compositor);
    struct xdg_surface *xdg = xdg_wm_base_get_xdg_surface(a->shell, a->surface);
    xdg_surface_add_listener(xdg, &surface_listener, a);
    struct xdg_toplevel *top = xdg_surface_get_toplevel(xdg);
    xdg_toplevel_add_listener(top, &toplevel_listener, NULL);
    xdg_toplevel_set_title(top, "reader");
    xdg_toplevel_set_app_id(top, "reader");
    xdg_toplevel_set_min_size(top, WINDOW_W, WINDOW_H);
    xdg_toplevel_set_max_size(top, WINDOW_W, WINDOW_H);
    wl_surface_commit(a->surface);
    while (!a->configured) {
        if (wl_display_dispatch(display) < 0) {
            return 1;
        }
    }
    /* The first line out is the furthest row; each later line confirms a row that is now on screen. */
    int row = 0, last = (int)a->page_h - VIEW_H;
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (!show(a, display, 0)) {
        return 1;
    }
    printf("%d\n", last);
    while (scanf("%d", &row) == 1) {
        row = row < 0 ? 0 : row > last ? last : row;
        if (!show(a, display, row)) {
            return 1;
        }
        printf("%d\n", row);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "wallpaper") == 0) {
        return write_wallpaper(argv[2]) ? 0 : 1;
    }
    if (argc != 3 && !(argc == 5 && strcmp(argv[3], "page") == 0)) {
        fprintf(stderr, "usage: reader ARTICLE plain|bars [page FILE] | reader wallpaper FILE\n");
        return 2;
    }
    app a = {.bars = strcmp(argv[2], "bars") == 0};
    if (!load_page(&a, argv[1])) {
        fprintf(stderr, "reader: cannot lay out %s\n", argv[1]);
        return 1;
    }
    if (argc == 5) {
        return write_page(&a, argv[4]) ? 0 : 1;
    }
    return run_window(&a);
}
