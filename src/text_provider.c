#include "text_provider.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cli_signals.h"
#include "wire.h"

/* A reading may take a minute, and ten seconds more for every million pixels. */
enum { CALL_MS = 60000, MS_PER_1000_PIXELS = 10, LONGEST_MS = 4 * 3600000, ENABLE_MS = 30 * 60000 };

static const char *field(const json_t *obj, const char *key) {
    const char *value = json_string_value(json_object_get(obj, key));
    return value ? value : "";
}

static bool contains(json_t *languages, const char *tag) {
    size_t i;
    json_t *lang;
    json_array_foreach(languages, i, lang) {
        if (!strcasecmp(json_string_value(lang), tag)) {
            return true;
        }
    }
    return false;
}

json_t *rot_text_missing(provider_choice choice, json_t *wanted) {
    json_t *missing = json_array(), *known = json_object_get(choice.offer, "languages");
    size_t i;
    json_t *lang;
    json_array_foreach(wanted, i, lang) {
        if (!contains(known, json_string_value(lang))) {
            json_array_append(missing, lang);
        }
    }
    return missing;
}

static json_t *known(provider_choice choice, json_t *wanted) {
    json_t *kept = json_array(), *all = json_object_get(choice.offer, "languages");
    size_t i;
    json_t *lang;
    json_array_foreach(wanted, i, lang) {
        if (contains(all, json_string_value(lang))) {
            json_array_append(kept, lang);
        }
    }
    return kept;
}

/* The language of the system, as readers name it, and then English. */
static json_t *system_languages(void) {
    static const char *const scripts[][2] = {{"zh_TW", "zh-Hant"}, {"zh_HK", "zh-Hant"}, {"zh_MO", "zh-Hant"},
                                             {"zh", "zh-Hans"},    {"nb", "no"},         {"nn", "no"}};
    static const char *const names[] = {"LC_ALL", "LC_MESSAGES", "LANG"};
    const char *value = NULL;
    for (size_t i = 0; i < sizeof names / sizeof *names && (!value || !*value); i++) {
        value = getenv(names[i]);
    }
    json_t *list = json_array();
    char tag[16] = "";
    if (value && strcmp(value, "C") && strncmp(value, "C.", 2) && strcmp(value, "POSIX")) {
        size_t n = strcspn(value, "_.@");
        if (n > 1 && n < 4) {
            snprintf(tag, sizeof tag, "%.*s%s", (int)n, value, strstr(value, "@latin") ? "-Latn" : "");
        }
        for (size_t i = 0; i < sizeof scripts / sizeof *scripts; i++) {
            size_t len = strlen(scripts[i][0]);
            if (!strncmp(value, scripts[i][0], len) && !isalpha((unsigned char)value[len])) {
                snprintf(tag, sizeof tag, "%s", scripts[i][1]);
                break;
            }
        }
    }
    json_t *first = *tag ? provider_languages(tag) : NULL;
    if (first) {
        json_array_extend(list, first);
    }
    json_decref(first);
    if (strcmp(tag, "en")) {
        json_array_append_new(list, json_string("en"));
    }
    return list;
}

static void add(rot_text_plan *plan, provider_choice choice, json_t *languages) {
    for (size_t i = 0; i < plan->count; i++) {
        if (plan->items[i].choice.offer == choice.offer) {
            json_decref(languages);
            return;
        }
    }
    struct rot_text_candidate *items = realloc(plan->items, (plan->count + 1) * sizeof *items);
    if (!items) {
        json_decref(languages);
        return;
    }
    plan->items = items;
    items[plan->count++] = (struct rot_text_candidate){.choice = choice, .languages = languages};
}

/* Calls EACH for every free reader of PNG pictures that is local or pinned. */
static void each_reader(json_t *catalog, const char *pin, void (*each)(void *user, provider_choice choice),
                        void *user) {
    json_t *empty = json_array();
    const char *id;
    json_t *manifest;
    json_object_foreach(catalog, id, manifest) {
        size_t i;
        json_t *offer;
        json_array_foreach(json_object_get(manifest, "offers"), i, offer) {
            char name[258];
            int n = snprintf(name, sizeof name, "%s/%s", id, field(offer, "variant"));
            provider_choice choice;
            bool allowed = *pin ? !strcmp(pin, name) : !strcmp(field(offer, "network"), "none");
            if (n > 0 && (size_t)n < sizeof name && allowed &&
                provider_select(catalog, PROVIDER_TEXT, empty, empty, name, &choice)) {
                each(user, choice);
            }
        }
    }
    json_decref(empty);
}

/* First the readers that know every language, then those that know the first, then those that know any. */
typedef struct search {
    rot_text_plan *plan;
    json_t *languages;
    int rank;
} search;

static void consider(void *user, provider_choice choice) {
    search *s = user;
    s->plan->any = true;
    json_t *kept = known(choice, s->languages);
    size_t n = json_array_size(kept);
    bool fits = s->rank == 0   ? n == json_array_size(s->languages)
                : s->rank == 1 ? n && json_array_get(kept, 0) == json_array_get(s->languages, 0)
                               : n || s->rank == 3;
    if (fits) {
        add(s->plan, choice, kept);
    } else {
        json_decref(kept);
    }
}

bool rot_text_plan_make(rot_text_plan *plan, json_t *refused, const char *tags, const char *pin) {
    *plan = (rot_text_plan){.wanted = provider_languages(tags)};
    if (!plan->wanted) {
        return false;
    }
    plan->catalog = provider_discover(refused);
    bool asked = json_array_size(plan->wanted) != 0;
    search s = {.plan = plan, .languages = asked ? json_incref(plan->wanted) : system_languages()};
    /* Languages that somebody asked for are left out only if no reader knows them all. The system's are a guess. */
    for (; s.rank < (asked ? 2 : 4) && !(plan->count && (asked || s.rank == 3)); s.rank++) {
        each_reader(plan->catalog, pin, consider, &s);
    }
    json_decref(s.languages);
    return true;
}

void rot_text_plan_free(rot_text_plan *plan) {
    for (size_t i = 0; i < plan->count; i++) {
        json_decref(plan->items[i].languages);
    }
    free(plan->items);
    json_decref(plan->wanted);
    json_decref(plan->catalog);
    *plan = (rot_text_plan){0};
}

void rot_text_fail(rot_text_problem *problem, const char *reason, const char *format, ...) {
    problem->reason = reason;
    va_list args;
    va_start(args, format);
    vsnprintf(problem->message, sizeof problem->message, format, args);
    va_end(args);
}

json_t *rot_text_record(provider_choice choice) {
    json_t *name =
        json_pack("{s:s,s:s}", "provider", field(choice.manifest, "id"), "variant", field(choice.offer, "variant"));
    json_t *bytes = json_object_get(choice.offer, "download_bytes");
    if (bytes) {
        json_object_set(name, "download_bytes", bytes);
    }
    return name;
}

int rot_text_report(const rot_text_problem *problem, const rot_text_plan *plan, bool as_json) {
    fprintf(stderr, "rotulus: %s\n", problem->message);
    if (as_json) {
        json_t *error = problem->choice.offer ? rot_text_record(problem->choice) : json_object();
        json_object_set_new(error, "reason", json_string(problem->reason));
        json_object_set_new(error, "message", json_string(problem->message));
        if (plan && !strcmp(problem->reason, "unsupported-language")) {
            json_object_set(error, "languages", plan->wanted);
        }
        json_t *record = json_pack("{s:s,s:o}", "schema", "rotulus/error-1", "error", error);
        json_dumpf(record, stdout, JSON_COMPACT);
        putchar('\n');
        json_decref(record);
    }
    static const char *const setup[] = {"not-ready", "unsupported-language", "no-reader"};
    for (size_t i = 0; i < sizeof setup / sizeof *setup; i++) {
        if (!strcmp(problem->reason, setup[i])) {
            return ROT_TEXT_SETUP;
        }
    }
    return strcmp(problem->reason, "bad-input") ? ROT_TEXT_BROKEN : 2;
}

static json_int_t rounded(json_int_t bytes, json_int_t unit) {
    return bytes / unit + (bytes % unit >= (unit + 1) / 2);
}

bool rot_text_download(const json_t *total, const json_t *done, char *out, size_t capacity) {
    static const char *const units[] = {"bytes", "kB", "MB", "GB"};
    json_int_t bytes = json_integer_value(total);
    json_int_t unit = 1;
    size_t i = 0;
    while (i + 1 < sizeof units / sizeof *units && bytes >= unit * 1000) {
        unit *= 1000;
        i++;
    }
    json_int_t size = rounded(bytes, unit);
    int n;
    if (done) {
        n = snprintf(out, capacity, "%" JSON_INTEGER_FORMAT "%s%" JSON_INTEGER_FORMAT " %s",
                     rounded(json_integer_value(done), unit), i ? " of " : "/", size, units[i]);
    } else {
        n = snprintf(out, capacity, "%" JSON_INTEGER_FORMAT " %s", size, units[i]);
    }
    return n > 0 && (size_t)n < capacity;
}

static void progress(void *user, const json_t *params) {
    (void)user;
    char amount[64];
    if (rot_text_download(json_object_get(params, "total"), json_object_get(params, "done"), amount, sizeof amount)) {
        fprintf(stderr, "rotulus: %s %s (%s)\n", field(params, "stage"), amount, field(params, "license"));
    }
}

/* Without a PROBLEM to fill in, says what went wrong on standard error. */
static json_t *request(provider_choice choice, provider_mode mode, json_t *params, int serve_ms,
                       rot_text_problem *problem, provider_progress callback, void *user) {
    if (rot_sig_cancel_requested()) {
        return NULL;
    }
    rot_text_problem unheard;
    bool aloud = !problem;
    problem = problem ? problem : &unheard;
    bool enable = mode == PROVIDER_ENABLE;
    provider_session *s = provider_open(choice, mode, enable ? ENABLE_MS : CALL_MS, callback, user);
    if (!s) {
        rot_text_fail(problem, "failed", "%s", provider_problem(s));
        if (aloud) {
            fprintf(stderr, "rotulus: %s\n", problem->message);
        }
        return NULL;
    }
    if (mode == PROVIDER_SERVE) {
        provider_allow_loading(s, CALL_MS);
        if (!provider_call(s, params, serve_ms)) {
            rot_text_fail(problem, "failed", "cannot submit text request");
            provider_close(s);
            return NULL;
        }
    }
    provider_state state;
    while ((state = provider_step(s)) == PROVIDER_PENDING) {
        if (rot_sig_cancel_requested()) {
            provider_cancel(s);
        }
        struct pollfd fds[2] = {[1] = {.fd = rot_sig_fd(), .events = POLLIN}};
        int ms = provider_prepare_poll(s, &fds[0]);
        if (poll(fds, 2, ms) < 0 && errno != EINTR) {
            break;
        }
        if (fds[1].revents) {
            rot_sig_drain();
        }
    }
    json_t *reply = NULL;
    if (!rot_sig_cancel_requested()) {
        if (state == PROVIDER_REPLY) {
            reply = provider_take(s);
        } else {
            rot_text_fail(problem, state == PROVIDER_TIMEOUT ? "timeout" : "failed", "%s", provider_problem(s));
            if (aloud) {
                fprintf(stderr, "rotulus: %s\n", problem->message);
            }
        }
    }
    provider_close(s);
    return reply;
}

static void print_terms(FILE *out, json_t *offer) {
    json_t *size = json_object_get(offer, "download_bytes");
    char amount[64];
    if (size && rot_text_download(size, NULL, amount, sizeof amount)) {
        fputs(amount, out);
    } else {
        fputs("size unknown", out);
    }
    fprintf(out, ", %s", json_object_get(offer, "license") ? field(offer, "license") : "license unknown");
}

bool rot_text_local(provider_choice choice) {
    return !strcmp(field(choice.offer, "network"), "none");
}

void rot_text_pin_notice(const char *pin) {
    json_t *catalog = provider_discover(NULL);
    json_t *empty = json_array();
    provider_choice choice;
    if (provider_select(catalog, PROVIDER_TEXT, empty, empty, pin, &choice) && !rot_text_local(choice)) {
        fprintf(stderr, "rotulus: %s sends pictures to %s\n", pin, field(choice.offer, "network"));
    }
    json_decref(empty);
    json_decref(catalog);
}

bool rot_text_enable(provider_choice choice, provider_progress callback, void *user) {
    fprintf(stderr, "rotulus: enabling %s/%s (", field(choice.manifest, "id"), field(choice.offer, "variant"));
    print_terms(stderr, choice.offer);
    fputs(")\n", stderr);
    fflush(stderr);
    json_t *reply = request(choice, PROVIDER_ENABLE, NULL, 0, NULL, callback ? callback : progress, user);
    bool ok = !strcmp(field(reply, "state"), "ready");
    if (reply) {
        fprintf(stderr, "rotulus: %s%s%s\n", field(reply, "state"), ok ? "" : ", ", field(reply, "reason"));
    }
    json_decref(reply);
    return ok;
}

static bool ready(provider_choice choice, json_t *languages) {
    json_t *status = request(choice, PROVIDER_STATUS, NULL, 0, NULL, NULL, NULL);
    json_t *installed = json_object_get(status, "languages");
    bool ok = !strcmp(field(status, "state"), "ready") && (!installed || wire_coverage(languages, installed));
    json_decref(status);
    return ok;
}

bool rot_text_ready(const struct rot_text_candidate *item) {
    return ready(item->choice, item->languages);
}

size_t rot_text_plan_ready(const rot_text_plan *plan) {
    size_t i = 0;
    while (i < plan->count && !rot_text_ready(&plan->items[i])) {
        i++;
    }
    return i;
}

void rot_text_name(provider_choice choice, char *out, size_t capacity) {
    bool several = json_array_size(json_object_get(choice.manifest, "offers")) > 1;
    snprintf(out, capacity, "%s%s%s", field(choice.manifest, "name"), several ? " " : "",
             several ? field(choice.offer, "variant") : "");
}

typedef struct survey {
    json_t *wanted;
    rot_text_seen *seen;
    void *user;
} survey;

static void look(void *user, provider_choice choice) {
    const survey *s = user;
    json_t *kept = known(choice, s->wanted);
    if (!json_array_size(s->wanted) || json_array_get(kept, 0) == json_array_get(s->wanted, 0)) {
        json_t *missing = rot_text_missing(choice, s->wanted);
        s->seen(s->user, choice, ready(choice, kept), missing);
        json_decref(missing);
    }
    json_decref(kept);
}

void rot_text_survey(const rot_text_plan *plan, rot_text_seen *seen, void *user) {
    survey s = {.wanted = plan->wanted, .seen = seen, .user = user};
    each_reader(plan->catalog, "", look, &s);
}

json_t *rot_text_read(provider_choice choice, json_t *params, int64_t pixels, rot_text_problem *problem) {
    if (!rot_text_local(choice)) {
        fprintf(stderr, "rotulus: sending picture to %s\n", field(choice.offer, "network"));
    }
    int64_t limit = CALL_MS + pixels / 1000 * MS_PER_1000_PIXELS;
    json_t *reply =
        request(choice, PROVIDER_SERVE, params, limit > LONGEST_MS ? LONGEST_MS : (int)limit, problem, NULL, NULL);
    json_t *result = json_incref(json_object_get(reply, "result"));
    json_t *error = json_object_get(reply, "error");
    const char *reason = field(json_object_get(error, "data"), "reason");
    if (error && !strcmp(reason, "not-enabled")) {
        rot_text_fail(problem, "not-ready", "text provider not ready, run rotulus text --enable %s%s/%s",
                      rot_text_local(choice) ? "" : "--provider ", field(choice.manifest, "id"),
                      field(choice.offer, "variant"));
    } else if (error) {
        rot_text_fail(problem, !strcmp(reason, "unsupported-language") ? "unsupported-language" : "failed",
                      "recognition failed (%s)", field(error, "message"));
    }
    json_decref(reply);
    return result;
}

static json_t *offer_status(provider_choice choice, const char *pin) {
    json_t *offer = choice.offer;
    if (strcmp(field(offer, "method"), PROVIDER_TEXT) || strcmp(field(offer, "billing"), "free") ||
        !contains(json_object_get(offer, "inputs"), "image/png")) {
        return json_pack("{s:s,s:s}", "state", "unavailable", "reason", "unsupported offer");
    }
    if (!rot_text_local(choice)) {
        json_t *name = json_sprintf("%s/%s", field(choice.manifest, "id"), field(offer, "variant"));
        bool allowed = name && !strcmp(pin, json_string_value(name));
        json_decref(name);
        if (!allowed) {
            return json_pack("{s:s,s:s}", "state", "unchecked", "reason", "requires --provider");
        }
    }
    json_t *status = request(choice, PROVIDER_STATUS, NULL, 0, NULL, NULL, NULL);
    return status ? status : json_pack("{s:s,s:s}", "state", "unavailable", "reason", "status failed");
}

static void print_offer(const char *id, json_t *offer) {
    printf("  %s/%s (%s, %s, %s) %s", id, field(offer, "variant"), field(offer, "method"), field(offer, "billing"),
           field(offer, "network"), field(offer, "state"));
    if (*field(offer, "reason")) {
        printf(" (%s)", field(offer, "reason"));
    }
    fputs(", ", stdout);
    print_terms(stdout, offer);
    fputs(", languages:", stdout);
    size_t i;
    json_t *tag;
    json_array_foreach(json_object_get(offer, "languages"), i, tag) {
        printf(" %s", json_string_value(tag));
    }
    putchar('\n');
}

/* What a reading uses now: {"provider", "variant"}, or null. */
static json_t *selected(const rot_text_plan *plan) {
    size_t i = rot_text_plan_ready(plan);
    if (i == plan->count) {
        return json_null();
    }
    provider_choice choice = plan->items[i].choice;
    return json_pack("{s:s,s:s}", "provider", field(choice.manifest, "id"), "variant", field(choice.offer, "variant"));
}

bool rot_text_list(const rot_text_plan *plan, json_t *refused, const char *pin, bool as_json) {
    json_t *list = json_array();
    const char *id;
    json_t *manifest;
    json_object_foreach(plan->catalog, id, manifest) {
        json_t *entry = json_pack("{s:s,s:s,s:[]}", "id", id, "name", field(manifest, "name"), "offers");
        if (!as_json) {
            puts(field(manifest, "name"));
        }
        size_t i;
        json_t *offer;
        json_array_foreach(json_object_get(manifest, "offers"), i, offer) {
            provider_choice choice = {.manifest = manifest, .offer = offer};
            json_t *status = offer_status(choice, pin);
            json_t *row = json_copy(offer);
            json_object_set(row, "state", json_object_get(status, "state"));
            if (json_object_get(status, "reason")) {
                json_object_set(row, "reason", json_object_get(status, "reason"));
            }
            json_decref(status);
            if (!as_json) {
                print_offer(id, row);
            }
            json_array_append_new(json_object_get(entry, "offers"), row);
            if (rot_sig_cancel_requested()) {
                json_decref(entry);
                json_decref(list);
                return false;
            }
        }
        json_array_append_new(list, entry);
    }
    if (as_json) {
        json_t *report = json_pack("{s:o,s:O,s:o}", "providers", list, "refused", refused, "selected", selected(plan));
        bool ok = json_dumpf(report, stdout, JSON_COMPACT) == 0 && putchar('\n') != EOF;
        json_decref(report);
        return ok;
    }
    json_decref(list);
    const char *path;
    json_t *reason;
    json_object_foreach(refused, path, reason) {
        printf("refused %s (%s)\n", path, json_string_value(reason));
    }
    return true;
}
