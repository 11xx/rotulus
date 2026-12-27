#define _GNU_SOURCE
#include "provider_client.h"
#include "wire.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static provider_state drive(provider_session *s) {
    provider_state state;
    while ((state = provider_step(s)) == PROVIDER_PENDING) {
        struct pollfd fd;
        int ms = provider_prepare_poll(s, &fd);
        assert(ms >= 0 && ms <= 3000);
        assert(poll(&fd, 1, ms) >= 0);
    }
    return state;
}

static void count(void *user, const json_t *params) {
    assert(!strcmp(wire_string(params, "stage"), "download"));
    (*(int *)user)++;
}

static void hostile(provider_choice choice, const char *mode, provider_state expected) {
    json_t *args = json_object_get(choice.manifest, "argv");
    json_array_set_new(args, 1, json_string(mode));
    provider_session *s = provider_open(choice, PROVIDER_SERVE, 3000, NULL, NULL);
    json_t *params = json_pack("{s:s}", "variant", "book");
    assert(s && provider_call(s, params, !strcmp(mode, "hang") ? 150 : 3000));
    json_decref(params);
    assert(!provider_call(s, NULL, 10));
    if (!strcmp(mode, "crash")) {
        usleep(100000);
    }
    if (expected == PROVIDER_CANCELLED) {
        assert(provider_step(s) == PROVIDER_PENDING);
        provider_cancel(s);
    }
    provider_state actual = drive(s);
    if (actual != expected) {
        fprintf(stderr, "%s got %d expected %d\n", mode, actual, expected);
    }
    assert(actual == expected);
    provider_close(s);
}

int main(void) {
    json_t *catalog = provider_discover();
    json_t *empty = json_array(), *en = json_pack("[s]", "en"), *ja = json_pack("[s]", "ja");
    provider_choice c;
    assert(json_object_size(catalog) == 2);
    assert(!provider_select(catalog, PROVIDER_TEXT, ja, empty, NULL, &c));
    assert(!provider_select(catalog, PROVIDER_TEXT, en, en, NULL, &c));
    assert(!provider_select(catalog, "text-recognition/2", en, empty, NULL, &c));
    assert(provider_select(catalog, PROVIDER_TEXT, en, empty, NULL, &c));
    assert(!strcmp(wire_string(c.manifest, "id"), "example"));
    assert(provider_select(catalog, PROVIDER_TEXT, en, empty, "remote/book", &c));
    assert(!strcmp(wire_string(c.offer, "network"), "test.invalid"));
    int progress = 0;
    provider_session *s = provider_open(c, PROVIDER_ENABLE, 3000, count, &progress);
    assert(s && drive(s) == PROVIDER_REPLY && progress == 1);
    json_decref(provider_take(s));
    provider_close(s);
    hostile(c, "crash", PROVIDER_LOST);
    hostile(c, "twice", PROVIDER_INVALID);
    hostile(c, "id", PROVIDER_INVALID);
    hostile(c, "both", PROVIDER_INVALID);
    hostile(c, "utf8", PROVIDER_INVALID);
    hostile(c, "flood", PROVIDER_INVALID);
    hostile(c, "progress", PROVIDER_INVALID);
    hostile(c, "hang", PROVIDER_TIMEOUT);
    hostile(c, "hang", PROVIDER_CANCELLED);
    json_decref(empty);
    json_decref(en);
    json_decref(ja);
    json_decref(catalog);
    puts("client checks passed");
}
