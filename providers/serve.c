#define _GNU_SOURCE
#include "serve.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <png.h>

#include "provider_client.h"
#include "wire.h"

void ocr_emit(json_t *owned) {
    char *line = json_dumps(owned, JSON_COMPACT);
    json_decref(owned);
    if (!line || strlen(line) >= WIRE_REPLY || puts(line) < 0 || fflush(stdout)) {
        exit(1);
    }
    free(line);
}

json_t *ocr_span(const char *kind, size_t start, size_t end, ocr_box b, double confidence) {
    return json_pack("{s:s,s:[I,I],s:[[ii][ii][ii][ii]],s:f}", "kind", kind, "range", (json_int_t)start,
                     (json_int_t)end, "polygon", b.left, b.top, b.right, b.top, b.right, b.bottom, b.left, b.bottom,
                     "confidence", confidence);
}

static json_t *find_offer(json_t *manifest, const char *variant) {
    size_t i;
    json_t *o;
    json_array_foreach(json_object_get(manifest, "offers"), i, o) {
        if (!strcmp(variant, wire_string(o, "variant"))) {
            return o;
        }
    }
    return NULL;
}

static json_t *failure(json_t *id, int code, const char *reason) {
    return json_pack("{s:s,s:O,s:{s:i,s:s,s:{s:s}}}", "jsonrpc", "2.0", "id", id ? id : json_null(), "error", "code",
                     code, "message", reason, "data", "reason", reason);
}

static bool inspect(ocr_input *in, const char *digest) {
    struct stat st;
    char hash[65];
    if (in->path[0] != '/' || !wire_digest(digest) || stat(in->path, &st) || !S_ISREG(st.st_mode) ||
        !wire_hash(in->path, hash) || strcmp(hash, digest)) {
        return false;
    }
    /* libpng refuses more than a million rows until it is told otherwise. */
    unsigned char head[24];
    FILE *file = fopen(in->path, "rbe");
    bool ok =
        file && fread(head, 1, sizeof head, file) == sizeof head && !memcmp(head, "\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16);
    if (file) {
        fclose(file);
    }
    uint32_t width = ok ? png_get_uint_32(head + 16) : 0, height = ok ? png_get_uint_32(head + 20) : 0;
    in->width = (int)width;
    in->height = (int)height;
    return width - 1 < 32768 && height - 1 < 4000000;
}

void ocr_progress(ocr_input input, const char *stage) {
    ocr_emit(json_pack("{s:s,s:s,s:{s:O,s:s}}", "jsonrpc", "2.0", "method", "progress", "params", "id", input.id,
                       "stage", stage));
}

static size_t reply_size(json_t *result) {
    return json_dumpb(result, NULL, 0, JSON_COMPACT);
}

/* The text of a very long page fits in an answer, and the place of each word may not. */
static bool shorten(json_t *result) {
    static const char *const kinds[] = {"word", "line"};
    json_t *spans = json_object_get(result, "spans");
    size_t limit = WIRE_REPLY - WIRE_REQUEST;
    bool omitted = false;
    for (size_t k = 0; k < 2 && reply_size(result) > limit; k++) {
        json_t *kept = json_array();
        size_t i;
        json_t *span;
        json_array_foreach(spans, i, span) {
            if (strcmp(wire_string(span, "kind"), kinds[k])) {
                json_array_append(kept, span);
            }
        }
        json_object_set_new(result, "spans", kept);
        spans = kept;
        omitted = true;
    }
    if (omitted) {
        json_array_append_new(json_object_get(result, "warnings"), json_string("positions-omitted"));
    }
    return reply_size(result) <= limit;
}

static json_t *process(json_t *m, json_t *req) {
    json_t *id = json_object_get(req, "id"), *params = json_object_get(req, "params"),
           *file = json_object_get(params, "input");
    if (!req) {
        return failure(NULL, -32700, "parse-error");
    }
    if (!json_string_length(id) || strcmp(wire_string(req, "jsonrpc"), "2.0") || json_object_size(req) != 4) {
        return failure(id, -32600, "bad-request");
    }
    if (strcmp(wire_string(req, "method"), PROVIDER_TEXT)) {
        return failure(id, -32601, "method-not-found");
    }
    json_t *require = json_object_get(params, "require"), *langs = json_object_get(params, "languages");
    const char *variant = wire_string(params, "variant"), *digest = wire_string(file, "sha256");
    if (json_object_size(params) != 4 || json_object_size(file) != 3 || !*variant || !*wire_string(file, "path") ||
        !*wire_string(file, "media_type") || !wire_digest(digest) || !wire_list(require) || !wire_languages(langs)) {
        return failure(id, -32602, "bad-request");
    }
    json_t *offer = find_offer(m, variant);
    if (!offer) {
        return failure(id, -32000, "unsupported-variant");
    }
    if (!wire_subset(require, json_object_get(offer, "features"))) {
        return failure(id, -32000, "unsupported-requirement");
    }
    if (!wire_coverage(langs, json_object_get(offer, "languages"))) {
        return failure(id, -32000, "unsupported-language");
    }
    ocr_input in = {.id = id, .path = wire_string(file, "path"), .languages = langs, .offer = offer};
    if (strcmp(wire_string(file, "media_type"), "image/png") || !inspect(&in, digest)) {
        return failure(id, -32000, "unsupported-input");
    }
    json_t *result =
        json_pack("{s:s,s:{s:s,s:i,s:i},s:{s:s,s:s,s:s},s:O,s:[],s:[],s:s}", "schema", PROVIDER_TEXT, "image", "sha256",
                  digest, "width", in.width, "height", in.height, "provider", "id", wire_string(m, "id"), "version",
                  "1", "variant", variant, "requested", langs, "warnings", "spans", "text", "");
    const char *error = ocr_read(in, result);
    if (!error && (json_array_size(require) ? reply_size(result) > WIRE_REPLY - WIRE_REQUEST : !shorten(result))) {
        error = "resource";
    }
    if (error) {
        json_decref(result);
        return failure(id, -32000, error);
    }
    return json_pack("{s:s,s:O,s:o}", "jsonrpc", "2.0", "id", id, "result", result);
}

static void serve(json_t *manifest) {
    char line[WIRE_REQUEST + 1];
    size_t n = 0;
    int c;
    while ((c = getchar()) != EOF) {
        if (c != '\n') {
            if (n < sizeof line) {
                line[n++] = (char)c;
            }
            continue;
        }
        json_t *req = n < sizeof line ? json_loadb(line, n, JSON_REJECT_DUPLICATES, NULL) : NULL;
        if (json_object_get(req, "id") || strcmp(wire_string(req, "method"), "$/cancelRequest")) {
            ocr_emit(process(manifest, req));
        }
        json_decref(req);
        n = 0;
    }
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--manifest")) {
        ocr_emit(ocr_manifest(argv[2]));
        ocr_close();
        return 0;
    }
    json_t *manifest = ocr_manifest(argv[0]);
    int rc = 0;
    if (argc == 2 && !strcmp(argv[1], "serve")) {
        serve(manifest);
    } else if (argc == 4 && (!strcmp(argv[1], "enable") || !strcmp(argv[1], "status")) &&
               !strcmp(argv[2], PROVIDER_TEXT)) {
        json_t *offer = find_offer(manifest, argv[3]);
        ocr_emit(offer ? ocr_status(offer, !strcmp(argv[1], "enable"))
                       : json_pack("{s:s,s:s}", "state", "unavailable", "reason", "unsupported-variant"));
    } else {
        rc = 2;
    }
    ocr_close();
    json_decref(manifest);
    return rc;
}
