// Settings in encrypted flash, and the backend details that flash.py writes.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

typedef struct {
    char region[32];
    char pool_id[64];
    char client_id[64];
    char ws_url[384];
} backend_t;

esp_err_t store_init(void);
bool store_backend(backend_t *out);

bool store_get(const char *key, char *out, size_t size);  // false and "" if not set
void store_set(const char *key, const char *value);       // NULL erases the key
int store_get_int(const char *key, int fallback);
void store_set_int(const char *key, int value);
bool store_get_blob(const char *key, void *out, size_t size);
void store_set_blob(const char *key, const void *value, size_t size);
void store_erase_all(void);
