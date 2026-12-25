#define _POSIX_C_SOURCE 200809L

#include "engine/page.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Tiny stand-in for src/engine/page.h used only while src/engine/page.c is absent.
 * Performs exact vertical matching and spills rows to an unlinked file. */

enum {
    STANDIN_MAX_PARTS = 32,
    STANDIN_MARK_H = 24,
    STANDIN_MIN_OVERLAP = 32,
};

typedef struct standin_part {
    int fd;
    uint32_t rows;
    uint32_t lost_before;
    rot_page_part info;
} standin_part;

struct rot_page {
    char spill_dir[1024];
    uint32_t width;
    uint32_t height;
    size_t row_bytes;
    uint8_t *prev;
    uint8_t *held;
    bool has_held;
    int32_t cur_y;
    uint32_t pending_lost;
    standin_part parts[STANDIN_MAX_PARTS];
    size_t part_count;
    rot_page_part out_parts[STANDIN_MAX_PARTS];
    uint32_t total_height;
    bool finished;
    rot_page_stats stats;
};

static bool ensure_dir(const char *path) {
    char buf[1024];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof buf) {
        return false;
    }
    memcpy(buf, path, n + 1U);
    for (char *p = buf + 1; *p != '\0'; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(buf, 0755) != 0 && errno != EEXIST) {
                return false;
            }
            *p = '/';
        }
    }
    return mkdir(buf, 0755) == 0 || errno == EEXIST;
}

static int open_spill_fd(const char *dir) {
    if (!ensure_dir(dir)) {
        return -1;
    }
    char tmpl[1200];
    int n = snprintf(tmpl, sizeof tmpl, "%s/standin-XXXXXX", dir);
    if (n <= 0 || (size_t)n >= sizeof tmpl) {
        return -1;
    }
    int fd = mkstemp(tmpl);
    if (fd >= 0) {
        unlink(tmpl);
    }
    return fd;
}

static bool pwrite_all(int fd, const uint8_t *buf, size_t n, off_t off) {
    size_t done = 0;
    while (done < n) {
        ssize_t w = pwrite(fd, buf + done, n - done, off + (off_t)done);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        done += (size_t)w;
    }
    return true;
}

static bool pread_all(int fd, uint8_t *buf, size_t n, off_t off) {
    size_t done = 0;
    while (done < n) {
        ssize_t r = pread(fd, buf + done, n - done, off + (off_t)done);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) {
                continue;
            }
            return false;
        }
        done += (size_t)r;
    }
    return true;
}

static bool row_is_flat(const uint8_t *row, uint32_t w) {
    for (uint32_t x = 1; x < w; ++x) {
        if (memcmp(row, row + (size_t)x * 4U, 3U) != 0) {
            return false;
        }
    }
    return true;
}

static bool try_probe(const uint8_t *a, const uint8_t *b, uint32_t w, uint32_t h, int32_t probe, int32_t *out_dy) {
    size_t rb = (size_t)w * 4U;
    const uint8_t *prow = b + (size_t)probe * rb;
    int32_t best_dy = 0;
    uint32_t hits = 0;
    for (uint32_t ay = 0; ay < h; ++ay) {
        if (memcmp(a + (size_t)ay * rb, prow, rb) != 0) {
            continue;
        }
        int32_t dy = (int32_t)ay - probe;
        int32_t ov_h = (int32_t)h - (dy < 0 ? -dy : dy);
        if (ov_h < STANDIN_MIN_OVERLAP) {
            continue;
        }
        int32_t a0 = dy > 0 ? dy : 0;
        int32_t b0 = dy < 0 ? -dy : 0;
        if (memcmp(a + (size_t)a0 * rb, b + (size_t)b0 * rb, (size_t)ov_h * rb) == 0) {
            uint32_t textured = 0;
            for (int32_t r = 0; r < ov_h; ++r) {
                if (!row_is_flat(b + (size_t)(b0 + r) * rb, w)) {
                    textured += 1U;
                }
            }
            if (textured >= 8U) {
                best_dy = dy;
                hits += 1U;
            }
        }
    }
    if (hits != 1U) {
        return false;
    }
    *out_dy = best_dy;
    return true;
}

static bool match_vertical_exact(const uint8_t *a, const uint8_t *b, uint32_t w, uint32_t h, int32_t *out_dy) {
    size_t rb = (size_t)w * 4U;
    uint32_t anchors[3] = {h / 2U, h / 8U, h - 1U - h / 8U};
    for (int t = 0; t < 3; ++t) {
        int32_t probe = -1;
        for (uint32_t k = 0; k < h / 4U + 1U; ++k) {
            uint32_t cand = anchors[t] + ((k & 1U) == 0U ? (k / 2U) : 0U);
            if ((k & 1U) != 0U && anchors[t] > (k + 1U) / 2U) {
                cand = anchors[t] - (k + 1U) / 2U;
            }
            if (cand < h && !row_is_flat(b + (size_t)cand * rb, w)) {
                probe = (int32_t)cand;
                break;
            }
        }
        if (probe >= 0 && try_probe(a, b, w, h, probe, out_dy)) {
            return true;
        }
    }
    return false;
}

static bool write_frame_to_part(rot_page *p, standin_part *sp, int32_t y, const uint8_t *rgba) {
    if (y < 0) {
        return false;
    }
    off_t off = (off_t)(uint64_t)(uint32_t)y * (off_t)p->row_bytes;
    if (!pwrite_all(sp->fd, rgba, p->row_bytes * p->height, off)) {
        return false;
    }
    uint32_t end_y = (uint32_t)y + p->height;
    if (end_y > sp->rows) {
        sp->rows = end_y;
        p->stats.spilled_bytes += (uint64_t)(end_y - (uint32_t)y) * p->row_bytes;
    }
    return true;
}

static bool start_part(rot_page *p, const uint8_t *rgba, uint32_t lost_before) {
    if (p->part_count >= STANDIN_MAX_PARTS) {
        return false;
    }
    int fd = open_spill_fd(p->spill_dir);
    if (fd < 0) {
        return false;
    }
    standin_part *sp = &p->parts[p->part_count];
    *sp = (standin_part){.fd = fd, .rows = 0, .lost_before = lost_before};
    if (!write_frame_to_part(p, sp, 0, rgba)) {
        close(fd);
        return false;
    }
    p->part_count += 1U;
    p->cur_y = 0;
    return true;
}

rot_status rot_page_open(const rot_page_config *cfg, rot_page **out) {
    if (out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    rot_page *p = calloc(1, sizeof *p);
    if (p == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    if (cfg != NULL && cfg->spill_dir != NULL && cfg->spill_dir[0] != '\0') {
        snprintf(p->spill_dir, sizeof p->spill_dir, "%s", cfg->spill_dir);
    } else {
        const char *xdg = getenv("XDG_CACHE_HOME");
        const char *home = getenv("HOME");
        if (xdg != NULL && xdg[0] != '\0') {
            snprintf(p->spill_dir, sizeof p->spill_dir, "%s/rotulus/standin", xdg);
        } else {
            snprintf(p->spill_dir, sizeof p->spill_dir, "%s/.local/cache/rotulus/standin", home != NULL ? home : ".");
        }
    }
    *out = p;
    return ROT_OK;
}

void rot_page_close(rot_page *page) {
    if (page == NULL) {
        return;
    }
    for (size_t i = 0; i < page->part_count; ++i) {
        if (page->parts[i].fd >= 0) {
            close(page->parts[i].fd);
        }
    }
    free(page->prev);
    free(page->held);
    free(page);
}

static bool copy_frame_packed(const rot_frame *f, uint8_t *dst) {
    size_t rb = (size_t)f->width * 4U;
    for (uint32_t y = 0; y < f->height; ++y) {
        const uint8_t *src = f->pixels + (size_t)y * f->stride;
        uint8_t *out = dst + (size_t)y * rb;
        if (!f->bgr) {
            memcpy(out, src, rb);
        } else {
            for (uint32_t x = 0; x < f->width; ++x) {
                out[x * 4U + 0U] = src[x * 4U + 2U];
                out[x * 4U + 1U] = src[x * 4U + 1U];
                out[x * 4U + 2U] = src[x * 4U + 0U];
                out[x * 4U + 3U] = 255U;
            }
        }
    }
    return true;
}

rot_status rot_page_add(rot_page *page, const rot_frame *frame, rot_page_step *out) {
    if (page == NULL || frame == NULL || frame->pixels == NULL || out == NULL || page->finished) {
        return ROT_ERR_INVALID_ARG;
    }
    page->stats.frames += 1U;
    if (page->width == 0U) {
        page->width = frame->width;
        page->height = frame->height;
        page->row_bytes = (size_t)frame->width * 4U;
        page->prev = malloc(page->row_bytes * frame->height);
        page->held = malloc(page->row_bytes * frame->height);
        if (page->prev == NULL || page->held == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        copy_frame_packed(frame, page->prev);
        if (!start_part(page, page->prev, 0U)) {
            return ROT_ERR_IO;
        }
        page->stats.exact += 1U;
        *out = (rot_page_step){.event = ROT_PAGE_FOLLOWED, .part = 0U, .x = 0, .y = 0, .exact = true};
        return ROT_OK;
    }
    if (frame->width != page->width || frame->height != page->height) {
        return ROT_ERR_INVALID_ARG;
    }
    uint8_t *curr = malloc(page->row_bytes * page->height);
    if (curr == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    copy_frame_packed(frame, curr);
    uint32_t cur_part = (uint32_t)(page->part_count - 1U);

    if (memcmp(curr, page->prev, page->row_bytes * page->height) == 0) {
        free(curr);
        page->stats.same += 1U;
        *out = (rot_page_step){.event = ROT_PAGE_SAME, .part = cur_part, .x = 0, .y = page->cur_y, .exact = true};
        return ROT_OK;
    }
    int32_t dy = 0;
    if (match_vertical_exact(page->prev, curr, page->width, page->height, &dy) && page->cur_y + dy >= 0) {
        page->cur_y += dy;
        standin_part *sp = &page->parts[cur_part];
        if (!write_frame_to_part(page, sp, page->cur_y, curr)) {
            free(curr);
            return ROT_ERR_IO;
        }
        memcpy(page->prev, curr, page->row_bytes * page->height);
        free(curr);
        page->has_held = false;
        page->stats.exact += 1U;
        *out = (rot_page_step){.event = ROT_PAGE_FOLLOWED, .part = cur_part, .x = 0, .y = page->cur_y, .exact = true};
        return ROT_OK;
    }
    if (page->has_held && match_vertical_exact(page->held, curr, page->width, page->height, &dy) && dy >= 0) {
        if (!start_part(page, page->held, page->pending_lost)) {
            free(curr);
            return ROT_ERR_IO;
        }
        cur_part = (uint32_t)(page->part_count - 1U);
        page->cur_y = dy;
        if (!write_frame_to_part(page, &page->parts[cur_part], page->cur_y, curr)) {
            free(curr);
            return ROT_ERR_IO;
        }
        memcpy(page->prev, curr, page->row_bytes * page->height);
        free(curr);
        page->has_held = false;
        page->pending_lost = 0U;
        page->stats.exact += 1U;
        *out = (rot_page_step){.event = ROT_PAGE_BROKEN, .part = cur_part, .x = 0, .y = page->cur_y, .exact = true};
        return ROT_OK;
    }
    memcpy(page->held, curr, page->row_bytes * page->height);
    free(curr);
    page->has_held = true;
    page->pending_lost += 1U;
    page->stats.lost += 1U;
    *out = (rot_page_step){.event = ROT_PAGE_LOST, .part = cur_part, .x = 0, .y = page->cur_y, .exact = false};
    return ROT_OK;
}

rot_page_stats rot_page_statistics(const rot_page *page) {
    if (page == NULL) {
        return (rot_page_stats){0};
    }
    return page->stats;
}

static rot_status standin_read(void *ctx, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    rot_page *p = ctx;
    if (y + rows > p->total_height) {
        return ROT_ERR_INVALID_ARG;
    }
    for (uint32_t r = 0; r < rows; ++r) {
        uint32_t cy = y + r;
        uint8_t *dst = rgba + (size_t)r * stride;
        bool filled = false;
        for (size_t k = 0; k < p->part_count; ++k) {
            const rot_page_part *pi = &p->out_parts[k];
            uint32_t ph = (uint32_t)(pi->bounds.y1 - pi->bounds.y0);
            if (cy >= pi->y_start && cy < pi->y_start + ph) {
                off_t off = (off_t)(uint64_t)(cy - pi->y_start) * (off_t)p->row_bytes;
                if (!pread_all(p->parts[k].fd, dst, p->row_bytes, off)) {
                    return ROT_ERR_IO;
                }
                filled = true;
                break;
            }
        }
        if (!filled) {
            for (uint32_t x = 0; x < p->width; ++x) {
                dst[x * 4U + 0U] = 220;
                dst[x * 4U + 1U] = 180;
                dst[x * 4U + 2U] = 60;
                dst[x * 4U + 3U] = 255;
            }
        }
    }
    return ROT_OK;
}

rot_status rot_page_finish(rot_page *page, bool marks, double scale, rot_row_source *out_source) {
    (void)scale;
    if (page == NULL || out_source == NULL || page->part_count == 0U) {
        return ROT_ERR_INVALID_ARG;
    }
    page->finished = true;
    uint32_t y = 0;
    for (size_t k = 0; k < page->part_count; ++k) {
        uint32_t mh = (marks && k > 0U) ? STANDIN_MARK_H : 0U;
        uint32_t my = y;
        y += mh;
        page->out_parts[k] = (rot_page_part){
            .bounds = {.x0 = 0, .y0 = 0, .x1 = (int32_t)page->width, .y1 = (int32_t)page->parts[k].rows},
            .averaged = false,
            .lost_before = page->parts[k].lost_before,
            .y_start = y,
            .mark_y = my,
            .mark_height = mh,
        };
        y += page->parts[k].rows;
    }
    page->total_height = y;
    *out_source = (rot_row_source){
        .width = page->width,
        .height = page->total_height,
        .has_unseen = false,
        .context = page,
        .read = standin_read,
    };
    return ROT_OK;
}

const rot_page_part *rot_page_parts(const rot_page *page, size_t *out_count) {
    if (page == NULL || out_count == NULL) {
        return NULL;
    }
    *out_count = page->part_count;
    return page->out_parts;
}
