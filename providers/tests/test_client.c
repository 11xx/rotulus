#define _GNU_SOURCE
#include "provider_client.h"
#include "wire.h"

#include <assert.h>
#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static enum { ALONE, SECONDARY, PRIMARY } membership;
static struct passwd another;
static char *members[2];
static struct group test_group;

struct group *__wrap_getgrgid(gid_t gid);
struct passwd *__wrap_getpwent(void);

struct group *__wrap_getgrgid(gid_t gid) {
    test_group.gr_gid = gid;
    members[0] = membership == SECONDARY ? strdup("other-account") : NULL;
    test_group.gr_mem = members;
    return &test_group;
}

struct passwd *__wrap_getpwent(void) {
    another.pw_uid = getuid() + 1;
    another.pw_gid = getgid();
    errno = 0;
    return membership == PRIMARY ? &another : NULL;
}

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

static void test_loading(provider_choice choice, const char *mode, provider_state expected) {
    json_array_set_new(json_object_get(choice.manifest, "argv"), 1, json_string(mode));
    provider_session *s = provider_open(choice, PROVIDER_SERVE, 3000, NULL, NULL);
    assert(s);
    provider_allow_loading(s, 1500);
    json_t *params = json_pack("{s:s}", "variant", "book");
    assert(provider_call(s, params, 400));
    assert(drive(s) == expected);
    json_decref(params);
    provider_close(s);
}

static void test_group_access(const char *file) {
    json_t *errors = json_object();
    membership = ALONE;
    json_t *valid = provider_manifest(file, errors);
    assert(valid);
    json_decref(valid);
    membership = SECONDARY;
    assert(!provider_manifest(file, errors));
    assert(strstr(wire_string(errors, file), "writable by others"));
    free(members[0]);
    membership = PRIMARY;
    assert(!provider_manifest(file, NULL));
    membership = ALONE;
    json_decref(errors);
}

static void test_other_method(provider_choice c) {
    json_t *args = json_object_get(c.manifest, "argv");
    json_array_set_new(args, 1, json_string("other"));
    json_t *params = json_pack("{s:s}", "variant", "book");
    provider_session *s = provider_open(c, PROVIDER_SERVE, 3000, NULL, NULL);
    assert(s && provider_call(s, params, 3000));
    assert(drive(s) == PROVIDER_REPLY);
    json_t *reply = provider_take(s);
    assert(!strcmp(wire_string(reply, "result"), "text-to-speech/1"));
    json_decref(reply);
    json_decref(params);
    provider_close(s);
}

int main(int argc, char **argv) {
    assert(argc == 3);
    test_group_access(argv[1]);
    json_t *errors = json_object();
    json_t *catalog = provider_discover(errors);
    assert(strstr(wire_string(errors, argv[2]), "offers[1].languages"));
    assert(json_object_size(errors) >= 5);
    json_decref(errors);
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
    assert(!provider_select(catalog, PROVIDER_TEXT, ja, empty, "remote/paid", &c));
    assert(!provider_select(catalog, PROVIDER_TEXT, ja, empty, "example/paid", &c));
    assert(provider_select(catalog, "text-to-speech/1", en, empty, "remote/book", &c));
    test_other_method(c);
    assert(provider_select(catalog, PROVIDER_TEXT, en, empty, "remote/book", &c));
    int progress = 0;
    provider_session *s = provider_open(c, PROVIDER_ENABLE, 3000, count, &progress);
    assert(s && drive(s) == PROVIDER_REPLY && progress == 1);
    json_decref(provider_take(s));
    provider_close(s);
    test_loading(c, "load", PROVIDER_REPLY);
    test_loading(c, "slow", PROVIDER_TIMEOUT);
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
