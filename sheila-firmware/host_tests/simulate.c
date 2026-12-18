// Runs main/app.c against a simulated user, board and Sheila service. Time runs 20 times faster.
#include "shim.h"
#include <assert.h>
#include <stdarg.h>
#include <time.h>
#include <unistd.h>
#include "audio.h"
#include "board.h"
#include "cognito.h"
#include "display.h"
#include "net.h"
#include "session.h"
#include "text.h"
#include "ui.h"
#undef ESP_LOGI

#define SPEED 20
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char journal[200000];

// Everything the program does is written to a journal, which the script below reads.
static void note(const char *format, ...)
{
    char line[600];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    pthread_mutex_lock(&lock);
    if (getenv("SHOW")) printf("  %s\n", line);
    assert(strlen(journal) + strlen(line) + 2 < sizeof journal);
    strcat(journal, line);
    strcat(journal, "\n");
    pthread_mutex_unlock(&lock);
}

// --- ESP-IDF -----------------------------------------------------------------------------
static int64_t skipped;
int64_t esp_timer_get_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (t.tv_sec * 1000000LL + t.tv_nsec / 1000) * SPEED + skipped;
}
void vTaskDelay(int ms) { struct timespec t = {ms / SPEED / 1000, (ms * 1000000LL / SPEED) % 1000000000LL}; nanosleep(&t, NULL); }
struct queue { pthread_mutex_t m; char *data; size_t size; int length, count, head; };
QueueHandle_t xQueueCreate(int length, size_t size)
{
    QueueHandle_t q = calloc(1, sizeof *q);
    pthread_mutex_init(&q->m, NULL);
    q->data = malloc(length * size);
    q->length = length;
    q->size = size;
    return q;
}
static int queue_try(QueueHandle_t q, const void *in, void *out)
{
    pthread_mutex_lock(&q->m);
    int ok = in ? q->count < q->length : q->count > 0;
    if (ok && in) memcpy(q->data + (q->head + q->count++) % q->length * q->size, in, q->size);
    if (ok && out) { memcpy(out, q->data + q->head * q->size, q->size); q->head = (q->head + 1) % q->length; q->count--; }
    pthread_mutex_unlock(&q->m);
    return ok;
}
static int queue_wait(QueueHandle_t q, const void *in, void *out, int timeout)
{
    int64_t end = esp_timer_get_time() + timeout * 1000LL;
    for (;;) {
        if (queue_try(q, in, out)) return pdTRUE;
        if (esp_timer_get_time() >= end) return 0;
        vTaskDelay(5);
    }
}
int xQueueSend(QueueHandle_t q, const void *item, int timeout) { return queue_wait(q, item, NULL, timeout); }
int xQueueReceive(QueueHandle_t q, void *item, int timeout) { return queue_wait(q, NULL, item, timeout); }
typedef struct { void (*f)(void *); void *arg; } start_t;
static void *run_task(void *p) { start_t s = *(start_t *)p; free(p); s.f(s.arg); return NULL; }
int xTaskCreate(void (*f)(void *), const char *name, int stack, void *arg, int priority, TaskHandle_t *handle)
{
    pthread_t t;
    start_t *s = malloc(sizeof *s);
    *s = (start_t){f, arg};
    pthread_create(&t, NULL, run_task, s);
    pthread_detach(t);
    return pdPASS;
}
void esp_restart(void) { note("restart"); pthread_exit(NULL); }
size_t strlcpy(char *to, const char *from, size_t size)
{
    size_t n = strlen(from);
    if (size) { size_t c = n < size ? n : size - 1; memcpy(to, from, c); to[c] = 0; }
    return n;
}
void mbedtls_platform_zeroize(void *p, size_t n) { memset(p, 0, n); }

// --- board, display, storage, network ------------------------------------------------------
static volatile bool boot, pwr, finger, calibrated, sleeping, flipped;
static volatile int finger_x, finger_y;
void board_init(void) { }
void board_hold_power(void) { note("hold power"); }
bool board_button_pressed(board_button_t b) { return b == BUTTON_BOOT ? boot : pwr; }
void board_backlight(bool on) { note("light %d", on); }
void board_power_off(void) { note("power off"); }
void display_init(void) { }
void display_flip(void) { flipped = !flipped; note("flip"); }
void display_sleep(bool s) { sleeping = s; note("sleep %d", s); }
bool display_calibrated(void) { return calibrated; }
bool display_raw_touch(int *x, int *y) { *x = finger_x; *y = finger_y; return finger; }
bool display_calibrate(const int raw[3][2], const int shown[3][2]) { calibrated = true; note("calibrated %d,%d", raw[2][0], raw[2][1]); return true; }

static struct { char key[16], value[200]; } settings_list[10];
static char *slot(const char *key, bool make)
{
    for (int i = 0; i < 10; i++) if (!strcmp(settings_list[i].key, key)) return settings_list[i].value;
    for (int i = 0; make && i < 10; i++) if (!settings_list[i].key[0]) { strcpy(settings_list[i].key, key); return settings_list[i].value; }
    return NULL;
}
esp_err_t store_init(void) { return 0; }
bool store_backend(backend_t *b) { strcpy(b->ws_url, "wss://x"); return true; }
bool store_get(const char *k, char *out, size_t size) { char *v = slot(k, false); strlcpy(out, v ? v : "", size); return out[0]; }
void store_set(const char *k, const char *v) { strcpy(slot(k, true), v ? v : ""); note("store %s=%s", k, v ? v : "(none)"); }
int store_get_int(const char *k, int fallback) { return fallback; }
void store_set_int(const char *k, int v) { note("store %s=%d", k, v); }
void store_erase_all(void) { memset(settings_list, 0, sizeof settings_list); note("erased"); }

static bool online;
void net_init(void) { }
int net_scan(char names[NET_SCAN_MAX][33]) { strcpy(names[0], "Home"); strcpy(names[1], "Cafe"); return 2; }
bool net_connect(const char *n, const char *p, int t) { online = !strcmp(p, "right"); note("wifi %s %s", n, p); return online; }
bool net_up(void) { return online; }
bool net_clock(int t) { return true; }
int net_http(const char *method, const char *url, const char *const h[][2], int hc, const void *body, size_t size, char **reply, size_t *reply_size, size_t max)
{
    note("http %s %s %zu", method, url, size);
    if (!strcmp(method, "PUT")) assert(!memcmp(body, "RIFF", 4) && size > 44 + 48000);
    if (reply) { *reply = strdup("\x89PNG"); *reply_size = 4; }
    return 200;
}

// --- Cognito: wrong password once, wrong code once, three enrolment clips ---------------------
static int voice_rounds;
static void voice_step(cognito_t *c, int step)
{
    c->next = COGNITO_VOICE;
    c->enrol = true;
    c->step = step;
    c->steps = 3;
    strcpy(c->digits, "12345678");
    free(c->upload_url);
    c->upload_url = strdup("https://upload");
}
cognito_result_t cognito_password(cognito_t *c, const char *u, const char *p)
{
    note("password %s %s", u, p);
    if (strcmp(p, "secret")) { strcpy(c->error, "Incorrect username or password."); return COGNITO_REFUSED; }
    c->next = COGNITO_CODE;
    return COGNITO_OK;
}
cognito_result_t cognito_code(cognito_t *c, const char *code)
{
    note("code %s", code);
    c->wrong_code = strcmp(code, "123456");
    if (c->wrong_code) return COGNITO_REFUSED;
    voice_step(c, 1);
    return COGNITO_OK;
}
cognito_result_t cognito_voice_done(cognito_t *c)
{
    c->checking = voice_rounds++ % 2 == 0;  // "still checking" once for each clip
    if (c->checking) return COGNITO_OK;
    if (c->step < 3) { voice_step(c, c->step + 1); return COGNITO_OK; }
    c->next = COGNITO_DONE;
    c->access = strdup("token1");
    c->refresh = strdup("refresh1");
    return COGNITO_OK;
}
cognito_result_t cognito_refresh(cognito_t *c, const char *refresh)
{
    note("refresh %s", refresh);
    c->access = strdup("token2");
    return COGNITO_OK;
}
void cognito_free(cognito_t *c) { free(c->session); free(c->upload_url); free(c->access); free(c->refresh); }

// --- audio ---------------------------------------------------------------------------------
static volatile bool mic, playing;
static int64_t mic_at;
static size_t mic_taken, mic_total;
void audio_init(int v) { }
void audio_volume(int p) { note("volume %d", p); }
void audio_mic_start(void) { assert(!mic); mic = true; mic_at = esp_timer_get_time(); mic_taken = 0; note("mic on"); }
size_t audio_mic_read(void *out, size_t size)
{
    size_t have = mic ? (esp_timer_get_time() - mic_at) / 1000 * 32 : mic_total;
    size_t n = have - mic_taken < size ? have - mic_taken : size;
    n &= ~1;
    memset(out, 1, n);
    mic_taken += n;
    return n;
}
void audio_mic_stop(void) { assert(mic); mic_total = (esp_timer_get_time() - mic_at) / 1000 * 32; mic = false; note("mic off"); }
void audio_play(const void *p, size_t n) { }
void audio_play_stop(void) { playing = false; }
void audio_play_allow(void) { }
bool audio_playing(void) { return playing; }
int audio_loudness(void) { return 0; }

// --- the Sheila service -----------------------------------------------------------------------
static session_callback_t server;
static size_t heard;
static void say(const char *json) { cJSON *j = cJSON_Parse(json); assert(j); server(j, 0); }
bool session_open(const char *url, const char *token, session_callback_t cb) { note("connect %s", token); server = cb; heard = 0; return true; }
bool session_send(const char *type, const char *key)
{
    note("send %s %s", type, key ? key : "");
    if (!strcmp(type, "audio_start")) heard = 0;
    if (!strcmp(type, "audio_stop")) note("heard %d tenths", (int)(heard / 3200));
    return true;
}
bool session_send_audio(const void *p, size_t n) { heard += n; return true; }
void session_close(void) { note("disconnect"); }

// --- screens -----------------------------------------------------------------------------------
static ui_callback_t tell;
void ui_init(ui_callback_t cb, int (*loudness)(void)) { tell = cb; loudness(); }
void ui_message(const char *t, const char *d, const char *b) { note("screen message: %s | %s | %s", t, d ? d : "", b ? b : ""); }
void ui_target(int x, int y, const char *t) { note("screen target %d", x); }
void ui_list(const char *t, const char *const *rows, int n, bool b) { note("screen list: %s (%d)", t, n); }
void ui_entry(const char *t, ui_entry_t type, const char *i, bool b) { note("screen typing: %s [%s]", t, i); }
void ui_digits(const char *t, const char *d) { note("screen digits: %s %s", t, d); }
void ui_models(const ui_model_t *m, int n) { note("screen models %d", n); }
void ui_logo(int i, const uint8_t *p, size_t n) { note("logo %d", i); }
void ui_chat(const ui_model_t *m, const char *g) { note("screen chat %s", m->name); }
void ui_chat_you(const char *t) { note("you: %s", t); }
void ui_chat_answer(const char *t) { note("sheila: %s", t); }
void ui_state(ui_state_t s) { static const char *n[] = {"ready", "listening", "thinking", "speaking", "busy"}; note("state %s", n[s]); }
void ui_toast(const char *t) { note("toast: %s", t); }

// --- the script ---------------------------------------------------------------------------------
static size_t read_to;
static void expect(const char *what)  // waits for this to appear in the journal, after the last match
{
    for (int i = 0; i < 1500; i++) {
        pthread_mutex_lock(&lock);
        char *at = strstr(journal + read_to, what);
        if (at) read_to = at - journal + strlen(what);
        pthread_mutex_unlock(&lock);
        if (at) return;
        usleep(2000);
    }
    printf("FAILED waiting for \"%s\". Since the last match:\n%s\n", what, journal + read_to);
    exit(1);
}
static void never(const char *what)
{
    usleep(60000);
    if (strstr(journal + read_to, what)) { printf("FAILED: \"%s\" should not have happened\n%s\n", what, journal + read_to); exit(1); }
}
static void ui(ui_event_type_t type, int index, const char *text)
{
    ui_event_t e = {.type = type, .index = index};
    if (text) strcpy(e.text, text);
    usleep(5000);
    tell(&e);
}
static void hold(volatile bool *button, int ms) { *button = true; vTaskDelay(ms); *button = false; vTaskDelay(100); }
static void touch_at(int x, int y) { finger_x = x; finger_y = y; finger = true; usleep(30000); finger = false; usleep(20000); }

void app_main(void);
int main(void)
{
    pwr = true;  // still held from switching on
    app_main();
    expect("hold power");

    puts("first use");
    expect("screen target 40");
    hold(&boot, 200);
    expect("flip");
    pwr = false;
    touch_at(600, 20);
    expect("screen target 600");
    touch_at(30, 20);
    expect("screen target 320");
    touch_at(320, 150);
    expect("calibrated 320,150");
    expect("screen list: Choose your Wi-Fi");
    ui(UI_PICK, 1, NULL);
    expect("screen typing: Cafe");
    ui(UI_BACK, 0, NULL);
    expect("screen list");
    ui(UI_PICK, 0, NULL);
    expect("screen typing: Home");
    ui(UI_TEXT, 0, "wrong");
    expect("Couldn't connect");
    ui(UI_OK, 0, NULL);
    expect("screen list");
    ui(UI_PICK, 0, NULL);
    ui(UI_TEXT, 0, "right");
    expect("store wifi_pass=right");

    puts("sign-in, with a wrong password and a wrong code");
    expect("screen typing: Your user name []");
    ui(UI_TEXT, 0, "john");
    expect("screen typing: Password");
    ui(UI_TEXT, 0, "oops");
    expect("Sign-in failed | Incorrect username");
    ui(UI_OK, 0, NULL);
    expect("screen typing: Your user name");
    ui(UI_TEXT, 0, "john");
    ui(UI_TEXT, 0, "secret");
    expect("screen typing: Authenticator code");
    ui(UI_TEXT, 0, "000000");
    expect("That code didn't work");
    ui(UI_OK, 0, NULL);
    expect("screen typing: Authenticator code");
    ui(UI_TEXT, 0, "123456");

    puts("voice enrolment by holding, by tapping, and on screen");
    expect("screen digits: Teach Sheila your voice: 1 of 3 12345678");
    hold(&boot, 900);
    expect("toast: Too short");
    hold(&boot, 4000);
    expect("http PUT https://upload");
    expect("2 of 3");
    hold(&boot, 150);
    expect("state listening");
    vTaskDelay(3000);
    hold(&boot, 150);
    expect("http PUT");
    expect("3 of 3");
    ui(UI_TALK_DOWN, 0, NULL);
    vTaskDelay(3000);
    ui(UI_TALK_UP, 0, NULL);
    expect("http PUT");
    expect("store refresh=refresh1");

    puts("conversation");
    expect("connect token1");
    say("{\"type\":\"models\",\"models\":[{\"key\":\"a\",\"vendor\":\"V\",\"name\":\"Model A\",\"routing\":\"AU\",\"logo_url\":\"https://logo\"},"
        "{\"key\":\"b\",\"vendor\":\"W\",\"name\":\"Model B\",\"routing\":\"Global\",\"logo_url\":null}]}");
    expect("screen models 2");
    expect("logo 0");
    hold(&boot, 1000);  // nothing to talk to yet
    never("mic on");
    ui(UI_PICK, 1, NULL);
    expect("send select_model b");
    expect("screen chat Model B");
    say("{\"type\":\"prompt\",\"text\":\"G'day\"}");
    say("{\"type\":\"turn_end\"}");
    hold(&boot, 3000);
    expect("mic on");
    expect("send audio_start");
    expect("state listening");
    expect("mic off");
    expect("send audio_stop");
    expect("heard ");
    int tenths = atoi(journal + read_to);
    if (tenths < 27 || tenths > 36) { printf("FAILED: sent %d tenths of a second of a 3 second question\n", tenths); return 1; }
    expect("state thinking");
    say("{\"type\":\"transcript\",\"text\":\"what is\",\"final\":false}");
    expect("you: what is");
    say("{\"type\":\"question\",\"text\":\"What is the capital?\"}");
    playing = true;
    expect("state speaking");
    say("{\"type\":\"answer_text\",\"text\":\"It\\u2019s Canberra.\"}");
    expect("sheila: It's Canberra.");

    puts("she stays on screen between sentences, then leaves");
    playing = false;
    vTaskDelay(700);
    playing = true;
    never("state ");
    playing = false;  // a long wait for the next sentence
    expect("state thinking");
    playing = true;
    expect("state speaking");
    say("{\"type\":\"turn_end\"}");
    playing = false;
    expect("state ready");
    hold(&boot, 1000);
    expect("state thinking");
    say("{\"type\":\"question\",\"text\":\"And the population?\"}");
    playing = true;
    expect("state speaking");

    puts("interrupting her, by tapping PWR");
    hold(&pwr, 200);
    expect("mic on");
    expect("state listening");
    assert(!playing);
    vTaskDelay(1500);
    hold(&pwr, 200);
    expect("send audio_stop");
    say("{\"type\":\"error\",\"code\":\"no_speech\",\"message\":\"I didn't catch that.\"}");
    say("{\"type\":\"turn_end\"}");
    expect("toast: I didn't catch that.");
    expect("state ready");

    puts("a stuck button stops at 58 seconds");
    boot = true;
    expect("mic on");
    expect("send audio_stop");
    boot = false;
    expect("heard ");
    tenths = atoi(journal + read_to);
    if (tenths < 570 || tenths > 600) { printf("FAILED: %d tenths\n", tenths); return 1; }
    say("{\"type\":\"turn_end\"}");
    usleep(50000);
    never("mic on");

    puts("volume, back, settings");
    ui(UI_VOLUME, 1, NULL);
    expect("volume 80");
    ui(UI_BACK, 0, NULL);
    expect("send cancel");
    expect("screen models");
    ui(UI_SETTINGS, 0, NULL);
    expect("screen list: Settings");
    ui(UI_PICK, 2, NULL);
    expect("flip");
    ui(UI_BACK, 0, NULL);
    expect("screen models");
    never("disconnect");

    puts("five idle minutes, then waking with a touch and a voice check");
    skipped += 301LL * 1000000;
    expect("disconnect");
    expect("sleep 1");
    touch_at(300, 80);
    expect("sleep 0");
    expect("refresh refresh1");
    expect("connect token2");
    say("{\"type\":\"voice_challenge\",\"digits\":\"87654321\",\"attempt\":1,\"attempts\":3}");
    expect("screen digits: Check it's you 87654321");
    hold(&boot, 3500);
    expect("send audio_start");
    expect("send audio_stop");
    say("{\"type\":\"voice_result\",\"ok\":false}");
    say("{\"type\":\"voice_challenge\",\"digits\":\"13572468\",\"attempt\":2,\"attempts\":3}");
    expect("Try 2 of 3 13572468");
    server(NULL, 0);  // the Wi-Fi drops while she waits
    expect("disconnect");
    expect("screen message:");
    ui(UI_OK, 0, NULL);
    expect("connect token2");

    puts("service refuses the voice, so a full sign-in is needed");
    say("{\"type\":\"error\",\"code\":\"voice\",\"message\":\"I couldn't match your voice.\"}");
    expect("store refresh=(none)");
    expect("Please sign in again | I couldn't match your voice.");
    ui(UI_OK, 0, NULL);
    expect("screen typing: Your user name [john]");

    puts("switching off: power goes only once PWR is let go");
    pwr = true;
    vTaskDelay(2600);
    expect("Turning off | Let go of the button.");
    vTaskDelay(1500);
    never("power off");
    pwr = false;
    expect("light 0");
    expect("power off");
    expect("restart");
    puts("app: ok");
    return 0;
}
