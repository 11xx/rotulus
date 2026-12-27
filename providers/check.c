#define _GNU_SOURCE
#include "provider_client.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <png.h>

#include "wire.h"

static bool fixture(char path[PATH_MAX], char hash[65]) {
    const char *dir = getenv("TMPDIR");
    int n = snprintf(path, PATH_MAX, "%s/provider-XXXXXX", dir && *dir == '/' ? dir : "/tmp");
    if (n < 0 || n >= PATH_MAX) {
        return false;
    }
    int fd = mkstemp(path);
    if (fd < 0) {
        return false;
    }
    close(fd);
    png_image image = {.version = PNG_IMAGE_VERSION, .width = 320, .height = 96, .format = PNG_FORMAT_GRAY};
    unsigned char pixels[96][320];
    memset(pixels, 255, sizeof pixels);
    const char *rows[] = {"100011111011111", "100010001000100", "111110001000100", "100010001000100",
                          "100011111000100"};
    for (int y = 0; y < 50; y++) {
        for (int x = 0; x < 150; x++) {
            if (rows[y / 10][x / 10] == '1') {
                pixels[20 + y][60 + x] = 0;
            }
        }
    }
    bool ok = png_image_write_to_file(&image, path, 0, pixels, 0, NULL) && wire_hash(path, hash);
    if (!ok) {
        unlink(path);
    }
    return ok;
}

static provider_state wait_for(provider_session *s) {
    provider_state state;
    while ((state = provider_step(s)) == PROVIDER_PENDING) {
        struct pollfd fd;
        int timeout = provider_prepare_poll(s, &fd);
        if (poll(&fd, 1, timeout) < 0 && errno != EINTR) {
            return PROVIDER_LOST;
        }
    }
    return state;
}

static bool call(provider_session *s, json_t *params, const char *step, bool success, bool finish) {
    if (!s || !provider_call(s, params, 30000)) {
        fprintf(stderr, "%s failed to submit request\n", step);
        return false;
    }
    if (finish) {
        provider_finish(s);
    }
    if (wait_for(s) != PROVIDER_REPLY) {
        fprintf(stderr, "%s failed (%s)\n", step, provider_problem(s));
        return false;
    }
    json_t *reply = provider_take(s);
    json_t *image = json_object_get(json_object_get(reply, "result"), "image");
    bool ok = success ? (json_integer_value(json_object_get(image, "width")) == 320 &&
                         json_integer_value(json_object_get(image, "height")) == 96)
                      : json_object_get(reply, "error") != NULL;
    if (!ok) {
        fprintf(stderr, "%s failed (%s)\n", step,
                !success ? "accepted an invalid request"
                : image  ? "wrong image dimensions"
                         : wire_string(json_object_get(reply, "error"), "message"));
    }
    json_decref(reply);
    return ok;
}

static bool exercise(provider_choice choice, json_t *params) {
    provider_session *s = provider_open(choice, PROVIDER_SERVE, 30000, NULL, NULL);
    bool ok = call(s, params, "plain text", true, false);
    json_object_set_new(params, "require", json_pack("[s]", "test-unsupported-feature"));
    ok = ok && call(s, params, "unsupported requirement", false, false);
    json_object_set_new(params, "require", json_array());
    json_object_set_new(params, "languages", json_pack("[s]", "qaa-Zzzz"));
    ok = ok && call(s, params, "unsupported language", false, false);
    json_object_set_new(params, "languages", json_array());
    json_object_set_new(params, "extra", json_true());
    ok = ok && call(s, params, "unknown parameter", false, false);
    json_object_del(params, "extra");
    json_t *file = json_object_get(params, "input");
    json_object_set_new(file, "extra", json_true());
    ok = ok && call(s, params, "unknown input field", false, false);
    json_object_del(file, "extra");
    json_t *saved = json_incref(json_object_get(file, "sha256"));
    json_object_set_new(file, "sha256",
                        json_string("0000000000000000000000000000000000000000000000000000000000000000"));
    ok = ok && call(s, params, "bad digest", false, false);
    json_object_set_new(file, "sha256", saved);
    json_t *need = json_pack("[s]", "line-polygons");
    if (wire_subset(need, json_object_get(choice.offer, "features"))) {
        json_object_set(params, "require", need);
    }
    json_decref(need);
    ok = ok && call(s, params, "end of input", true, true);
    provider_close(s);
    if (!ok) {
        return false;
    }
    s = provider_open(choice, PROVIDER_SERVE, 30000, NULL, NULL);
    ok = s && provider_call(s, params, 30000);
    provider_state state = ok ? provider_step(s) : PROVIDER_LOST;
    if (state == PROVIDER_PENDING) {
        provider_cancel(s);
        state = wait_for(s);
    }
    ok = state == PROVIDER_REPLY || state == PROVIDER_CANCELLED;
    if (!ok) {
        fprintf(stderr, "cancel failed (%s)\n", provider_problem(s));
    }
    provider_close(s);
    return ok;
}

static bool check(json_t *manifest, const char *path, const char *hash) {
    size_t i;
    json_t *offer;
    bool ran = false;
    json_array_foreach(json_object_get(manifest, "offers"), i, offer) {
        json_t *png = json_pack("[s]", "image/png");
        bool supports = !strcmp(wire_string(offer, "method"), PROVIDER_TEXT) &&
                        !strcmp(wire_string(offer, "billing"), "free") &&
                        wire_subset(png, json_object_get(offer, "inputs"));
        json_decref(png);
        if (!supports) {
            continue;
        }
        provider_choice choice = {.manifest = manifest, .offer = offer};
        provider_session *s = provider_open(choice, PROVIDER_STATUS, 10000, NULL, NULL);
        if (!s || wait_for(s) != PROVIDER_REPLY) {
            fprintf(stderr, "status failed (%s)\n", provider_problem(s));
            provider_close(s);
            return false;
        }
        json_t *status = provider_take(s);
        provider_close(s);
        bool ready = !strcmp(wire_string(status, "state"), "ready");
        if (!ready) {
            fprintf(stderr, "status %s (%s)\n", wire_string(offer, "variant"), wire_string(status, "reason"));
        }
        json_decref(status);
        if (!ready) {
            continue;
        }
        json_t *params = json_pack("{s:s,s:{s:s,s:s,s:s},s:[],s:[]}", "variant", wire_string(offer, "variant"), "input",
                                   "path", path, "media_type", "image/png", "sha256", hash, "languages", "require");
        bool ok = exercise(choice, params);
        json_decref(params);
        if (!ok) {
            return false;
        }
        ran = true;
    }
    if (!ran) {
        fputs("No ready free text-recognition/1 offer accepts image/png\n", stderr);
    }
    return ran;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fputs("Usage: provider-check MANIFEST\n", stderr);
        return 2;
    }
    char path[PATH_MAX], hash[65];
    json_t *errors = json_object();
    json_t *m = provider_manifest(argv[1], errors);
    if (!m) {
        fprintf(stderr, "%s (%s)\n", argv[1], wire_string(errors, argv[1]));
    }
    json_decref(errors);
    bool ok = m && fixture(path, hash);
    if (m && !ok) {
        fputs("Cannot create synthetic fixture\n", stderr);
    }
    if (ok) {
        ok = check(m, path, hash);
        unlink(path);
    }
    json_decref(m);
    puts(ok ? "provider-check passed" : "provider-check failed");
    return ok ? 0 : 1;
}
