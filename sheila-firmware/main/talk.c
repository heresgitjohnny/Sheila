#include "talk.h"

talk_action_t talk_down(talk_t *t, int64_t now_ms)
{
    if (t->listening) {  // second tap
        t->listening = false;
        t->ignore_up = true;
        return TALK_STOP;
    }
    t->listening = true;
    t->ignore_up = false;
    t->down_ms = now_ms;
    return TALK_START;
}

talk_action_t talk_up(talk_t *t, int64_t now_ms)
{
    if (t->ignore_up || !t->listening) {
        t->ignore_up = false;
        return TALK_NONE;
    }
    if (now_ms - t->down_ms < TALK_HOLD_MS) {
        t->ignore_up = true;  // a tap: keep listening until the next press
        return TALK_NONE;
    }
    t->listening = false;
    return TALK_STOP;
}

// For a button that only reports complete presses.
talk_action_t talk_tap(talk_t *t)
{
    t->listening = !t->listening;
    t->ignore_up = true;
    return t->listening ? TALK_START : TALK_STOP;
}
