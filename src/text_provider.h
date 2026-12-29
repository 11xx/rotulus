#ifndef ROTULUS_TEXT_PROVIDER_H
#define ROTULUS_TEXT_PROVIDER_H

#include "provider_client.h"

/* The readers that can take a request, best first, each with the languages it is asked for. */
typedef struct rot_text_plan {
    json_t *catalog, *wanted; /* WANTED is what the person asked for, empty for the languages of the system. */
    struct rot_text_candidate {
        provider_choice choice;
        json_t *languages;
    } *items;
    size_t count;
    bool any; /* Some reader is there, even if it does not know the languages. */
} rot_text_plan;

/* TAGS is a list as in the settings. PIN allows one reader only, and is the only way to one that sends pictures away.
 * False if the list cannot be read. */
bool rot_text_plan_make(rot_text_plan *plan, json_t *refused, const char *tags, const char *pin);
void rot_text_plan_free(rot_text_plan *plan);
/* The first reader that is ready, or COUNT. */
size_t rot_text_plan_ready(const rot_text_plan *plan);
/* The WANTED languages that the choice does not know, as a new array. */
json_t *rot_text_missing(provider_choice choice, json_t *wanted);

/* Why there is no text. REASON is a constant, NULL while nothing went wrong. */
typedef struct rot_text_problem {
    const char *reason;
    char message[512];
    provider_choice choice; /* The reader that it is about, if any. */
} rot_text_problem;

enum { ROT_TEXT_SETUP = 3, ROT_TEXT_BROKEN = 4 };
void rot_text_fail(rot_text_problem *problem, const char *reason, const char *format, ...)
    __attribute__((format(printf, 3, 4)));
/* Says it on standard error, and with AS_JSON as a record on standard output. Returns the exit code. */
int rot_text_report(const rot_text_problem *problem, const rot_text_plan *plan, bool as_json);

bool rot_text_list(const rot_text_plan *plan, json_t *refused, const char *pin, bool as_json);
void rot_text_pin_notice(const char *pin);
bool rot_text_download(const json_t *total, const json_t *done, char *out, size_t capacity);
bool rot_text_enable(provider_choice choice, provider_progress callback, void *user);
/* PIXELS sets how long the reader may take. */
json_t *rot_text_read(provider_choice choice, json_t *params, int64_t pixels, rot_text_problem *problem);
bool rot_text_ready(const struct rot_text_candidate *item);
bool rot_text_local(provider_choice choice);
/* {"provider", "variant"} and its "download_bytes", if it has one. */
json_t *rot_text_record(provider_choice choice);
/* A name for people. A provider with one variant needs none for it. */
void rot_text_name(provider_choice choice, char *out, size_t capacity);
typedef void rot_text_seen(void *user, provider_choice choice, bool ready, json_t *missing);
/* Calls SEEN for every free local reader that knows the first of the wanted languages. */
void rot_text_survey(const rot_text_plan *plan, rot_text_seen *seen, void *user);

#endif
