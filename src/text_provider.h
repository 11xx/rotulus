#ifndef ROTULUS_TEXT_PROVIDER_H
#define ROTULUS_TEXT_PROVIDER_H

#include "provider_client.h"

/* The choice borrows the catalog. Languages are narrowed to the selected coverage. */
bool rot_text_choose(json_t *catalog, const char *pin, json_t *languages, provider_choice *choice);
bool rot_text_list(json_t *catalog, json_t *refused, const char *pin, bool as_json);
void rot_text_pin_notice(const char *pin);
bool rot_text_ready(json_t *catalog, const char *pin, json_t *languages, provider_choice *choice);
bool rot_text_download(const json_t *total, const json_t *done, char *out, size_t capacity);
void rot_text_enable_hint(provider_choice choice);
bool rot_text_enable(provider_choice choice, provider_progress callback, void *user);
/* With unready, a provider that is not set up for this request says so there instead of in a message. */
json_t *rot_text_read(provider_choice choice, json_t *params, bool *unready);
bool rot_text_local(provider_choice choice);

#endif
