// Checks the parts that don't need the board. run.sh builds and runs this.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "face.h"
#include "srp.h"
#include "talk.h"
#include "text.h"

static void test_talk(void)
{
    talk_t t = {0};
    // hold
    assert(talk_down(&t, 0) == TALK_START && talk_up(&t, 2000) == TALK_STOP);
    // tap, speak, tap
    assert(talk_down(&t, 3000) == TALK_START && talk_up(&t, 3100) == TALK_NONE && t.listening);
    assert(talk_down(&t, 6000) == TALK_STOP && talk_up(&t, 9000) == TALK_NONE && !t.listening);
    // and it starts cleanly again
    assert(talk_down(&t, 9500) == TALK_START && talk_up(&t, 12000) == TALK_STOP);
    // the PWR button only reports taps, and can be mixed with the others
    assert(talk_tap(&t) == TALK_START && talk_tap(&t) == TALK_STOP);
    assert(talk_tap(&t) == TALK_START && talk_down(&t, 20000) == TALK_STOP && talk_up(&t, 20050) == TALK_NONE);
    assert(talk_down(&t, 21000) == TALK_START && talk_up(&t, 22000) == TALK_STOP);
    // a release with no press, such as after the screen changed
    t = (talk_t){0};
    assert(talk_up(&t, 1) == TALK_NONE && !t.listening);
}

static void expect(const char *in, const char *want)
{
    char out[64];
    text_to_ascii(in, out, sizeof out);
    if (strcmp(out, want)) { printf("got \"%s\", wanted \"%s\"\n", out, want); assert(0); }
}

static void test_text(void)
{
    expect("It’s 30° — “hot”…", "It's 30 deg  -  \"hot\"...");
    expect("Café in Nōumea \U0001F998!", "Cafe in Numea !");
    expect("line\nbreak\ttab", "line\nbreaktab");
    expect("bad \xE2\x80", "bad ");
    char small[4];
    text_to_ascii("ab…", small, sizeof small);
    assert(!strcmp(small, "ab"));
}

static void test_face(void)
{
    int16_t tone[320], loudest[2] = {-32768, 32767};
    for (int i = 0; i < 320; i++) tone[i] = i % 2 ? 3000 : -3000;
    assert(face_loudness(tone, 320) == 3000 && face_loudness(tone, 0) == 0 && face_loudness(loudest, 2) == 32767);

    for (uint32_t start = 5000; ; start = UINT32_MAX - 3000) {  // the second time, the clock wraps around
        face_t f;
        int mouths[5] = {0}, blinks = 0, changes = 0;
        face_start(&f, start);
        for (int ms = 0; ms < 20000; ms += 40) {  // syllables, with a pause every 2 seconds
            bool pause = ms % 2000 > 1600;
            int was = f.eyes;
            changes += face_step(&f, start + ms, pause ? 0 : 400 + (ms / 80 % 4) * 1200);
            assert(f.mouth >= 0 && f.mouth < 5 && f.eyes >= 0 && f.eyes < 2 && f.hand >= 0 && f.hand < 4);
            if (ms % 2000 > 1800) assert(f.mouth == 0);  // closed in silence
            if (ms > 1700) assert(f.hand == 0);          // one wave only
            mouths[f.mouth]++;
            blinks += f.eyes && !was;
        }
        for (int i = 0; i < 5; i++) assert(mouths[i] > 5);
        assert(blinks >= 3 && blinks <= 10 && changes > 100);
        if (start != 5000) break;
    }
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "wav")) {  // writes a one-second WAV
        uint8_t header[WAV_HEADER], silence[32000] = {0};
        wav_header(header, sizeof silence);
        fwrite(header, 1, sizeof header, stdout);
        fwrite(silence, 1, sizeof silence, stdout);
        return 0;
    }
    if (argc > 1) {  // srp: a, then srp_sign's arguments
        srp_t srp;
        uint8_t a[128];
        char A[SRP_HEX], signature[64];
        for (int i = 0; i < 128; i++) { unsigned b; sscanf(argv[1] + 2 * i, "%2x", &b); a[i] = b; }
        assert(srp_begin(&srp, a, A) == 0);
        assert(srp_sign(&srp, argv[2], argv[3], argv[4], argv[5], argv[6], argv[7], argv[8], signature) == 0);
        printf("%s %s\n", A, signature);
        srp_free(&srp);
        return 0;
    }
    test_talk();
    test_text();
    test_face();
    puts("talk, text and face: ok");
}
