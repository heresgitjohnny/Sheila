// Draws every screen to PNG files using the same code as the device.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "lvgl.h"
#include "ui.h"

static uint16_t frame[640 * 172];
static uint32_t ms;
static ui_event_t last;
static int touch_x = -1, touch_y;
static uint32_t tick(void) { return ms; }
static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *p) { lv_display_flush_ready(d); }
static int loud;
static int loudness(void) { return loud; }
static void on_event(const ui_event_t *e) { last = *e; }
static void touch(lv_indev_t *i, lv_indev_data_t *d)
{
    d->state = touch_x >= 0 ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    d->point = (lv_point_t){touch_x < 0 ? 0 : touch_x, touch_y};
}
static void run(int time) { for (int i = 0; i < time; i += 10) { ms += 10; lv_timer_handler(); } }
static void save(const char *name)
{
    run(400);
    char path[64];
    snprintf(path, sizeof path, "%s.ppm", name);
    FILE *f = fopen(path, "wb");
    fprintf(f, "P6 640 172 255\n");
    for (int i = 0; i < 640 * 172; i++) {
        uint16_t c = frame[i];
        uint8_t rgb[3] = {(c >> 11) << 3, (c >> 5 & 63) << 2, (c & 31) << 3};
        fwrite(rgb, 3, 1, f);
    }
    fclose(f);
}
static void tap(int x, int y) { memset(&last, 0xff, sizeof last); touch_x = x; touch_y = y; run(100); touch_x = -1; run(100); }
static void check(const char *what, int type, int index)
{
    int ok = (int)last.type == type && (index == -99 || last.index == index);
    printf("%s: %s\n", what, ok ? "ok" : "FAILED");
    if (!ok) { printf("  got type %d index %d\n", last.type, last.index); exit(1); }
}

int main(int argc, char **argv)
{
    lv_init();
    lv_tick_set_cb(tick);
    lv_display_t *d = lv_display_create(640, 172);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(d, frame, NULL, sizeof frame, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(d, flush);
    lv_indev_t *i = lv_indev_create();
    lv_indev_set_type(i, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(i, touch);
    ui_init(on_event, loudness);

    ui_target(40, 30, "Tap the middle of the yellow ring (1 of 3)\nScreen upside down? Press the BOOT button.");
    save("01_target");
    const char *wifi[] = {"Home", "Home-Guest-Network-With-A-Long-Name", "Telstra5F21", "Optus_B818", "Neighbour", "Look again"};
    ui_list("Choose your Wi-Fi (2.4 GHz)", wifi, 6, false);
    save("02_wifi");
    tap(480, 80);
    check("pick second row", UI_PICK, 1);
    ui_entry("Home", UI_TYPE_PASSWORD, "", true);
    run(100);
    tap(30, 60); tap(100, 60);
    save("03_password");
    tap(20, 20);
    check("back from typing", UI_BACK, 0);
    ui_entry("Authenticator code", UI_TYPE_CODE, "", true);
    run(100);
    int x[] = {50, 160, 265, 50, 160, 265}, y[] = {80, 80, 80, 140, 140, 140};
    for (int n = 0; n < 6; n++) tap(x[n], y[n]);
    save("04_code");
    tap(590, 140);
    check("enter code", UI_TEXT, -99);
    printf("typed %s\n", last.text);
    if (strcmp(last.text, "123678")) return 1;
    ui_message("Time to sign in again", "It's been a while, or you were signed out.", "Sign in");
    save("05_message");
    tap(550, 86);
    check("message button", UI_OK, 0);
    ui_digits("Teach Sheila your voice: 1 of 3", "32153158");
    save("06_digits");
    touch_x = 560; touch_y = 86; run(60);
    check("talk pressed", UI_TALK_DOWN, 0);
    touch_x = -1; run(60);
    check("talk released", UI_TALK_UP, 0);
    ui_model_t models[] = {
        {"claude-haiku", "Anthropic", "Claude Haiku 5.5", "AU"}, {"claude-sonnet", "Anthropic", "Claude Sonnet 5.5", "AU"},
        {"mistral-large", "Mistral AI", "Mistral Large 3", "AU"}, {"nova-lite", "Amazon", "Nova 2 Lite", "Global"},
        {"gpt-luna", "OpenAI", "GPT-5.6 Luna", "Global"}};
    ui_models(models, 5);
    FILE *f = fopen(argv[1], "rb");
    uint8_t *png = malloc(100000);
    size_t size = fread(png, 1, 100000, f);
    ui_logo(2, png, size);
    ui_logo(3, (const uint8_t *)"not a png file at all, sorry", 28);
    save("07_models");
    tap(250, 110);
    check("pick second model", UI_PICK, 1);
    tap(606, 20);
    check("settings", UI_SETTINGS, 0);
    ui_chat(&models[0], "G'day, I'm Sheila. You're talking to Claude Haiku 5.5. What would you like to know?");
    save("08_chat");
    tap(30, 95);
    check("volume up", UI_VOLUME, 1);
    tap(30, 145);
    check("volume down", UI_VOLUME, -1);
    ui_state(UI_LISTENING);
    ui_chat_you("What's the best time of year to visit the Pinnacles and how long does the");
    save("09_listening");
    ui_chat_you("What's the best time of year to visit the Pinnacles and how long does the drive take from Perth?");
    ui_chat_answer("Spring is the pick, roughly August to October, when the days are mild and the wildflowers are out. ");
    ui_chat_answer("From Perth it's about a two hour drive north along Indian Ocean Drive. ");
    ui_chat_answer("Try to be there for sunset, because the light on the pillars is beautiful.");
    ui_state(UI_SPEAKING);
    ui_toast("Volume 80%");
    save("10_speaking");
    run(2600);  // the message goes away, and she finishes waving
    static uint16_t smile[640 * 172];
    memcpy(smile, frame, sizeof frame);
    int moved = 0;
    for (int n = 0; n < 40; n++) {
        loud = n % 4 * 1500;
        run(80);
        for (int y = 58; y < 92 && !moved; y++) moved = memcmp(&frame[y * 640 + 546], &smile[y * 640 + 546], 34 * 2) != 0;
    }
    printf("mouth moves with her voice: %s\n", moved ? "ok" : "FAILED");
    if (!moved) return 1;
    save("11_mouth");
    loud = 0;
    touch_x = 490; touch_y = 100; run(60);  // her hand, well to the left of the Talk button
    check("press Sheila to interrupt", UI_TALK_DOWN, 0);
    ui_state(UI_LISTENING);
    run(100);
    save("12_interrupted");
    touch_x = -1; run(60);
    check("let go", UI_TALK_UP, 0);
    ui_state(UI_SPEAKING);
    for (int n = 0; n < 3000; n++) { ui_chat_answer("long answer "); }  // must not overflow
    for (int n = 0; n < 30; n++) { ui_models(models, 5); run(30); ui_chat(&models[1], "Hi"); ui_chat_you("x"); run(30); }
    run(3000);
    puts("screens: ok");
}
