// Push-to-talk. Hold the button while speaking, or tap it to start and tap again to stop.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define TALK_HOLD_MS 400

typedef enum { TALK_NONE, TALK_START, TALK_STOP } talk_action_t;

typedef struct {
    bool listening;
    bool ignore_up;
    int64_t down_ms;
} talk_t;

talk_action_t talk_down(talk_t *t, int64_t now_ms);
talk_action_t talk_up(talk_t *t, int64_t now_ms);
talk_action_t talk_tap(talk_t *t);
