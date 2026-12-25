#define _GNU_SOURCE

#include "cli_unmark.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cli_output.h"
#include "cli_signals.h"
#include "engine/mark.h"
#include "engine/writer.h"

typedef struct unmark_span {
    uint32_t src_y0;
    uint32_t dst_y0;
    uint32_t height;
} unmark_span;

typedef struct unmark_ctx {
    const rot_row_source *source;
    const unmark_span *spans;
    size_t span_count;
} unmark_ctx;

static bool unmark_cancelled(void *ctx) {
    (void)ctx;
    return rot_sig_cancel_requested();
}

static bool resolve_output_canonical(const char *path, char *buf, size_t cap) {
    char *direct = realpath(path, NULL);
    if (direct != NULL) {
        int n = snprintf(buf, cap, "%s", direct);
        free(direct);
        return n > 0 && (size_t)n < cap;
    }
    const char *slash = strrchr(path, '/');
    char dir_part[PATH_MAX];
    const char *base = path;
    if (slash == NULL) {
        snprintf(dir_part, sizeof dir_part, ".");
    } else if (slash == path) {
        snprintf(dir_part, sizeof dir_part, "/");
        base = slash + 1;
    } else {
        size_t dlen = (size_t)(slash - path);
        if (dlen >= sizeof dir_part) {
            return false;
        }
        memcpy(dir_part, path, dlen);
        dir_part[dlen] = '\0';
        base = slash + 1;
    }
    char *rdir = realpath(dir_part, NULL);
    if (rdir == NULL) {
        return false;
    }
    int n = (strcmp(rdir, "/") == 0) ? snprintf(buf, cap, "/%s", base) : snprintf(buf, cap, "%s/%s", rdir, base);
    free(rdir);
    return n > 0 && (size_t)n < cap;
}

static bool paths_refer_to_same_file(const char *in_path, const char *out_path) {
    if (strcmp(out_path, "-") == 0) {
        return false;
    }
    if (strcmp(in_path, out_path) == 0) {
        return true;
    }
    struct stat in_st = {0};
    struct stat out_st = {0};
    if (stat(in_path, &in_st) == 0 && stat(out_path, &out_st) == 0 && in_st.st_dev == out_st.st_dev &&
        in_st.st_ino == out_st.st_ino) {
        return true;
    }
    char in_canon[PATH_MAX];
    char out_canon[PATH_MAX];
    if (resolve_output_canonical(in_path, in_canon, sizeof in_canon) &&
        resolve_output_canonical(out_path, out_canon, sizeof out_canon) && strcmp(in_canon, out_canon) == 0) {
        return true;
    }
    return false;
}

static rot_status unmark_read(void *ctx_ptr, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    const unmark_ctx *ctx = ctx_ptr;
    if (ctx == NULL || ctx->source == NULL || rgba == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    uint32_t done = 0U;
    size_t si = 0U;
    while (si < ctx->span_count && ctx->spans[si].dst_y0 + ctx->spans[si].height <= y) {
        si += 1U;
    }
    while (done < rows) {
        if (si >= ctx->span_count) {
            return ROT_ERR_INVALID_ARG;
        }
        const unmark_span *sp = &ctx->spans[si];
        uint32_t cur_y = y + done;
        uint32_t off = cur_y - sp->dst_y0;
        uint32_t avail = sp->height - off;
        uint32_t take = (rows - done < avail) ? (rows - done) : avail;
        rot_status st =
            ctx->source->read(ctx->source->context, sp->src_y0 + off, take, rgba + (size_t)done * stride, stride);
        if (st != ROT_OK) {
            return st;
        }
        done += take;
        si += 1U;
    }
    return ROT_OK;
}

static rot_status build_kept_spans(uint32_t total_height, const rot_mark_found *found, size_t found_count,
                                   unmark_span **out_spans, size_t *out_count, uint32_t *out_height) {
    unmark_span *spans = calloc(found_count + 1U, sizeof *spans);
    if (spans == NULL) {
        return ROT_ERR_NO_MEMORY;
    }
    size_t count = 0U;
    uint32_t src_y = 0U;
    uint32_t dst_y = 0U;
    for (size_t i = 0U; i < found_count; ++i) {
        uint32_t m0 = found[i].rows.y0;
        uint32_t m1 = found[i].rows.y1;
        if (m0 > src_y) {
            uint32_t h = m0 - src_y;
            spans[count++] = (unmark_span){.src_y0 = src_y, .dst_y0 = dst_y, .height = h};
            dst_y += h;
        }
        if (m1 > src_y) {
            src_y = m1;
        }
    }
    if (src_y < total_height) {
        uint32_t h = total_height - src_y;
        spans[count++] = (unmark_span){.src_y0 = src_y, .dst_y0 = dst_y, .height = h};
        dst_y += h;
    }
    *out_spans = spans;
    *out_count = count;
    *out_height = dst_y;
    return ROT_OK;
}

static int run_unmark(const rot_cli_opts *opts, const rot_config *cfg) {
    const char *in_path = opts->positional;
    const char *out_path = opts->output;
    rot_picture *pic = NULL;
    rot_row_source in_src = {0};
    rot_status st = rot_picture_open(in_path, &pic, &in_src);
    if (st != ROT_OK) {
        fprintf(stderr, "rotulus: could not open %s (%s)\n", in_path, rot_status_name(st));
        return 2;
    }

    rot_mark_found *found = NULL;
    size_t found_count = 0U;
    st = rot_marks_find(&in_src, &found, &found_count);
    if (st != ROT_OK) {
        fprintf(stderr, "rotulus: failed scanning %s for break marks (%s)\n", in_path, rot_status_name(st));
        rot_picture_close(pic);
        return 2;
    }

    unmark_span *spans = NULL;
    size_t span_count = 0U;
    uint32_t out_height = 0U;
    st = build_kept_spans(in_src.height, found, found_count, &spans, &span_count, &out_height);
    rot_marks_free(found);
    if (st != ROT_OK || out_height == 0U) {
        fprintf(stderr,
                out_height == 0U ? "rotulus: nothing left in %s after removing %zu break %s\n"
                                 : "rotulus: out of memory preparing output for %s (%zu %s)\n",
                in_path, found_count, found_count == 1U ? "mark" : "marks");
        free(spans);
        rot_picture_close(pic);
        return 2;
    }

    unmark_ctx ctx = {.source = &in_src, .spans = spans, .span_count = span_count};
    rot_row_source out_src = {
        .width = in_src.width,
        .height = out_height,
        .has_unseen = in_src.has_unseen,
        .context = &ctx,
        .read = unmark_read,
    };

    rot_image_format req_fmt = cfg->format;
    if (opts->format_str != NULL) {
        (void)rot_cli_parse_format(opts->format_str, &req_fmt);
    }
    rot_image_format fmt = ROT_FMT_PNG;
    st = rot_cli_choose_format(req_fmt, out_path, &out_src, &fmt);
    if (st != ROT_OK) {
        fprintf(stderr, "rotulus: standard output only supports PNG format\n");
        free(spans);
        rot_picture_close(pic);
        return 2;
    }
    if (strcmp(out_path, "-") != 0 && !rot_cli_ensure_parent_dir(out_path)) {
        fprintf(stderr, "rotulus: could not create parent directory for %s\n", out_path);
        free(spans);
        rot_picture_close(pic);
        return 2;
    }

    st = rot_picture_write_cancel(out_path, fmt, &out_src, unmark_cancelled, NULL);
    free(spans);
    rot_picture_close(pic);
    if (st == ROT_ERR_CANCELLED || rot_sig_cancel_requested()) {
        return 130;
    }
    if (st != ROT_OK) {
        fprintf(stderr, "rotulus: failed to write %s (%s)\n", out_path, rot_status_name(st));
        return 2;
    }

    FILE *msg_fp = (strcmp(out_path, "-") == 0) ? stderr : stdout;
    fprintf(msg_fp, "removed %zu break %s\n", found_count, found_count == 1U ? "mark" : "marks");
    if (fflush(msg_fp) != 0 || ferror(msg_fp) != 0) {
        return 2;
    }
    return 0;
}

int rot_cmd_unmark(const rot_cli_opts *opts, const rot_config *cfg) {
    if (opts->positional == NULL || opts->output == NULL) {
        fprintf(stderr, "rotulus: usage: rotulus unmark IMAGE -o OUT\n");
        return 2;
    }
    if (paths_refer_to_same_file(opts->positional, opts->output)) {
        fprintf(stderr, "rotulus: refusing to overwrite input image %s\n", opts->positional);
        return 2;
    }
    rot_sig_install();
    int rc = run_unmark(opts, cfg);
    rot_sig_close();
    return rc;
}
