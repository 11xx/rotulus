#define _GNU_SOURCE
#include "wire.h"

#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <openssl/evp.h>

static bool private_group(gid_t gid) {
    if (gid != getgid()) {
        return false;
    }
    struct group *group = getgrgid(gid);
    struct passwd *user = getpwuid(getuid());
    if (!group || !user || user->pw_gid != gid) {
        return false;
    }
    for (char **member = group->gr_mem; *member; member++) {
        if (strcmp(*member, user->pw_name)) {
            return false;
        }
    }
    /* Primary members need not appear in gr_mem. */
    setpwent();
    errno = 0;
    while ((user = getpwent())) {
        if (user->pw_gid == gid && user->pw_uid != getuid()) {
            break;
        }
        errno = 0;
    }
    bool alone = !user && !errno;
    endpwent();
    return alone;
}

bool wire_writable_by_others(const struct stat *st) {
    return (st->st_mode & 002) || ((st->st_mode & 020) && !private_group(st->st_gid));
}

const char *wire_string(const json_t *obj, const char *key) {
    const char *s = json_string_value(json_object_get(obj, key));
    return s ? s : "";
}

bool wire_list(json_t *items) {
    if (!json_is_array(items)) {
        return false;
    }
    size_t i;
    json_t *v;
    json_array_foreach(items, i, v) {
        if (!json_is_string(v) || !json_string_length(v)) {
            return false;
        }
    }
    return true;
}

static bool language(const char *tag) {
    const char *letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    const char *chars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    size_t n = strspn(tag, letters);
    if (n < 2 || n > 8) {
        return false;
    }
    tag += n;
    while (*tag) {
        if (*tag++ != '-') {
            return false;
        }
        n = strspn(tag, chars);
        if (n == 0 || n > 8) {
            return false;
        }
        tag += n;
    }
    return true;
}

bool wire_languages(json_t *items) {
    size_t i;
    json_t *v;
    if (!wire_list(items)) {
        return false;
    }
    json_array_foreach(items, i, v) {
        if (!language(json_string_value(v))) {
            return false;
        }
    }
    return true;
}

static bool subset(json_t *need, json_t *have, bool folded) {
    if (!wire_list(need) || !wire_list(have)) {
        return false;
    }
    size_t i, j;
    json_t *n, *h;
    json_array_foreach(need, i, n) {
        bool found = false;
        json_array_foreach(have, j, h) {
            if (folded ? !strcasecmp(json_string_value(n), json_string_value(h)) : json_equal(n, h)) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

bool wire_subset(json_t *need, json_t *have) {
    return subset(need, have, false);
}

bool wire_coverage(json_t *need, json_t *have) {
    return subset(need, have, true);
}

bool wire_digest(const char *digest) {
    return strlen(digest) == 64 && strspn(digest, "0123456789abcdef") == 64;
}

bool wire_hash(const char *path, char digest[65]) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    unsigned char buf[65536], hash[32];
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    bool ok = ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL);
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof buf, f))) {
        ok = EVP_DigestUpdate(ctx, buf, n);
    }
    ok = ok && !ferror(f) && EVP_DigestFinal_ex(ctx, hash, NULL);
    EVP_MD_CTX_free(ctx);
    fclose(f);
    if (ok) {
        const char *hex = "0123456789abcdef";
        for (size_t i = 0; i < 32; i++) {
            digest[2 * i] = hex[hash[i] >> 4];
            digest[2 * i + 1] = hex[hash[i] & 15];
        }
        digest[64] = 0;
    }
    return ok;
}

static bool polygon(json_t *poly, json_t *image) {
    if (json_array_size(poly) < 3) {
        return false;
    }
    size_t i;
    json_t *point;
    json_array_foreach(poly, i, point) {
        if (json_array_size(point) != 2) {
            return false;
        }
        for (size_t j = 0; j < 2; j++) {
            json_t *v = json_array_get(point, j);
            if (!json_is_number(v) || json_number_value(v) < 0 ||
                json_number_value(v) > json_number_value(json_object_get(image, j ? "height" : "width"))) {
                return false;
            }
        }
    }
    return true;
}

static bool valid_span(json_t *s, json_t *image, const char *text, size_t len) {
    const char *kind = wire_string(s, "kind");
    if (strcmp(kind, "line") && strcmp(kind, "word") && strcmp(kind, "grapheme") &&
        (strcmp(kind, "ruby") || !*wire_string(s, "reading"))) {
        return false;
    }
    json_t *range = json_object_get(s, "range");
    if (json_array_size(range) != 2) {
        return false;
    }
    json_int_t start = -1;
    for (size_t i = 0; i < 2; i++) {
        json_t *v = json_array_get(range, i);
        json_int_t offset = json_integer_value(v);
        if (!json_is_integer(v) || offset <= start || (size_t)offset > len || (text[offset] & 0xc0) == 0x80) {
            return false;
        }
        start = offset;
    }
    json_t *score = json_object_get(s, "confidence"), *poly = json_object_get(s, "polygon");
    const char *dir = wire_string(s, "direction");
    if (json_object_get(s, "direction") && strcmp(dir, "ltr") && strcmp(dir, "rtl") && strcmp(dir, "ttb") &&
        strcmp(dir, "btt")) {
        return false;
    }
    return (!score || (json_is_number(score) && json_number_value(score) >= 0 && json_number_value(score) <= 1)) &&
           (!poly || polygon(poly, image));
}

static bool covers(json_t *spans, const char *text, const char *kind) {
    size_t next = 0, i;
    json_t *s;
    json_array_foreach(spans, i, s) {
        if (strcmp(wire_string(s, "kind"), kind)) {
            continue;
        }
        json_t *r = json_object_get(s, "range");
        size_t lo = (size_t)json_integer_value(json_array_get(r, 0)),
               hi = (size_t)json_integer_value(json_array_get(r, 1));
        if (!json_object_get(s, "polygon") || lo < next || lo > next + strspn(text + next, " \t\r\n") ||
            memchr(text + lo, '\n', hi - lo)) {
            return false;
        }
        next = hi;
    }
    return !text[next + strspn(text + next, " \t\r\n")];
}

bool wire_result(json_t *r, json_t *params, const char *id) {
    json_t *image = json_object_get(r, "image"), *provider = json_object_get(r, "provider"),
           *text = json_object_get(r, "text");
    json_t *spans = json_object_get(r, "spans"), *used = json_object_get(r, "used");
    const char *digest = wire_string(image, "sha256");
    if (strcmp(wire_string(r, "schema"), "text-recognition/1") || !json_is_string(text) ||
        !wire_list(json_object_get(r, "warnings")) || !wire_digest(digest) ||
        strcmp(digest, wire_string(json_object_get(params, "input"), "sha256")) ||
        json_integer_value(json_object_get(image, "width")) <= 0 ||
        json_integer_value(json_object_get(image, "height")) <= 0 || strcmp(wire_string(provider, "id"), id) ||
        !*wire_string(provider, "version") ||
        strcmp(wire_string(provider, "variant"), wire_string(params, "variant")) ||
        (json_object_get(provider, "assets_sha256") && !wire_digest(wire_string(provider, "assets_sha256"))) ||
        !json_equal(json_object_get(r, "requested"), json_object_get(params, "languages")) ||
        (used && !wire_languages(used)) ||
        (json_object_get(r, "markdown") && !json_is_string(json_object_get(r, "markdown"))) ||
        (spans && !json_is_array(spans))) {
        return false;
    }
    size_t i;
    json_t *v;
    const char *str = json_string_value(text);
    bool has_score = false;
    json_array_foreach(spans, i, v) {
        if (json_object_get(v, "confidence")) {
            has_score = true;
        }
        if (!valid_span(v, image, str, json_string_length(text)) ||
            (json_object_get(v, "lang") && !language(wire_string(v, "lang")))) {
            return false;
        }
    }
    json_array_foreach(json_object_get(params, "require"), i, v) {
        const char *key = json_string_value(v);
        if (!key || (!strcmp(key, "line-polygons") && !covers(spans, str, "line")) ||
            (!strcmp(key, "word-polygons") && !covers(spans, str, "word")) ||
            (!strcmp(key, "scores") && *str && !has_score) ||
            (!strcmp(key, "markdown") && !json_is_string(json_object_get(r, "markdown")))) {
            return false;
        }
    }
    return true;
}
