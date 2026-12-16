#include "text.h"
#include <string.h>

static const char LATIN1[] =  // U+00C0 to U+00FF
    "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPs"
    "aaaaaaaceeeeiiiidnooooo/ouuuuypy";

static const char *replacement(uint32_t c, char one[2])
{
    if (c >= 0xC0 && c <= 0xFF) {
        one[0] = LATIN1[c - 0xC0];
        return one;
    }
    switch (c) {
    case 0x00A0: case 0x2002: case 0x2003: case 0x2009: case 0x202F: return " ";
    case 0x2018: case 0x2019: case 0x02BC: return "'";
    case 0x201C: case 0x201D: return "\"";
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2212: return "-";
    case 0x2014: return " - ";
    case 0x2022: return "*";
    case 0x2026: return "...";
    case 0x00B0: return " deg";
    case 0x00B2: return "2";
    case 0x00B3: return "3";
    case 0x00BD: return "1/2";
    case 0x00D7: return "x";
    case 0x00A3: return "GBP ";
    case 0x20AC: return "EUR ";
    default: return "";
    }
}

void text_to_ascii(const char *utf8, char *out, size_t size)
{
    const uint8_t *s = (const uint8_t *)utf8;
    size_t n = 0;
    if (size == 0) return;
    while (*s) {
        uint32_t c = *s++;
        char one[2] = {0};
        const char *add = one;
        if (c < 0x80) {
            if (c >= 0x20 || c == '\n') one[0] = (char)c;
        } else {
            int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            c &= 0x3F >> more;
            while (more-- > 0 && (*s & 0xC0) == 0x80) c = c << 6 | (*s++ & 0x3F);
            add = replacement(c, one);
        }
        size_t len = strlen(add);
        if (n + len >= size) break;
        memcpy(out + n, add, len);
        n += len;
    }
    out[n] = 0;
}

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++) p[i] = v >> (8 * i);
}

void wav_header(uint8_t h[WAV_HEADER], uint32_t pcm_bytes)
{
    memcpy(h, "RIFF....WAVEfmt ", 16);
    put32(h + 4, 36 + pcm_bytes);
    put32(h + 16, 16);
    memcpy(h + 20, "\1\0\1\0", 4);  // PCM, mono
    put32(h + 24, 16000);
    put32(h + 28, 32000);
    memcpy(h + 32, "\2\0\20\0data", 8);  // 2-byte frames, 16 bits
    put32(h + 40, pcm_bytes);
}
