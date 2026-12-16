// Full sign-in: password, authenticator code, then voice. PROTOCOL.md in the backend describes it.
#pragma once
#include <stdbool.h>
#include "store.h"

typedef enum {
    COGNITO_OK,
    COGNITO_OFFLINE,   // no answer: try again later
    COGNITO_REFUSED,   // error holds the reason
} cognito_result_t;

typedef enum { COGNITO_CODE, COGNITO_VOICE, COGNITO_DONE } cognito_next_t;

typedef struct {
    const backend_t *backend;
    cognito_next_t next;
    char *session;
    char user[128];
    // voice step
    bool checking, enrol;
    int step, steps;
    char digits[16];
    char *upload_url;
    // finished
    char *access, *refresh;
    bool wrong_code;
    char error[128];
} cognito_t;

cognito_result_t cognito_password(cognito_t *c, const char *user, const char *password);
cognito_result_t cognito_code(cognito_t *c, const char *code);
cognito_result_t cognito_voice_done(cognito_t *c);
cognito_result_t cognito_refresh(cognito_t *c, const char *refresh);
void cognito_free(cognito_t *c);
