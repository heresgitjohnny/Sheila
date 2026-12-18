#include "face.h"
#include <stdlib.h>

#define MOUTH_MS   80     // faster than this looks like chattering
#define BLINK_MS   130
#define QUIET      150    // below this she isn't making a sound
#define LOUD_FLOOR 1200   // so quiet breaths at the start don't count as loud

enum { SMILE, NARROW, OPEN, WIDE, ROUND };

int face_loudness(const int16_t *samples, size_t count)
{
    int64_t total = 0;
    for (size_t i = 0; i < count; i++) total += abs(samples[i]);
    return count ? total / count : 0;
}

static uint32_t pick(face_t *f, uint32_t below)
{
    f->random = f->random * 1103515245u + 12345u;
    return (f->random >> 16) % below;
}

void face_start(face_t *f, uint32_t now_ms)
{
    *f = (face_t){.started = now_ms, .next_mouth = now_ms, .peak = LOUD_FLOOR, .random = now_ms + 1};
    f->next_blink = now_ms + 1800 + pick(f, 1500);
}

static int mouth_for(face_t *f, int loudness)
{
    // Compare with the loudest recent sound, so it works for any voice.
    f->peak -= f->peak / 64;
    if (f->peak < LOUD_FLOOR) f->peak = LOUD_FLOOR;
    if (loudness > f->peak) f->peak = loudness;
    int share = loudness * 100 / f->peak;
    if (loudness < QUIET || share < 8) return SMILE;
    if (share < 28) return NARROW;
    if (share < 62) return pick(f, 3) ? OPEN : ROUND;
    return f->mouth == WIDE ? OPEN : WIDE;  // keeps moving through a long vowel
}

bool face_step(face_t *f, uint32_t now_ms, int loudness)
{
    static const uint8_t wave[] = {1, 2, 1, 0, 3, 0, 1, 2, 1, 0, 3, 0, 1, 2, 1, 0};
    int mouth = f->mouth, eyes = f->eyes, hand = f->hand;

    if ((int32_t)(now_ms - f->next_mouth) >= 0) {
        f->mouth = mouth_for(f, loudness);
        f->next_mouth = now_ms + MOUTH_MS;
    }

    int32_t blink = now_ms - f->next_blink;
    f->eyes = blink >= 0 && blink < BLINK_MS;
    if (blink >= BLINK_MS) f->next_blink = now_ms + 2200 + pick(f, 2800);

    // A short wave when she appears, then her hand stays still.
    uint32_t frame = (now_ms - f->started) / 100;
    f->hand = frame < sizeof wave ? wave[frame] : 0;

    return mouth != f->mouth || eyes != f->eyes || hand != f->hand;
}
