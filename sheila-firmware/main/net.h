#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NET_SCAN_MAX 14

void net_init(void);
int net_scan(char names[NET_SCAN_MAX][33]);  // strongest first
bool net_connect(const char *name, const char *password, int timeout_ms);
bool net_up(void);
bool net_clock(int timeout_ms);  // wait for the correct time

// Returns the HTTP status, or 0 if there was no answer. *reply is freed by the caller.
int net_http(const char *method, const char *url, const char *const headers[][2], int header_count,
             const void *body, size_t body_size, char **reply, size_t *reply_size, size_t reply_max);
