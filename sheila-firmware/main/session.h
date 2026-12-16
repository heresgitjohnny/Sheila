// The WebSocket conversation with the Sheila service.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"

// Called on the network task. json is NULL when the connection has ended, with the
// HTTP status if the service refused it. Otherwise the receiver must free json.
typedef void (*session_callback_t)(cJSON *json, int http_status);

bool session_open(const char *url, const char *token, session_callback_t callback);
bool session_send(const char *type, const char *key);  // key can be NULL
bool session_send_audio(const void *pcm, size_t size);
void session_close(void);
