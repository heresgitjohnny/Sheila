#pragma once
#include <stddef.h>
#include <stdint.h>

// The display fonts cover ASCII. This replaces curly quotes, dashes and accented
// letters with plain ones and drops anything else. out is always terminated.
void text_to_ascii(const char *utf8, char *out, size_t size);

// 44-byte header for 16 kHz mono 16-bit audio.
#define WAV_HEADER 44
void wav_header(uint8_t header[WAV_HEADER], uint32_t pcm_bytes);
