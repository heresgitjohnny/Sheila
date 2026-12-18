// Works out how Sheila's face should look while she talks. Plain C, so it can be tested on a computer.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t started, next_mouth, next_blink;
    int peak, mouth, eyes, hand;  // the last three are picture numbers in sheila_art.h
    uint32_t random;
} face_t;

int face_loudness(const int16_t *samples, size_t count);

void face_start(face_t *f, uint32_t now_ms);
bool face_step(face_t *f, uint32_t now_ms, int loudness);  // true if the picture changed
