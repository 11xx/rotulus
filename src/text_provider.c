#include "text_provider.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "cli_signals.h"
#include "wire.h"

enum { CALL_MS = 60000, ENABLE_MS = 30 * 60000 };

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

static bool choose(json_t *catalog, const char *pin, json_t *languages, provider_choice *choice, bool quiet) {
    json_t *empty = json_array();
    const char *selected = *pin ? pin : NULL;
    bool found = provider_select(catalog, PROVIDER_TEXT, languages, empty, selected, choice);
    if (!found && json_array_size(languages) > 1) {
        json_t *first = json_pack("[O]", json_array_get(languages, 0));
        found = provider_select(catalog, PROVIDER_TEXT, first, empty, selected, choice);
        json_decref(first);
        if (found) {
            json_t *coverage = json_object_get(choice->offer, "languages");
            for (size_t i = 1; i < json_array_size(languages);) {
                const char *lang = json_string_value(json_array_get(languages, i));
                if (contains(coverage, lang)) {
                    i++;
                } else {
                    if (!quiet) {
                        fprintf(stderr, "rotulus: %s/%s leaves out %s\n", field(choice->manifest, "id"),
                                field(choice->offer, "variant"), lang);
                    }
                    json_array_remove(languages, i);
                }
            }
        }
    }
    json_decref(empty);
    if (!found && !quiet) {
        fprintf(stderr, "rotulus: no matching text provider (see rotulus text --providers)\n");
    }
    return found;
}

bool rot_text_choose(json_t *catalog, const char *pin, json_t *languages, provider_choice *choice) {
    return choose(catalog, pin, languages, choice, false);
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

static json_t *request(provider_choice choice, provider_mode mode, json_t *params, provider_progress callback,
                       void *user) {
    if (rot_sig_cancel_requested()) {
        return NULL;
    }
    bool enable = mode == PROVIDER_ENABLE;
    provider_session *s = provider_open(choice, mode, enable ? ENABLE_MS : CALL_MS, callback, user);
    if (!s) {
        fprintf(stderr, "rotulus: %s\n", provider_problem(s));
        return NULL;
    }
    if (mode == PROVIDER_SERVE) {
        provider_allow_loading(s, CALL_MS);
        if (!provider_call(s, params, CALL_MS)) {
            fprintf(stderr, "rotulus: cannot submit text request\n");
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
            fprintf(stderr, "rotulus: %s\n", provider_problem(s));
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

void rot_text_enable_hint(provider_choice choice) {
    fprintf(stderr, "rotulus: text provider not ready, run rotulus text --enable %s%s/%s\n",
            !rot_text_local(choice) ? "--provider " : "", field(choice.manifest, "id"), field(choice.offer, "variant"));
}

bool rot_text_enable(provider_choice choice, provider_progress callback, void *user) {
    fprintf(stderr, "rotulus: enabling %s/%s (", field(choice.manifest, "id"), field(choice.offer, "variant"));
    print_terms(stderr, choice.offer);
    fputs(")\n", stderr);
    fflush(stderr);
    json_t *reply = request(choice, PROVIDER_ENABLE, NULL, callback ? callback : progress, user);
    bool ok = !strcmp(field(reply, "state"), "ready");
    if (reply) {
        fprintf(stderr, "rotulus: %s%s%s\n", field(reply, "state"), ok ? "" : ", ", field(reply, "reason"));
    }
    json_decref(reply);
    return ok;
}

static bool ready(provider_choice choice, json_t *languages) {
    json_t *status = request(choice, PROVIDER_STATUS, NULL, NULL, NULL);
    json_t *installed = json_object_get(status, "languages");
    bool ok = !strcmp(field(status, "state"), "ready") && (!installed || wire_coverage(languages, installed));
    json_decref(status);
    return ok;
}

void rot_text_name(provider_choice choice, char *out, size_t capacity) {
    bool several = json_array_size(json_object_get(choice.manifest, "offers")) > 1;
    snprintf(out, capacity, "%s%s%s", field(choice.manifest, "name"), several ? " " : "",
             several ? field(choice.offer, "variant") : "");
}

json_t *rot_text_missing(provider_choice choice, json_t *languages) {
    json_t *missing = json_array(), *known = json_object_get(choice.offer, "languages");
    size_t i;
    json_t *lang;
    json_array_foreach(languages, i, lang) {
        if (!contains(known, json_string_value(lang))) {
            json_array_append(missing, lang);
        }
    }
    return missing;
}

void rot_text_survey(json_t *catalog, json_t *languages, rot_text_seen *seen, void *user) {
    json_t *empty = json_array(), *first = json_array();
    if (json_array_size(languages)) {
        json_array_append(first, json_array_get(languages, 0));
    }
    const char *id;
    json_t *manifest;
    json_object_foreach(catalog, id, manifest) {
        size_t i;
        json_t *offer;
        json_array_foreach(json_object_get(manifest, "offers"), i, offer) {
            char pin[258];
            int n = snprintf(pin, sizeof pin, "%s/%s", id, field(offer, "variant"));
            provider_choice choice;
            if (n <= 0 || (size_t)n >= sizeof pin || strcmp(field(offer, "network"), "none") ||
                !provider_select(catalog, PROVIDER_TEXT, first, empty, pin, &choice)) {
                continue;
            }
            json_t *missing = rot_text_missing(choice, languages), *kept = json_array();
            size_t k;
            json_t *lang;
            json_array_foreach(languages, k, lang) {
                if (!contains(missing, json_string_value(lang))) {
                    json_array_append(kept, lang);
                }
            }
            seen(user, choice, ready(choice, kept), missing);
            json_decref(kept);
            json_decref(missing);
        }
    }
    json_decref(first);
    json_decref(empty);
}

bool rot_text_ready(json_t *catalog, const char *pin, json_t *languages, provider_choice *choice) {
    if (ready(*choice, languages)) {
        return true;
    }
    if (*pin || !json_array_size(languages) || rot_sig_cancel_requested()) {
        return false;
    }
    const char *id = field(choice->manifest, "id");
    json_t *offers = json_object_get(choice->manifest, "offers");
    size_t i;
    json_t *offer;
    json_array_foreach(offers, i, offer) {
        if (offer == choice->offer || strcmp(field(offer, "network"), "none")) {
            continue;
        }
        char name[258];
        int n = snprintf(name, sizeof name, "%s/%s", id, field(offer, "variant"));
        if (n <= 0 || (size_t)n >= sizeof name) {
            continue;
        }
        provider_choice candidate;
        json_t *empty = json_array();
        bool matches = provider_select(catalog, PROVIDER_TEXT, languages, empty, name, &candidate);
        json_decref(empty);
        if (matches && ready(candidate, languages)) {
            *choice = candidate;
            return true;
        }
    }
    return false;
}

json_t *rot_text_read(provider_choice choice, json_t *params, bool *unready) {
    if (!rot_text_local(choice)) {
        fprintf(stderr, "rotulus: sending picture to %s\n", field(choice.offer, "network"));
    }
    json_t *reply = request(choice, PROVIDER_SERVE, params, NULL, NULL);
    json_t *result = json_incref(json_object_get(reply, "result"));
    json_t *error = json_object_get(reply, "error");
    if (error) {
        const char *reason = field(json_object_get(error, "data"), "reason");
        bool missing = !strcmp(reason, "not-enabled");
        if (unready && (missing || !strcmp(reason, "unsupported-language"))) {
            *unready = true;
        } else if (missing) {
            rot_text_enable_hint(choice);
        } else {
            fprintf(stderr, "rotulus: recognition failed (%s)\n", field(error, "message"));
        }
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
    json_t *status = request(choice, PROVIDER_STATUS, NULL, NULL, NULL);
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
static json_t *selected(json_t *catalog, const char *pin, json_t *languages) {
    json_t *wanted = json_copy(languages);
    provider_choice choice;
    bool found = choose(catalog, pin, wanted, &choice, true);
    if (found) {
        rot_text_ready(catalog, pin, wanted, &choice);
    }
    json_decref(wanted);
    return found ? json_pack("{s:s,s:s}", "provider", field(choice.manifest, "id"), "variant",
                             field(choice.offer, "variant"))
                 : json_null();
}

bool rot_text_list(json_t *catalog, json_t *refused, const char *pin, json_t *languages, bool as_json) {
    json_t *list = json_array();
    const char *id;
    json_t *manifest;
    json_object_foreach(catalog, id, manifest) {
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
        json_t *report = json_pack("{s:o,s:O,s:o}", "providers", list, "refused", refused, "selected",
                                   selected(catalog, pin, languages));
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
