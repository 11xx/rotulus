#define _GNU_SOURCE
#include "cli_text.h"

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/sha.h>
#include <png.h>
#include <rotulus/writer.h>

#include "cli_opts.h"
#include "cli_signals.h"
#include "clipboard.h"
#include "text_provider.h"

typedef struct picture {
    char path[PATH_MAX];
    char digest[65];
    char png[PATH_MAX]; /* What the reader opens: PATH itself, or a PNG made from it for as long as the command runs. */
    char png_digest[65];
    char cache[PATH_MAX];
    struct stat file;
    uint32_t width, height;
} picture;

/* Providers open the file by name, so protect it from pruning while they read. */
static bool recent_path(const rot_config *cfg, const char *id, char path[PATH_MAX]) {
    rot_store store = {0};
    if (!rot_store_open(&store, cfg)) {
        return false;
    }
    rot_item *item = rot_store_find(&store, id);
    bool found = item && rot_store_update(&store, item, "keep_until", json_integer(store.now + ROT_KEEP_MS));
    if (found) {
        memcpy(path, item->path, strlen(item->path) + 1);
    }
    rot_store_close(&store);
    return found;
}

static bool cancelled(void *user) {
    (void)user;
    return rot_sig_cancel_requested();
}

/* Readers take PNG only. The copy lies where nobody else can read it, and is gone after the command. */
static bool make_png(picture *pic) {
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    char cache[PATH_MAX];
    if (!runtime || access(runtime, W_OK)) {
        if (!rot_cli_resolve_cache_dir(cache, sizeof cache) || !rot_cli_mkdir_p(cache)) {
            return false;
        }
        runtime = cache;
    }
    char folder[PATH_MAX];
    int n = snprintf(folder, sizeof folder, "%s/rotulus-text-XXXXXX", runtime);
    if (n <= 0 || (size_t)n + sizeof "/page.png" > sizeof folder || !mkdtemp(folder)) {
        return false;
    }
    snprintf(pic->png, sizeof pic->png, "%.*s/page.png", n, folder);
    rot_picture *file;
    rot_row_source rows;
    int64_t bytes;
    bool ok = rot_picture_open(pic->path, &file, &rows) == ROT_OK;
    if (ok) {
        pic->width = rows.width;
        pic->height = rows.height;
        ok = rot_picture_write_cancel(pic->png, ROT_FMT_PNG, &rows, cancelled, NULL) == ROT_OK &&
             rot_digest_file(pic->png, pic->png_digest, &bytes);
        rot_picture_close(file);
    }
    return ok;
}

static void drop_png(picture *pic) {
    if (*pic->png && strcmp(pic->png, pic->path)) {
        unlink(pic->png);
        *strrchr(pic->png, '/') = 0;
        rmdir(pic->png);
    }
}

static bool open_picture(const rot_config *cfg, const rot_item *snip, const char *arg, picture *pic) {
    const char *name = arg ? arg : "last";
    bool recent = !strcmp(name, "last") || (strlen(name) == ROT_ID_LEN && strspn(name, "0123456789") == ROT_ID_LEN);
    if (snip) {
        recent = *snip->id != 0;
        name = snip->id;
    }
    if (recent) {
        if (!recent_path(cfg, name, pic->path)) {
            return false;
        }
        memcpy(pic->cache, pic->path, strlen(pic->path) + 1);
        *strrchr(pic->cache, '/') = 0;
    } else if (!realpath(snip ? snip->path : name, pic->path)) {
        return false;
    }

    int64_t bytes;
    if (stat(pic->path, &pic->file) || !S_ISREG(pic->file.st_mode) ||
        !rot_digest_file(pic->path, pic->digest, &bytes)) {
        return false;
    }
    unsigned char head[24];
    int fd = open(pic->path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, head, sizeof head);
    if (fd >= 0) {
        close(fd);
    }
    if (n == sizeof head && !memcmp(head, "\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16)) {
        pic->width = png_get_uint_32(head + 16);
        pic->height = png_get_uint_32(head + 20);
        memcpy(pic->png, pic->path, sizeof pic->png);
        memcpy(pic->png_digest, pic->digest, sizeof pic->png_digest);
        return pic->width && pic->height;
    }
    return make_png(pic);
}

static bool cache_path(const picture *pic, const char *id, const char *variant, json_t *langs, char path[PATH_MAX]) {
    json_t *key = json_pack("[ssO]", id, variant, langs);
    char *data = json_dumps(key, JSON_COMPACT);
    json_decref(key);
    unsigned char hash[SHA256_DIGEST_LENGTH];
    bool ok = data && SHA256((const unsigned char *)data, strlen(data), hash);
    free(data);
    if (!ok) {
        return false;
    }
    char hex[SHA256_DIGEST_LENGTH * 2 + 1];
    for (size_t i = 0; i < sizeof hash; i++) {
        if (snprintf(hex + 2 * i, 3, "%02x", (unsigned)hash[i]) != 2) {
            return false;
        }
    }
    int n = snprintf(path, PATH_MAX, "%s/text-%s-%s.json", pic->cache, pic->digest, hex);
    return n > 0 && n < PATH_MAX;
}

static bool same_size(const picture *pic, json_t *result) {
    json_t *image = json_object_get(result, "image");
    return json_integer_value(json_object_get(image, "width")) == pic->width &&
           json_integer_value(json_object_get(image, "height")) == pic->height;
}

/* Providers open the picture by its name, so another program can put a new one in its place meanwhile. */
static bool untouched(const picture *pic) {
    struct stat now;
    const struct stat *was = &pic->file;
    return !stat(pic->path, &now) && now.st_dev == was->st_dev && now.st_ino == was->st_ino &&
           now.st_size == was->st_size && now.st_mtim.tv_sec == was->st_mtim.tv_sec &&
           now.st_mtim.tv_nsec == was->st_mtim.tv_nsec;
}

static json_t *cached(const char *path, const picture *pic, json_t *params, const char *id) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        return NULL;
    }
    struct stat st;
    json_t *result = NULL;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size <= 8 * 1024 * 1024) {
        result = json_loadfd(fd, JSON_REJECT_DUPLICATES, NULL);
    }
    close(fd);
    if (result && (!provider_valid_text(result, params, id) || !same_size(pic, result))) {
        json_decref(result);
        return NULL;
    }
    return result;
}

static bool save_result(const char *path, json_t *result) {
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    if (n <= 0 || (size_t)n >= sizeof tmp) {
        return false;
    }
    int fd = mkostemp(tmp, O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    bool ok = json_dumpfd(result, fd, JSON_COMPACT) == 0;
    if (close(fd) || !ok || rename(tmp, path)) {
        unlink(tmp);
        return false;
    }
    return true;
}

static json_t *parameters(const char *variant, const char *path, const char *digest, json_t *languages) {
    return json_pack("{s:s,s:{s:s,s:s,s:s},s:O,s:[]}", "variant", variant, "input", "path", path, "media_type",
                     "image/png", "sha256", digest, "languages", languages, "require");
}

/* Reads with one reader, or finds that it has read this picture before. */
static json_t *recognize(const picture *pic, const struct rot_text_candidate *item, rot_text_problem *problem) {
    provider_choice choice = item->choice;
    problem->reason = NULL;
    problem->choice = choice;
    const char *id = json_string_value(json_object_get(choice.manifest, "id"));
    const char *variant = json_string_value(json_object_get(choice.offer, "variant"));
    char path[PATH_MAX];
    bool cache = *pic->cache && cache_path(pic, id, variant, item->languages, path);
    json_t *params = parameters(variant, pic->path, pic->digest, item->languages);
    json_t *result = cache ? cached(path, pic, params, id) : NULL;
    json_decref(params);
    bool kept = result != NULL;
    /* Local readers check themselves before reading, so asking first would only start them twice. */
    if (!kept && !rot_text_local(choice) && !rot_text_ready(item)) {
        rot_text_fail(problem, "not-ready", "text provider not ready, run rotulus text --enable --provider %s/%s", id,
                      variant);
    } else if (!kept) {
        params = parameters(variant, pic->png, pic->png_digest, item->languages);
        result = rot_text_read(choice, params, (int64_t)pic->width * pic->height, problem);
        json_decref(params);
    }
    if (!result) {
        return NULL;
    }
    bool changed = !untouched(pic);
    if (changed || !same_size(pic, result)) {
        rot_text_fail(problem, "failed",
                      changed ? "the picture changed while its text was read"
                              : "provider returned incorrect image dimensions");
        json_decref(result);
        return NULL;
    }
    json_object_set_new(json_object_get(result, "image"), "sha256", json_string(pic->digest));
    if (!kept && *pic->cache && (!cache || !save_result(path, result))) {
        fprintf(stderr, "rotulus: could not cache recognized text\n");
    }
    return result;
}

static bool only_needs_download(const rot_text_problem *problem) {
    return !strcmp(problem->reason, "not-ready") && json_object_get(problem->choice.offer, "download_bytes");
}

/* The first reader that is ready. One that would come before it but still needs its download is suggested. */
static json_t *recognize_any(const rot_config *cfg, const picture *pic, const rot_text_plan *plan,
                             rot_text_problem *problem) {
    rot_text_problem first = {0};
    for (size_t i = 0; i < plan->count && !rot_sig_cancel_requested(); i++) {
        json_t *result = recognize(pic, &plan->items[i], problem);
        if (result) {
            json_t *missing = rot_text_missing(plan->items[i].choice, plan->wanted), *lang;
            size_t k;
            json_array_foreach(missing, k, lang) {
                fprintf(stderr, "rotulus: %s/%s leaves out %s\n",
                        json_string_value(json_object_get(plan->items[i].choice.manifest, "id")),
                        json_string_value(json_object_get(plan->items[i].choice.offer, "variant")),
                        json_string_value(lang));
            }
            json_decref(missing);
            if (first.reason) {
                json_t *better = rot_text_record(first.choice);
                json_object_set_new(result, "suggested", better);
                if (cfg->text_ask_download) {
                    char amount[64] = "", name[64];
                    rot_text_download(json_object_get(better, "download_bytes"), NULL, amount, sizeof amount);
                    rot_text_name(first.choice, name, sizeof name);
                    fprintf(stderr, "rotulus: %s would come first, rotulus text --enable %s/%s downloads it (%s)\n",
                            name, json_string_value(json_object_get(better, "provider")),
                            json_string_value(json_object_get(better, "variant")), amount);
                }
            }
            return result;
        }
        if (!problem->reason ||
            (strcmp(problem->reason, "not-ready") && strcmp(problem->reason, "unsupported-language"))) {
            return NULL;
        }
        if (!first.reason && only_needs_download(problem)) {
            first = *problem;
        }
    }
    if (first.reason) {
        *problem = first;
    }
    return NULL;
}

static bool output(const rot_cli_opts *opts, json_t *result) {
    size_t i;
    json_t *warning;
    json_array_foreach(json_object_get(result, "warnings"), i, warning) {
        fprintf(stderr, "rotulus: warning: %s\n", json_string_value(warning));
    }
    const char *text = json_string_value(json_object_get(result, "text"));
    if (opts->print_json) {
        if (json_dumpf(result, stdout, JSON_COMPACT)) {
            return false;
        }
        putchar('\n');
    } else {
        puts(text);
    }
    return !opts->copy_text || rot_clipboard_text(text);
}

static void no_reader(const rot_text_plan *plan, rot_text_problem *problem) {
    char tags[256] = "";
    size_t i, used = 0;
    json_t *lang;
    json_array_foreach(plan->wanted, i, lang) {
        int n = snprintf(tags + used, sizeof tags - used, "%s%s", i ? ", " : " for ", json_string_value(lang));
        used += n > 0 && (size_t)n < sizeof tags - used ? (size_t)n : 0;
    }
    rot_text_fail(problem, plan->any ? "unsupported-language" : "no-reader",
                  "no matching text provider%s (see rotulus text --providers)", plan->any ? tags : "");
}

static int enable(const rot_cli_opts *opts, const rot_config *cfg, const rot_text_plan *plan, const char *pin,
                  rot_text_problem *problem) {
    if (!plan->count) {
        no_reader(plan, problem);
        return 2;
    }
    provider_choice choice = plan->items[0].choice;
    if (opts->positional && strcmp(cfg->text_provider, pin) && !rot_text_local(choice)) {
        fprintf(stderr, "rotulus: network provider requires --provider %s\n", pin);
        return 2;
    }
    return rot_text_enable(choice, NULL, NULL) ? 0 : 2;
}

static int read_text(const rot_cli_opts *opts, const rot_config *cfg, const rot_item *snip, const rot_text_plan *plan,
                     rot_text_problem *problem) {
    picture pic = {0};
    json_t *result = NULL;
    if (!open_picture(cfg, snip, opts->positional, &pic)) {
        rot_text_fail(problem, "bad-input", "cannot read the picture");
    } else if (!plan->count) {
        no_reader(plan, problem);
    } else {
        result = recognize_any(cfg, &pic, plan, problem);
    }
    drop_png(&pic);
    int rc = !result || rot_sig_cancel_requested() || output(opts, result) ? 0 : ROT_TEXT_BROKEN;
    json_decref(result);
    return rc;
}

int rot_cmd_text(const rot_cli_opts *opts, const rot_config *cfg, const rot_item *snip) {
    bool explicit_enable = opts->enable && (opts->positional || opts->provider);
    const char *pin = opts->enable && opts->positional ? opts->positional
                      : opts->provider                 ? opts->provider
                                                       : cfg->text_provider;
    const char *tags = opts->languages ? opts->languages : explicit_enable ? "" : cfg->text_languages;
    json_t *refused = json_object();
    rot_text_plan plan;
    rot_text_problem problem = {0};
    int rc = 0;
    rot_sig_install();
    if (!rot_text_plan_make(&plan, refused, tags, pin)) {
        rot_text_fail(&problem, "bad-input", "cannot read language list");
    } else if (opts->providers) {
        rc = rot_text_list(&plan, refused, pin, opts->print_json) ? 0 : 2;
    } else if (opts->enable) {
        rc = enable(opts, cfg, &plan, pin, &problem);
    } else {
        rc = read_text(opts, cfg, snip, &plan, &problem);
    }
    bool stopped = rot_sig_cancel_requested();
    rot_sig_close();
    if (stopped) {
        rc = 130;
    } else if (problem.reason) {
        int code = rot_text_report(&problem, &plan, opts->print_json);
        rc = rc ? rc : code;
    } else if (!rc && (fflush(stdout) || ferror(stdout))) {
        rc = 2;
    }
    rot_text_plan_free(&plan);
    json_decref(refused);
    return rc;
}
