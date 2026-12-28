#define _GNU_SOURCE

#include "cli_output.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cli_signals.h"

enum {
    ROT_UNIQUE_NAME_MAX_TRIES = 10000,
    CONVERT_PIXELS = 16,
};

rot_status rot_cli_choose_format(rot_image_format requested, const char *out_path, const rot_row_source *source,
                                 rot_image_format *out) {
    if (out == NULL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (requested != ROT_FMT_AUTO && requested != ROT_FMT_PNG && requested != ROT_FMT_JXL) {
        return ROT_ERR_INVALID_ARG;
    }
    if (out_path != NULL && strcmp(out_path, "-") == 0 && requested == ROT_FMT_JXL) {
        return ROT_ERR_UNSUPPORTED;
    }
    *out = rot_picture_format(out_path, requested, source);
    return ROT_OK;
}

/* Finds where path leads. Folders that are missing will be created as they are written, so only the existing part can
 * hold links. The last name of a file is replaced and not followed. */
static bool locate(const char *path, bool is_dir, char out[PATH_MAX]) {
    char head[PATH_MAX];
    size_t cut = strlen(path);
    if (cut == 0U || cut >= sizeof head) {
        return false;
    }
    for (bool look = is_dir;; look = true) {
        memcpy(head, path, cut);
        head[cut] = '\0';
        if (look && realpath(cut > 0U ? head : ".", out) != NULL) {
            break;
        }
        if (cut == 0U || (look && errno != ENOENT && errno != ENOTDIR)) {
            return false;
        }
        while (cut > 0U && path[cut - 1U] == '/') {
            cut -= 1U;
        }
        while (cut > 0U && path[cut - 1U] != '/') {
            cut -= 1U;
        }
    }
    size_t len = strlen(out);
    for (const char *name = path + cut; *name != '\0';) {
        size_t n = strcspn(name, "/");
        if (n == 2U && memcmp(name, "..", 2U) == 0) {
            while (len > 1U && out[--len] != '/') {
            }
        } else if (n > 0U && !(n == 1U && *name == '.')) {
            if (len + n + 2U > PATH_MAX) {
                return false;
            }
            if (out[len - 1U] != '/') {
                out[len++] = '/';
            }
            memcpy(out + len, name, n);
            len += n;
        }
        name += n + (name[n] == '/');
    }
    out[len] = '\0';
    return true;
}

/* The rest of path after dir and a slash, or an empty string for dir itself. NULL if path is elsewhere. */
static const char *path_below(const char *path, const char *dir) {
    size_t n = dir[1] != '\0' ? strlen(dir) : 0U;
    if (strncmp(path, dir, n) != 0 || (path[n] != '\0' && path[n] != '/')) {
        return NULL;
    }
    return path + n + (path[n] == '/');
}

static bool strip_file_name(const char *name) {
    size_t n = strcspn(name, "/");
    if (n == strlen("strips.json") && memcmp(name, "strips.json", n) == 0) {
        return true;
    }
    if (strncmp(name, "strip-", 6U) != 0) {
        return false;
    }
    size_t digits = strspn(name + 6, "0123456789");
    return digits >= 4U && n == 6U + digits + 4U && memcmp(name + 6U + digits, ".png", 4U) == 0;
}

bool rot_cli_destinations_apart(const rot_cli_opts *opts) {
    const struct {
        const char *option;
        const char *path;
    } all[] = {
        {.option = "--output", .path = opts->output != NULL && strcmp(opts->output, "-") != 0 ? opts->output : NULL},
        {.option = "--result-json", .path = opts->result_json},
        {.option = "--ready-file", .path = opts->ready_file},
        {.option = "--strips-dir", .path = opts->strips_dir},
    };
    enum { COUNT = sizeof all / sizeof *all, STRIPS = COUNT - 1 };
    char where[COUNT][PATH_MAX];
    bool known[COUNT] = {false};
    for (size_t i = 0U; i < COUNT; ++i) {
        known[i] = all[i].path != NULL && locate(all[i].path, i == STRIPS, where[i]);
        for (size_t k = 0U; known[i] && k < i; ++k) {
            if (!known[k]) {
                continue;
            }
            const char *inside = path_below(where[k], where[i]);
            bool meet = path_below(where[i], where[k]) != NULL ||
                        (inside != NULL && (i != STRIPS || *inside == '\0' || strip_file_name(inside)));
            if (meet) {
                fprintf(stderr, "rotulus: %s %s and %s %s get in each other's way\n", all[k].option, all[k].path,
                        all[i].option, all[i].path);
                return false;
            }
        }
    }
    return true;
}

rot_status rot_cli_reserve_output_path(const char *dir, const char *kind, const char *ext, char *out_path,
                                       size_t out_cap) {
    if (kind == NULL || ext == NULL || out_path == NULL || out_cap == 0U) {
        return ROT_ERR_INVALID_ARG;
    }
    char resolved_dir[4096];
    if (dir != NULL && dir[0] != '\0') {
        int n = snprintf(resolved_dir, sizeof resolved_dir, "%s", dir);
        if (n <= 0 || (size_t)n >= sizeof resolved_dir) {
            return ROT_ERR_INVALID_ARG;
        }
    } else {
        const char *home = getenv("HOME");
        int n = snprintf(resolved_dir, sizeof resolved_dir, "%s/Pictures/Screenshots", home != NULL ? home : ".");
        if (n <= 0 || (size_t)n >= sizeof resolved_dir) {
            return ROT_ERR_INVALID_ARG;
        }
    }
    if (!rot_cli_mkdir_p(resolved_dir)) {
        return ROT_ERR_IO;
    }

    time_t now = time(NULL);
    struct tm tm_now = {0};
    localtime_r(&now, &tm_now);
    char stamp[32];
    if (strftime(stamp, sizeof stamp, "rotulus-%Y%m%d-%H%M%S", &tm_now) == 0U) {
        return ROT_ERR_IO;
    }

    for (unsigned idx = 1U; idx <= (unsigned)ROT_UNIQUE_NAME_MAX_TRIES; ++idx) {
        char candidate[4096];
        int n = 0;
        if (idx == 1U) {
            n = snprintf(candidate, sizeof candidate, "%s/%s-%s.%s", resolved_dir, stamp, kind, ext);
        } else {
            n = snprintf(candidate, sizeof candidate, "%s/%s-%s-%u.%s", resolved_dir, stamp, kind, idx, ext);
        }
        if (n <= 0 || (size_t)n >= sizeof candidate || (size_t)n >= out_cap) {
            return ROT_ERR_OVERFLOW;
        }
        int fd = open(candidate, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0) {
            close(fd);
            memcpy(out_path, candidate, (size_t)n + 1U);
            return ROT_OK;
        }
        if (errno != EEXIST) {
            return ROT_ERR_IO;
        }
    }
    return ROT_ERR_IO;
}

static void write_json_escaped(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const char *p = s; *p != '\0'; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            fputc('\\', fp);
            fputc((int)c, fp);
        } else if (c == '\b') {
            fputs("\\b", fp);
        } else if (c == '\f') {
            fputs("\\f", fp);
        } else if (c == '\n') {
            fputs("\\n", fp);
        } else if (c == '\r') {
            fputs("\\r", fp);
        } else if (c == '\t') {
            fputs("\\t", fp);
        } else if (c < 0x20U) {
            fprintf(fp, "\\u%04x", (unsigned)c);
        } else {
            fputc((int)c, fp);
        }
    }
    fputc('"', fp);
}

static void emit_parts_array(FILE *fp, const rot_cli_part *parts, size_t count) {
    fputc('[', fp);
    for (size_t i = 0U; i < count; ++i) {
        fprintf(fp, "%s{\"x\": %u, \"y\": %u, \"width\": %u, \"height\": %u, \"averaged\": %s}", i > 0U ? ", " : "",
                parts[i].x, parts[i].y, parts[i].width, parts[i].height, parts[i].averaged ? "true" : "false");
    }
    fputc(']', fp);
}

static void emit_gaps_array(FILE *fp, const rot_cli_gap *gaps, size_t count) {
    fputc('[', fp);
    for (size_t i = 0U; i < count; ++i) {
        fprintf(fp, "%s{\"after_y\": %u, \"reason\": ", i > 0U ? ", " : "", gaps[i].after_y);
        write_json_escaped(fp, gaps[i].reason);
        fprintf(fp, ", \"rejected_frames\": %u, \"mark_y\": %u, \"mark_height\": %u}", gaps[i].rejected_frames,
                gaps[i].mark_y, gaps[i].mark_height);
    }
    fputc(']', fp);
}

static void emit_strips_array(FILE *fp, const rot_strip *strips, const char *strips_dir, size_t count) {
    fputc('[', fp);
    for (size_t i = 0U; i < count; ++i) {
        char spath[4096];
        int n = snprintf(spath, sizeof spath, "%s/strip-%04u.png", strips_dir, strips[i].index);
        if (n <= 0 || (size_t)n >= sizeof spath) {
            spath[0] = '\0';
        }
        fprintf(fp, "%s{\"index\": %u, \"path\": ", i > 0U ? ", " : "", strips[i].index);
        write_json_escaped(fp, spath);
        fprintf(fp, ", \"y_start\": %u, \"y_end\": %u, \"height\": %u, \"cut_kind\": \"%s\"}", strips[i].y_start,
                strips[i].y_end, strips[i].y_end - strips[i].y_start, rot_cut_kind_name(strips[i].cut_kind));
    }
    fputc(']', fp);
}

static void emit_error_field(FILE *fp, rot_status st, const char *msg) {
    if (st == ROT_OK) {
        return;
    }
    fputs(",\n  \"error\": {\"code\": ", fp);
    write_json_escaped(fp, rot_status_name(st));
    fputs(", \"message\": ", fp);
    write_json_escaped(fp, msg != NULL ? msg : rot_status_name(st));
    fputc('}', fp);
}

void rot_cli_emit_json(FILE *fp, const rot_cli_result *res) {
    fputs("{\n  \"schema\": \"rotulus/capture-1\",\n  \"path\": ", fp);
    if (res->path != NULL && strcmp(res->path, "-") != 0) {
        write_json_escaped(fp, res->path);
    } else {
        fputs("null", fp);
    }
    fputs(",\n  \"format\": ", fp);
    write_json_escaped(fp, res->format_name);
    fputs(",\n  \"geometry\": ", fp);
    write_json_escaped(fp, res->geometry != NULL ? res->geometry : "");
    fprintf(fp, ",\n  \"height\": %u,\n  \"width\": %u,\n  \"unseen\": %s,\n  \"parts\": ", res->height, res->width,
            res->unseen ? "true" : "false");
    emit_parts_array(fp, res->parts, res->part_count);
    fputs(",\n  \"gaps\": ", fp);
    emit_gaps_array(fp, res->gaps, res->gap_count);
    fputs(",\n  \"strips\": ", fp);
    emit_strips_array(fp, res->strips, res->strips_dir, res->strip_count);
    if (res->capture != NULL) {
        const rot_cli_capture_stats *c = res->capture;
        fprintf(fp,
                ",\n  \"capture\": {\"attempted_frames\": %u, \"accepted_frames\": %u, "
                "\"duplicate_frames\": %u, \"rejected_frames\": %u, \"document_height\": %u, "
                "\"document_travel\": %u, \"sticky_top\": 0, \"sticky_bottom\": 0, "
                "\"frames\": %u, \"same\": %u, \"exact\": %u, \"approximate\": %u, "
                "\"lost\": %u, \"fixed_cells\": %u, \"memory_bytes\": %zu, "
                "\"spilled_bytes\": %" PRIu64 "}",
                c->attempted_frames, c->accepted_frames, c->duplicate_frames, c->rejected_frames, c->document_height,
                c->document_travel, c->frames, c->same, c->exact, c->approximate, c->lost, c->fixed_cells,
                c->memory_bytes, c->spilled_bytes);
    }
    emit_error_field(fp, res->error_status, res->error_message);
    fputs("\n}\n", fp);
}

void rot_cli_emit_strips_json(FILE *fp, const rot_cli_result *res) {
    fprintf(fp, "{\n  \"schema\": \"rotulus/strips-1\",\n  \"width\": %u,\n  \"height\": %u,\n  \"unseen\": %s,\n",
            res->width, res->height, res->unseen ? "true" : "false");
    fputs("  \"parts\": ", fp);
    emit_parts_array(fp, res->parts, res->part_count);
    fputs(",\n  \"gaps\": ", fp);
    emit_gaps_array(fp, res->gaps, res->gap_count);
    fputs(",\n  \"strips\": ", fp);
    emit_strips_array(fp, res->strips, res->strips_dir, res->strip_count);
    emit_error_field(fp, res->error_status, res->error_message);
    fputs("\n}\n", fp);
}

typedef uint32_t pixel_block __attribute__((vector_size(CONVERT_PIXELS * 4)));

static void convert_pixels(const uint8_t *src, uint8_t *dst, size_t bytes, bool bgr) {
    pixel_block px = {0};
    memcpy(&px, src, bytes);
    if (bgr) {
        pixel_block red_blue = px & 0x00FF00FFU;
        px = (px & 0x0000FF00U) | (red_blue >> 16U) | (red_blue << 16U);
    }
    px |= 0xFF000000U;
    memcpy(dst, &px, bytes);
}

static rot_status frame_source_read(void *ctx, uint32_t y, uint32_t rows, uint8_t *rgba, size_t stride) {
    const rot_frame *frame = ctx;
    if (frame == NULL || frame->pixels == NULL || rgba == NULL || y > frame->height || rows > frame->height - y) {
        return ROT_ERR_INVALID_ARG;
    }
    for (uint32_t r = 0U; r < rows; ++r) {
        const uint8_t *src = frame->pixels + (size_t)(y + r) * frame->stride;
        uint8_t *dst = rgba + (size_t)r * stride;
        size_t len = (size_t)frame->width * 4U;
        for (; len >= sizeof(pixel_block); len -= sizeof(pixel_block)) {
            convert_pixels(src, dst, sizeof(pixel_block), frame->bgr);
            src += sizeof(pixel_block);
            dst += sizeof(pixel_block);
        }
        convert_pixels(src, dst, len, frame->bgr);
    }
    return ROT_OK;
}

rot_row_source rot_cli_frame_row_source(const rot_frame *frame) {
    /* rot_row_source.context is non-const void *, read callback never mutates frame. */
    union {
        const rot_frame *cptr;
        void *vptr;
    } alias = {.cptr = frame};
    return (rot_row_source){
        .width = frame != NULL ? frame->width : 0U,
        .height = frame != NULL ? frame->height : 0U,
        .has_unseen = false,
        .context = alias.vptr,
        .read = frame_source_read,
    };
}

static bool picture_write_cancelled(void *ctx) {
    (void)ctx;
    return rot_sig_cancel_requested();
}

static void cleanup_partial(const char *out_path, bool unlink_out, const char *strips_dir, size_t strip_count,
                            const char *res_json, bool unlink_res_json) {
    if (unlink_out && out_path != NULL && strcmp(out_path, "-") != 0) {
        (void)unlink(out_path);
    }
    if (strips_dir != NULL) {
        char spath[4096];
        int n = snprintf(spath, sizeof spath, "%s/strips.json", strips_dir);
        if (n > 0 && (size_t)n < sizeof spath) {
            (void)unlink(spath);
        }
        for (size_t i = 1U; i <= strip_count; ++i) {
            n = snprintf(spath, sizeof spath, "%s/strip-%04zu.png", strips_dir, i);
            if (n > 0 && (size_t)n < sizeof spath) {
                (void)unlink(spath);
            }
        }
    }
    if (unlink_res_json && res_json != NULL) {
        (void)unlink(res_json);
    }
}

static bool write_json_file_atomic(const char *path, void (*emit)(FILE *, const rot_cli_result *),
                                   const rot_cli_result *res) {
    if (!rot_cli_ensure_parent_dir(path)) {
        return false;
    }
    char tmp[4096];
    int n = snprintf(tmp, sizeof tmp, "%s.%ld.tmp", path, (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof tmp) {
        return false;
    }
    (void)unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) {
        return false;
    }
    FILE *fp = fdopen(fd, "w");
    if (fp == NULL) {
        close(fd);
        (void)unlink(tmp);
        return false;
    }
    emit(fp, res);
    bool err = ferror(fp) != 0;
    if (fclose(fp) != 0 || err) {
        (void)unlink(tmp);
        return false;
    }
    if (rot_sig_cancel_requested()) {
        (void)unlink(tmp);
        return false;
    }
    if (rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return false;
    }
    return true;
}

static rot_status write_strips_stage(const rot_cli_opts *opts, const rot_row_source *source, rot_cli_result *res,
                                     rot_strip **out_strips, size_t *out_count) {
    rot_row_range *keep = NULL;
    size_t keep_count = res->part_count;
    if (keep_count > 0U) {
        keep = calloc(keep_count, sizeof *keep);
        if (keep == NULL) {
            return ROT_ERR_NO_MEMORY;
        }
        for (size_t i = 0U; i < keep_count; ++i) {
            keep[i] = (rot_row_range){
                .y0 = res->parts[i].y,
                .y1 = res->parts[i].y + res->parts[i].height,
            };
        }
    }
    rot_strip_config scfg = {
        .directory = opts->strips_dir,
        .max_height = opts->strip_max_height,
        .keep = keep,
        .keep_count = keep_count,
        .cancelled = rot_sig_cancel_requested,
    };
    rot_status st = rot_strips_write(source, &scfg, out_strips, out_count);
    free(keep);
    if (st != ROT_OK) {
        return st;
    }
    res->strips = *out_strips;
    res->strips_dir = opts->strips_dir;
    res->strip_count = *out_count;

    char manifest[4096];
    int n = snprintf(manifest, sizeof manifest, "%s/strips.json", opts->strips_dir);
    if (n <= 0 || (size_t)n >= sizeof manifest || !write_json_file_atomic(manifest, rot_cli_emit_strips_json, res)) {
        return rot_sig_cancel_requested() ? ROT_ERR_CANCELLED : ROT_ERR_IO;
    }
    return ROT_OK;
}

static bool emit_commit_stdout(const rot_cli_opts *opts, const rot_cli_result *res, const char *out_path) {
    if (opts->print_json) {
        rot_cli_emit_json(stdout, res);
    } else if (strcmp(out_path, "-") != 0) {
        if (puts(out_path) == EOF) {
            return false;
        }
    }
    return fflush(stdout) == 0 && ferror(stdout) == 0;
}

/* The first error explains the result; a later one never hides it. */
static void note_side_error(rot_cli_result *res, rot_status st, const char *message) {
    if (res->error_status == ROT_OK) {
        res->error_status = st;
        res->error_message = message;
    }
}

static rot_status commit_picture(const rot_cli_opts *opts, const rot_config *cfg, const rot_row_source *source,
                                 rot_cli_result *res, rot_image_format fmt, rot_item *item) {
    bool temporary = res->path == NULL;
    rot_status st = ROT_OK;
    if (!temporary) {
        st = rot_picture_write_cancel(res->path, fmt, source, picture_write_cancelled, NULL);
    }
    rot_store store = {0};
    bool publish = temporary || (opts->replaces && res->error_status == ROT_OK);
    if (publish && st == ROT_OK && !rot_sig_cancel_requested()) {
        rot_origin origin = *res->origin;
        if (res->error_status != ROT_OK) {
            origin.replaces[0] = 0;
        }
        if (!rot_store_begin(cfg, source, &origin, true, &store, item)) {
            if (temporary && rot_store_fallback(source, &origin, true, item)) {
                res->path = item->path;
            } else if (temporary) {
                return rot_sig_cancel_requested() ? ROT_ERR_CANCELLED : ROT_ERR_IO;
            } else {
                fprintf(stderr, "rotulus: cannot publish recent scroll, permanent picture retained\n");
            }
            note_side_error(res, ROT_ERR_IO, "recent store unavailable, permanent picture retained");
        } else if (temporary) {
            res->path = item->path;
        }
    }
    if (st == ROT_OK && opts->result_json && !rot_sig_cancel_requested() &&
        !write_json_file_atomic(opts->result_json, rot_cli_emit_json, res)) {
        if (!rot_sig_cancel_requested()) {
            fprintf(stderr, "rotulus: failed to write result JSON %s; the picture is saved\n", opts->result_json);
            note_side_error(res, ROT_ERR_IO, "failed to write result JSON");
        }
    }
    bool cancelled = st == ROT_ERR_CANCELLED || rot_sig_cancel_requested();
    if (item->record) {
        if (res->error_status != ROT_OK && json_object_del(item->record, "replaces") == 0) {
            rot_store_update(
                &store, item, "error",
                json_pack("{s:s,s:s}", "code", rot_status_name(res->error_status), "message", res->error_message));
        }
        if (!rot_store_finish(&store, cfg, item, st == ROT_OK && !cancelled)) {
            st = ROT_ERR_IO;
        }
        json_decref(item->record);
    }
    return cancelled ? ROT_ERR_CANCELLED : st;
}

int rot_cli_commit_capture(const rot_cli_opts *opts, const rot_config *cfg, const rot_row_source *source,
                           rot_cli_result *res, rot_image_format requested_fmt, const char *default_kind) {
    if (rot_sig_cancel_requested()) {
        return 130;
    }
    bool temporary = res->origin && !opts->output && !cfg->output_dir[0];
    if (temporary) {
        requested_fmt = ROT_FMT_PNG;
    }
    rot_image_format fmt = ROT_FMT_PNG;
    rot_status st = rot_cli_choose_format(requested_fmt, opts->output, source, &fmt);
    if (st != ROT_OK) {
        fprintf(stderr, "rotulus: standard output only supports PNG format\n");
        return 2;
    }
    const char *fmt_name = (fmt == ROT_FMT_JXL) ? "jxl" : "png";
    char auto_path[4096];
    const char *out_path = opts->output;
    bool reserved = false;
    if (!temporary && out_path == NULL) {
        st = rot_cli_reserve_output_path(cfg->output_dir, default_kind, fmt_name, auto_path, sizeof auto_path);
        if (st != ROT_OK) {
            fprintf(stderr, "rotulus: failed to create output path (%s)\n", rot_status_name(st));
            return 2;
        }
        out_path = auto_path;
        reserved = true;
    }

    res->path = out_path;
    res->format_name = fmt_name;
    res->width = source->width;
    res->height = source->height;
    res->unseen = source->has_unseen;

    rot_strip *strips = NULL;
    size_t strip_count = 0U;
    if (opts->strips_dir != NULL) {
        st = write_strips_stage(opts, source, res, &strips, &strip_count);
        if (st == ROT_ERR_CANCELLED || rot_sig_cancel_requested()) {
            cleanup_partial(out_path, reserved, opts->strips_dir, strip_count, NULL, false);
            rot_strips_free(strips);
            return 130;
        }
        if (st != ROT_OK) {
            fprintf(stderr, "rotulus: failed writing strips (%s); saving the picture\n", rot_status_name(st));
            cleanup_partial(NULL, false, opts->strips_dir, strip_count, NULL, false);
            rot_strips_free(strips);
            strips = NULL;
            strip_count = 0U;
            res->strips = NULL;
            res->strips_dir = NULL;
            res->strip_count = 0U;
            note_side_error(res, st, "failed writing strips");
        }
    }

    if (!temporary && strcmp(out_path, "-") != 0 && !reserved && !rot_cli_ensure_parent_dir(out_path)) {
        cleanup_partial(out_path, reserved, opts->strips_dir, strip_count, NULL, false);
        fprintf(stderr, "rotulus: could not create parent directory for %s\n", out_path);
        rot_strips_free(strips);
        return 2;
    }
    rot_item item = {0};
    st = commit_picture(opts, cfg, source, res, fmt, &item);
    out_path = res->path;
    bool cancelled = st == ROT_ERR_CANCELLED;
    if (cancelled || st != ROT_OK) {
        cleanup_partial(out_path, reserved, opts->strips_dir, strip_count, NULL, false);
        rot_strips_free(strips);
        if (cancelled) {
            return 130;
        }
        fprintf(stderr, "rotulus: failed to write output image (%s)\n", rot_status_name(st));
        return 2;
    }
    bool stdout_ok = emit_commit_stdout(opts, res, out_path);
    rot_strips_free(strips);
    if (!stdout_ok) {
        return 2; /* main says why */
    }
    return (res->error_status != ROT_OK) ? 4 : 0;
}
