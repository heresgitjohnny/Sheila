// 16 kHz mono 16-bit audio: microphones in, speaker out.
#pragma once
#include <stdbool.h>
#include <stddef.h>

#define AUDIO_CHUNK 3200  // 100 ms

void audio_init(int volume);
void audio_volume(int percent);

void audio_mic_start(void);
size_t audio_mic_read(void *out, size_t size);  // what has been captured so far, without waiting
void audio_mic_stop(void);                      // the rest can still be read afterwards

void audio_play(const void *pcm, size_t size);  // waits if over a minute is queued
void audio_play_stop(void);                     // silence now, and ignore audio until allowed again
void audio_play_allow(void);
bool audio_playing(void);
int audio_loudness(void);                       // of what is coming out of the speaker right now
