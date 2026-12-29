#ifndef PROVIDER_CLIENT_H
#define PROVIDER_CLIENT_H

#include <stdbool.h>
#include <stdint.h>

#include <jansson.h>
#include <poll.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Each session belongs to one event loop. Catalogs and manifests are owned
 * JSON references. Choices borrow both objects until open. Strings are UTF-8
 * and NUL terminated. Progress borrows params during the callback only.
 * Timeouts are relative milliseconds measured on CLOCK_MONOTONIC. */
#define PROVIDER_TEXT "text-recognition/1"

typedef struct provider_choice {
    json_t *manifest;
    json_t *offer;
} provider_choice;

/* Empty language lists and pins select provider defaults. */
json_t *provider_languages(const char *comma_separated);
/* Whether PATH and every folder and link on the way belong to the user or root and nobody else can write to them. The
 * optional errors object receives the reason under KEY. */
bool provider_trusted(const char *path, bool directory, json_t *errors, const char *key);
bool provider_valid_pin(const char *pin);
bool provider_valid_text(json_t *result, json_t *params, const char *id);

/* Optional refused object receives path to diagnostic mappings. */
json_t *provider_manifest(const char *absolute_path, json_t *refused);
json_t *provider_discover(json_t *refused);
bool provider_select(json_t *catalog, const char *method, json_t *languages, json_t *require, const char *optional_pin,
                     provider_choice *out);

typedef enum provider_mode { PROVIDER_SERVE, PROVIDER_STATUS, PROVIDER_ENABLE } provider_mode;
typedef enum provider_state {
    PROVIDER_IDLE,
    PROVIDER_PENDING,
    PROVIDER_REPLY,
    PROVIDER_EOF,
    PROVIDER_LOST,
    PROVIDER_INVALID,
    PROVIDER_TIMEOUT,
    PROVIDER_CANCELLED,
} provider_state;

typedef struct provider_session provider_session;
typedef void (*provider_progress)(void *user, const json_t *params);

/* Status and enable start immediately. Serve starts idle. The callback and
 * user context must remain valid until close and must not reenter the session. */
provider_session *provider_open(provider_choice choice, provider_mode mode, int timeout_ms, provider_progress progress,
                                void *user);
bool provider_call(provider_session *session, json_t *params, int timeout_ms);
/* Allow one reported loading phase on the first call, bounded in milliseconds. */
void provider_allow_loading(provider_session *session, int limit_ms);
void provider_cancel(provider_session *session);
void provider_finish(provider_session *session);
int provider_prepare_poll(provider_session *session, struct pollfd *fd);
provider_state provider_step(provider_session *session);
/* Returns the owned terminal object (including any RPC error), once. */
json_t *provider_take(provider_session *session);
const char *provider_problem(const provider_session *session);
void provider_close(provider_session *session);

#ifdef __cplusplus
}
#endif
#endif
