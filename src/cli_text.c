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
#include "cli_signals.h"
#include "clipboard.h"
#include "text_provider.h"

typedef struct picture {
    char path[PATH_MAX];
    char digest[65];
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

    if (stat(pic->path, &pic->file) || !S_ISREG(pic->file.st_mode)) {
        return false;
    }
    png_image png = {.version = PNG_IMAGE_VERSION};
    bool ok = png_image_begin_read_from_file(&png, pic->path) != 0;
    pic->width = png.width;
    pic->height = png.height;
    png_image_free(&png);
    int64_t bytes;
    return ok && rot_digest_file(pic->path, pic->digest, &bytes);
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

static json_t *recognize(const picture *pic, provider_choice choice, json_t *languages, json_t *catalog,
                         const char *pin) {
    const char *id = json_string_value(json_object_get(choice.manifest, "id"));
    const char *variant = json_string_value(json_object_get(choice.offer, "variant"));
    json_t *params = json_pack("{s:s,s:{s:s,s:s,s:s},s:O,s:[]}", "variant", variant, "input", "path", pic->path,
                               "media_type", "image/png", "sha256", pic->digest, "languages", languages, "require");
    char path[PATH_MAX];
    bool cache = *pic->cache && cache_path(pic, id, variant, languages, path);
    json_t *result = cache ? cached(path, pic, params, id) : NULL;
    bool kept = result != NULL;
    /* Local providers check themselves before reading, so asking first would only start them twice. */
    bool unready = catalog && !rot_text_local(choice);
    if (!result && !unready) {
        result = rot_text_read(choice, params, catalog ? &unready : NULL);
    }
    if (!result && unready) {
        provider_choice selected = choice;
        if (!rot_text_ready(catalog, pin, languages, &selected)) {
            rot_text_enable_hint(choice);
            json_decref(params);
            return NULL;
        }
        if (selected.offer != choice.offer) {
            json_decref(params);
            return recognize(pic, selected, languages, NULL, pin);
        }
        result = rot_text_read(choice, params, NULL);
    }
    if (result && !kept) {
        bool changed = !untouched(pic);
        if (changed || !same_size(pic, result)) {
            fprintf(stderr, changed ? "rotulus: the picture changed while its text was read\n"
                                    : "rotulus: provider returned incorrect image dimensions\n");
            json_decref(result);
            result = NULL;
        }
        if (result && *pic->cache && (!cache || !save_result(path, result))) {
            fprintf(stderr, "rotulus: could not cache recognized text\n");
        }
    }
    json_decref(params);
    return result;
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

static bool run(const rot_cli_opts *opts, const rot_config *cfg, const rot_item *snip, json_t *catalog, json_t *refused,
                json_t *languages, const char *pin) {
    if (opts->providers) {
        return rot_text_list(catalog, refused, pin, opts->print_json);
    }
    provider_choice choice;
    if (!rot_text_choose(catalog, pin, languages, &choice)) {
        return false;
    }
    if (opts->enable) {
        if (opts->positional && strcmp(cfg->text_provider, pin) &&
            strcmp(json_string_value(json_object_get(choice.offer, "network")), "none")) {
            fprintf(stderr, "rotulus: network provider requires --provider %s\n", pin);
            return false;
        }
        if (!*pin && json_array_size(languages)) {
            rot_text_ready(catalog, pin, languages, &choice);
        }
        return rot_text_enable(choice, NULL, NULL);
    }
    picture pic = {0};
    json_t *result = NULL;
    if (open_picture(cfg, snip, opts->positional, &pic)) {
        result = recognize(&pic, choice, languages, catalog, pin);
    } else {
        fprintf(stderr, "rotulus: cannot read PNG input\n");
    }
    bool ok = result && !rot_sig_cancel_requested() && output(opts, result);
    json_decref(result);
    return ok;
}

int rot_cmd_text(const rot_cli_opts *opts, const rot_config *cfg, const rot_item *snip) {
    bool explicit_enable = opts->enable && (opts->positional || opts->provider);
    const char *pin = opts->enable && opts->positional ? opts->positional
                      : opts->provider                 ? opts->provider
                                                       : cfg->text_provider;
    const char *tags = opts->languages ? opts->languages : explicit_enable ? "" : cfg->text_languages;
    json_t *languages = provider_languages(tags);
    if (!languages) {
        fprintf(stderr, "rotulus: cannot read language list\n");
        return 2;
    }
    rot_sig_install();
    json_t *refused = json_object();
    json_t *catalog = provider_discover(refused);
    bool ok = run(opts, cfg, snip, catalog, refused, languages, pin);
    json_decref(catalog);
    json_decref(refused);
    json_decref(languages);
    bool cancelled = rot_sig_cancel_requested();
    rot_sig_close();
    if (cancelled) {
        return 130;
    }
    return ok && !fflush(stdout) && !ferror(stdout) ? 0 : 2;
}
