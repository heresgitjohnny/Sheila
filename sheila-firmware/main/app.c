// Start here. One task runs the whole journey in order:
// touch set-up, Wi-Fi, sign-in, then conversations.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio.h"
#include "board.h"
#include "cognito.h"
#include "display.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include "net.h"
#include "session.h"
#include "store.h"
#include "talk.h"
#include "text.h"
#include "ui.h"

#define IDLE_MS (5 * 60 * 1000)       // then disconnect and turn the screen off
#define QUESTION_MS (58 * 1000)       // the service stops listening at 60 seconds
#define SECOND 32000                  // bytes of audio
#define CLIP_MIN (3 * SECOND / 2)     // the voice check refuses anything shorter
#define CLIP_MAX (11 * SECOND)
#define MODELS_MAX 16

static const char *TAG = "app";

typedef enum { EV_NONE, EV_UI, EV_TALK_DOWN, EV_TALK_UP, EV_TALK_TAP, EV_SERVER, EV_CLOSED } event_kind_t;
typedef struct {
    event_kind_t kind;
    int status;
    int64_t at;
    cJSON *json;
    ui_event_t ui;
} event_t;

static QueueHandle_t events;
static backend_t backend;
static talk_t talk;
static uint8_t *clip;  // WAV header, then up to CLIP_MAX of audio
static int volume;
static volatile int64_t last_activity;
static bool in_call;  // connected to Sheila, so the screen stays on

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
static int clamp(int percent) { return percent < 0 ? 0 : percent > 100 ? 100 : percent; }

// --- events --------------------------------------------------------------------------

static void post(event_t *event)
{
    event->at = now_ms();
    if (xQueueSend(events, event, pdMS_TO_TICKS(1000)) != pdTRUE) cJSON_Delete(event->json);
}

static void on_ui(const ui_event_t *ui)
{
    event_t event = {.kind = EV_UI, .ui = *ui};
    if (ui->type == UI_TALK_DOWN) event.kind = EV_TALK_DOWN;
    if (ui->type == UI_TALK_UP) event.kind = EV_TALK_UP;
    post(&event);
}

static void on_server(cJSON *json, int status)
{
    event_t event = {.kind = json ? EV_SERVER : EV_CLOSED, .json = json, .status = status};
    post(&event);
}

// BOOT talks: hold it while speaking, or tap to start and tap to stop.
// PWR does the same with a tap. Holding PWR for two seconds turns the board off,
// or restarts it if it is on USB power. It goes off when PWR is let go, because on battery
// the button itself keeps the power on while it is held.
static void button_task(void *arg)
{
    bool boot = false, pwr = false, armed = false, off = false;
    int boot_count = 0, pwr_count = 0;
    int64_t pwr_since = 0;
    for (;; vTaskDelay(pdMS_TO_TICKS(10))) {
        bool b = board_button_pressed(BUTTON_BOOT), p = board_button_pressed(BUTTON_PWR);
        boot_count = b == boot ? 0 : boot_count + 1;
        pwr_count = p == pwr ? 0 : pwr_count + 1;
        if (boot_count >= 3) {  // steady for 30 ms
            boot = b;
            boot_count = 0;
            post(&(event_t){.kind = boot ? EV_TALK_DOWN : EV_TALK_UP});
        }
        if (pwr_count >= 3) {
            pwr = p;
            pwr_count = 0;
            if (pwr) pwr_since = now_ms();
            else if (armed && !off && now_ms() - pwr_since < 800) post(&(event_t){.kind = EV_TALK_TAP});
            off = false;
        }
        if (!p && !pwr) armed = true;  // ignore the press that switched the board on
        if (armed && pwr && !off && now_ms() - pwr_since > 2000) {
            off = true;
            ui_message("Turning off", "Let go of the button.", NULL);
            while (board_button_pressed(BUTTON_PWR)) vTaskDelay(pdMS_TO_TICKS(20));
            board_backlight(false);
            board_power_off();
            esp_restart();  // still running, so it's on USB
        }
    }
}

static void drain_events(void)
{
    event_t event;
    while (xQueueReceive(events, &event, 0) == pdTRUE) cJSON_Delete(event.json);
    talk = (talk_t){0};
}

// Turns the screen off until a button or the screen is pressed. That press does nothing else.
static void nap(void)
{
    int x, y;
    display_sleep(true);
    for (bool pressed = false; !pressed;) {
        event_t event = {0};
        xQueueReceive(events, &event, pdMS_TO_TICKS(50));
        cJSON_Delete(event.json);
        pressed = event.kind == EV_TALK_DOWN || event.kind == EV_TALK_TAP || display_raw_touch(&x, &y);
    }
    while (display_raw_touch(&x, &y)) vTaskDelay(pdMS_TO_TICKS(30));
    display_sleep(false);
    drain_events();
    last_activity = now_ms();
}

static bool idle(void) { return now_ms() - last_activity > IDLE_MS; }

static event_t wait_event(int timeout_ms)
{
    event_t event = {0};
    if (xQueueReceive(events, &event, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        if (idle() && !in_call) nap();
        return (event_t){0};
    }
    if (event.kind != EV_SERVER && event.kind != EV_CLOSED) last_activity = now_ms();
    return event;
}

static talk_action_t talk_action(const event_t *event)
{
    switch (event->kind) {
    case EV_TALK_DOWN: return talk_down(&talk, event->at);
    case EV_TALK_UP: return talk_up(&talk, event->at);
    case EV_TALK_TAP: return talk_tap(&talk);
    default: return TALK_NONE;
    }
}

// Waits for a choice on the current screen. Physical buttons do nothing here.
static ui_event_t wait_ui(void)
{
    for (;;) {
        event_t event = wait_event(1000);
        if (event.kind == EV_UI) return event.ui;
        cJSON_Delete(event.json);
        talk = (talk_t){0};
    }
}

static void message_wait(const char *title, const char *detail, const char *button)
{
    ui_message(title, detail, button);
    while (wait_ui().type != UI_OK) { }
}

// Asks for text. Returns false if the user goes back.
static bool ask(const char *title, ui_entry_t type, const char *initial, bool back, char *out, size_t size)
{
    ui_entry(title, type, initial, back);
    for (;;) {
        ui_event_t event = wait_ui();
        if (event.type == UI_BACK) return false;
        if (event.type != UI_TEXT) continue;
        strlcpy(out, event.text, size);
        mbedtls_platform_zeroize(&event, sizeof event);
        return true;
    }
}

// --- set-up ----------------------------------------------------------------------------

static void calibrate(void)
{
    static const int spots[3][2] = {{40, 30}, {600, 30}, {320, 142}};
    int raw[3][2];
    for (;;) {
        for (int i = 0; i < 3; i++) {
            char text[120];
            snprintf(text, sizeof text, "Tap the middle of the yellow ring (%d of 3)%s", i + 1,
                     i == 0 ? "\nScreen upside down? Press the BOOT button." : "");
            ui_target(spots[i][0], spots[i][1], text);
            int steady = 0, x = 0, y = 0, none = 0;
            while (steady < 4) {
                event_t event = wait_event(20);
                if (event.kind == EV_TALK_DOWN && i == 0) display_flip();
                int tx, ty;
                if (!display_raw_touch(&tx, &ty)) { steady = 0; continue; }
                steady = steady && abs(tx - x) < 12 && abs(ty - y) < 12 ? steady + 1 : 1;
                x = tx;
                y = ty;
            }
            raw[i][0] = x;
            raw[i][1] = y;
            while (none < 5) {  // wait for the finger to lift
                int tx, ty;
                none = display_raw_touch(&tx, &ty) ? 0 : none + 1;
                vTaskDelay(pdMS_TO_TICKS(20));
            }
        }
        ESP_LOGI(TAG, "touch points (%d,%d) (%d,%d) (%d,%d)",
                 raw[0][0], raw[0][1], raw[1][0], raw[1][1], raw[2][0], raw[2][1]);
        if (display_calibrate(raw, spots)) break;
        ui_message("Let's try that again", "Tap the middle of each ring.", NULL);
        vTaskDelay(pdMS_TO_TICKS(1500));
    }
    drain_events();
}

static void choose_wifi(void)
{
    static char names[NET_SCAN_MAX][33];
    const char *rows[NET_SCAN_MAX + 1];
    char password[65];
    for (;;) {
        ui_message("Looking for Wi-Fi...", NULL, NULL);
        int count = net_scan(names);
        for (int i = 0; i < count; i++) rows[i] = names[i];
        rows[count] = "Look again";
        ui_list("Choose your Wi-Fi (2.4 GHz)", rows, count + 1, false);
        ui_event_t event = wait_ui();
        if (event.type != UI_PICK || event.index >= count) continue;
        const char *name = names[event.index];
        if (!ask(name, UI_TYPE_PASSWORD, "", true, password, sizeof password)) continue;
        ui_message("Connecting...", name, NULL);
        if (net_connect(name, password, 20000)) {
            store_set("wifi", name);
            store_set("wifi_pass", password);
            mbedtls_platform_zeroize(password, sizeof password);
            return;
        }
        message_wait("Couldn't connect", "Check the Wi-Fi password and try again.", "Try again");
    }
}

static void ensure_wifi(void)
{
    char name[33], password[65];
    while (!net_up()) {
        if (!store_get("wifi", name, sizeof name)) {
            choose_wifi();
            break;
        }
        store_get("wifi_pass", password, sizeof password);
        ui_message("Connecting...", name, NULL);
        if (net_connect(name, password, 20000)) break;
        const char *rows[] = {"Try again", "Choose another Wi-Fi"};
        ui_list("Can't connect to your Wi-Fi", rows, 2, false);
        if (wait_ui().index == 1) choose_wifi();
    }
    mbedtls_platform_zeroize(password, sizeof password);
    if (!net_clock(0)) ui_message("Setting the clock...", NULL, NULL);
    while (!net_clock(15000))
        message_wait("No internet", "The Wi-Fi is connected, but the internet isn't answering.", "Try again");
}

// --- sign-in ---------------------------------------------------------------------------

// Records while the user reads the digits. Returns the number of audio bytes after the
// header in clip, or 0 if the connection ended or nobody is there.
static size_t record_digits(const char *title, const char *digits)
{
    ui_digits(title, digits);
    talk = (talk_t){0};
    for (;;) {
        event_t event = wait_event(1000);
        if (event.kind == EV_CLOSED || (in_call && idle())) return 0;
        cJSON_Delete(event.json);
        if (talk_action(&event) != TALK_START) continue;
        size_t size = 0;
        audio_play_stop();
        audio_mic_start();
        ui_state(UI_LISTENING);
        for (bool stop = false; !stop && size < CLIP_MAX;) {
            event = wait_event(50);
            if (event.kind == EV_CLOSED) {
                audio_mic_stop();
                return 0;
            }
            cJSON_Delete(event.json);
            stop = talk_action(&event) == TALK_STOP;
            size += audio_mic_read(clip + WAV_HEADER + size, CLIP_MAX - size);
        }
        audio_mic_stop();
        size += audio_mic_read(clip + WAV_HEADER + size, CLIP_MAX - size);
        talk = (talk_t){0};
        if (size >= CLIP_MIN) {
            ui_state(UI_BUSY);
            return size;
        }
        ui_state(UI_READY);
        ui_toast("Too short. Keep holding until you've read them all.");
    }
}

static bool upload_clip(const char *url, size_t size)
{
    static const char *const headers[][2] = {{"Content-Type", "audio/wav"}};
    wav_header(clip, size);
    for (int attempt = 0; attempt < 3; attempt++) {
        int status = net_http("PUT", url, headers, 1, clip, WAV_HEADER + size, NULL, NULL, 4096);
        if (status == 200) return true;
        ESP_LOGW(TAG, "upload: HTTP %d", status);
        if (status >= 400 && status < 500) return false;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    return false;
}

// Returns an access token to free, or NULL to start again.
static char *full_sign_in(void)
{
    char user[64], password[100], code[8], title[64];
    cognito_t c = {.backend = &backend};
    cognito_result_t result;
    char *access = NULL;

    store_get("user", user, sizeof user);
    if (!ask("Your user name", UI_TYPE_TEXT, user, false, user, sizeof user)) return NULL;
    if (!ask("Password", UI_TYPE_PASSWORD, "", true, password, sizeof password)) return NULL;
    ui_message("Signing in...", NULL, NULL);
    result = cognito_password(&c, user, password);
    mbedtls_platform_zeroize(password, sizeof password);
    if (result == COGNITO_OK) store_set("user", user);

    while (result == COGNITO_OK && c.next != COGNITO_DONE) {
        if (c.next == COGNITO_CODE) {
            if (!ask("Authenticator code", UI_TYPE_CODE, "", true, code, sizeof code)) goto done;
            ui_message("Checking...", NULL, NULL);
            result = cognito_code(&c, code);
            if (result == COGNITO_REFUSED && c.wrong_code) {
                message_wait("That code didn't work", "Wait for the next code in your app, then try again.", "Try again");
                result = COGNITO_OK;
            }
        } else {
            if (c.checking) {
                vTaskDelay(pdMS_TO_TICKS(500));
            } else {
                if (c.enrol) snprintf(title, sizeof title, "Teach Sheila your voice: %d of %d", c.step, c.steps);
                else strlcpy(title, "Check your voice", sizeof title);
                size_t size = record_digits(title, c.digits);
                if (!c.upload_url || !upload_clip(c.upload_url, size)) {
                    result = COGNITO_OFFLINE;
                    break;
                }
            }
            result = cognito_voice_done(&c);
        }
    }
    if (result == COGNITO_OK) {
        if (c.refresh) store_set("refresh", c.refresh);
        access = c.access;
        c.access = NULL;
        ui_message("Signed in", NULL, NULL);
    } else {
        message_wait(result == COGNITO_OFFLINE ? "Couldn't reach the sign-in service" : "Sign-in failed",
                     result == COGNITO_OFFLINE ? "Check the internet connection and try again." : c.error, "Try again");
    }
done:
    cognito_free(&c);
    return access;
}

static char *get_access(void)
{
    static char refresh[4000];  // the most that one stored value can hold
    for (;;) {
        ensure_wifi();
        if (!store_get("refresh", refresh, sizeof refresh)) {
            char *access = full_sign_in();
            if (access) return access;
            continue;
        }
        ui_message("G'day", "Connecting to Sheila...", NULL);
        cognito_t c = {.backend = &backend};
        cognito_result_t result = cognito_refresh(&c, refresh);
        mbedtls_platform_zeroize(refresh, sizeof refresh);
        char *access = c.access;
        c.access = NULL;
        cognito_free(&c);
        if (result == COGNITO_OK) return access;
        if (result == COGNITO_REFUSED) {
            store_set("refresh", NULL);
            message_wait("Time to sign in again", "It's been a while, or you were signed out.", "Sign in");
        } else {
            message_wait("Couldn't reach the sign-in service", "Check the internet connection and try again.", "Try again");
        }
    }
}

// --- settings ----------------------------------------------------------------------------

static void settings(void)
{
    static const char *const rows[] = {
        "Change Wi-Fi", "Sign out", "Turn the screen around", "Line up the touch screen", "Erase everything"};
    for (;;) {
        ui_list("Settings", rows, 5, true);
        ui_event_t event = wait_ui();
        if (event.type == UI_BACK) return;
        if (event.type != UI_PICK) continue;
        if (event.index == 0) store_set("wifi", NULL);
        if (event.index == 1) store_set("refresh", NULL);
        if (event.index == 2) { display_flip(); continue; }
        if (event.index == 3) { calibrate(); continue; }
        if (event.index == 4) {
            static const char *const sure[] = {"Keep everything", "Erase everything"};
            ui_list("Erase the Wi-Fi, sign-in and screen set-up?", sure, 2, true);
            event = wait_ui();
            if (event.type != UI_PICK || event.index != 1) continue;
            store_erase_all();
        }
        esp_restart();
    }
}

// --- conversation ---------------------------------------------------------------------------

typedef struct { int index; char *url; } logo_job_t;
static volatile bool logos_stop;
static TaskHandle_t logo_task_handle;

static void logo_task(void *arg)
{
    logo_job_t *jobs = arg;
    for (logo_job_t *job = jobs; job->url; job++) {
        char *png = NULL;
        size_t size = 0;
        if (!logos_stop && net_http("GET", job->url, NULL, 0, NULL, 0, &png, &size, 128 * 1024) == 200) {
            char *fitted = heap_caps_realloc(png, size, MALLOC_CAP_SPIRAM);
            ui_logo(job->index, (uint8_t *)(fitted ? fitted : png), size);  // the screen keeps it
        } else {
            free(png);
        }
        free(job->url);
    }
    free(jobs);
    logo_task_handle = NULL;
    vTaskDelete(NULL);
}

static void fetch_logos(ui_model_t *models, int count)
{
    static bool done;  // logos stay in memory, so fetch them once
    logo_job_t *jobs = calloc(count + 1, sizeof *jobs);
    int n = 0;
    for (int i = 0; i < count; i++) {
        if (models[i].logo_url && !done && jobs) jobs[n++] = (logo_job_t){i, models[i].logo_url};
        else free(models[i].logo_url);
        models[i].logo_url = NULL;
    }
    if (n == 0) {
        free(jobs);
        return;
    }
    done = true;
    logos_stop = false;
    if (xTaskCreate(logo_task, "logos", 8192, jobs, 2, &logo_task_handle) != pdPASS) ESP_LOGW(TAG, "no logos");
}

static void copy_text(const cJSON *json, const char *name, char *out, size_t size)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItem(json, name));
    text_to_ascii(value ? value : "", out, size);
}

static int read_models(const cJSON *json, ui_model_t models[MODELS_MAX])
{
    int count = 0;
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItem(json, "models")) {
        if (count == MODELS_MAX) break;
        ui_model_t *m = &models[count];
        copy_text(item, "key", m->key, sizeof m->key);
        copy_text(item, "vendor", m->vendor, sizeof m->vendor);
        copy_text(item, "name", m->name, sizeof m->name);
        copy_text(item, "routing", m->routing, sizeof m->routing);
        const char *url = cJSON_GetStringValue(cJSON_GetObjectItem(item, "logo_url"));
        m->logo_url = url ? strdup(url) : NULL;
        if (m->key[0]) count++;
    }
    return count;
}

// Sends whatever the microphone has captured. Returns false if the connection failed.
static bool send_captured(void)
{
    static uint8_t chunk[AUDIO_CHUNK];
    size_t n;
    while ((n = audio_mic_read(chunk, sizeof chunk)) > 0)
        if (!session_send_audio(chunk, n)) return false;
    return true;
}

static bool answer_voice_challenge(const cJSON *json)
{
    char digits[16], title[48];
    copy_text(json, "digits", digits, sizeof digits);
    int attempt = cJSON_GetNumberValue(cJSON_GetObjectItem(json, "attempt"));
    snprintf(title, sizeof title, attempt > 1 ? "That didn't match. Try %d of 3" : "Check it's you", attempt);
    size_t size = record_digits(title, digits);
    if (!size || !session_send("audio_start", NULL)) return false;
    for (size_t at = 0; at < size; at += AUDIO_CHUNK) {
        size_t n = size - at < AUDIO_CHUNK ? size - at : AUDIO_CHUNK;
        if (!session_send_audio(clip + WAV_HEADER + at, n)) return false;
    }
    return session_send("audio_stop", NULL);
}

typedef enum { SCREEN_WAIT, SCREEN_MODELS, SCREEN_CHAT } screen_t;

// One connection, from the voice check to when it ends.
static void converse(const char *access)
{
    static ui_model_t models[MODELS_MAX];
    static char text[4096];
    int count = 0;
    screen_t screen = SCREEN_WAIT;
    bool listening = false, server_busy = false;
    ui_state_t shown = UI_READY;
    int64_t listening_since = 0, spoke_at = 0;

    drain_events();
    ui_message("G'day", "Waking Sheila up...", NULL);
    if (!session_open(backend.ws_url, access, on_server)) {
        session_close();
        message_wait("Couldn't reach Sheila", "Check the internet connection and try again.", "Try again");
        return;
    }
    last_activity = now_ms();
    for (;;) {
        event_t event = wait_event(listening ? 40 : 100);
        bool failed = false;

        if (event.kind == EV_CLOSED) {
            if (listening) audio_mic_stop();
            session_close();
            in_call = false;
            if (event.status == 401 || event.status == 403)
                message_wait("Sheila refused the connection", "Sign in again from Settings if this keeps happening.", "Try again");
            else if (screen == SCREEN_WAIT)
                message_wait("Couldn't reach Sheila", "Check the internet connection and try again.", "Try again");
            else
                message_wait("The connection ended", "Sheila will check your voice when you reconnect.", "Reconnect");
            return;
        }

        if (event.kind == EV_SERVER) {
            const cJSON *json = event.json;
            const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(json, "type"));
            if (!strcmp(type, "voice_challenge")) {
                failed = !answer_voice_challenge(json);
                last_activity = now_ms();
            } else if (!strcmp(type, "models")) {
                count = read_models(json, models);
                ui_models(models, count);
                screen = SCREEN_MODELS;
                fetch_logos(models, count);
            } else if (!strcmp(type, "prompt")) {
                if (listening) audio_play_stop();  // the greeting crossed paths with a question
            } else if (!strcmp(type, "transcript") || !strcmp(type, "question")) {
                copy_text(json, "text", text, sizeof text);
                ui_chat_you(text);
            } else if (!strcmp(type, "answer_text")) {
                copy_text(json, "text", text, sizeof text);
                ui_chat_answer(text);
                last_activity = now_ms();
            } else if (!strcmp(type, "turn_end")) {
                server_busy = false;
            } else if (!strcmp(type, "error")) {
                const char *code = cJSON_GetStringValue(cJSON_GetObjectItem(json, "code"));
                copy_text(json, "message", text, sizeof text);
                ESP_LOGW(TAG, "server error %s", code ? code : "");
                bool sign_in = code && (!strcmp(code, "auth") || !strcmp(code, "voice"));
                if (sign_in || (code && (!strcmp(code, "locked") || !strcmp(code, "internal")))) {
                    cJSON_Delete(event.json);
                    if (listening) audio_mic_stop();
                    session_close();
                    in_call = false;
                    if (sign_in) store_set("refresh", NULL);
                    message_wait(sign_in ? "Please sign in again" : "Sheila had to stop", text, sign_in ? "Sign in" : "Try again");
                    return;
                }
                ui_toast(text);
            }
            cJSON_Delete(event.json);
        }

        if (screen == SCREEN_CHAT) {
            talk_action_t action = talk_action(&event);
            if (listening && now_ms() - listening_since > QUESTION_MS) {
                action = TALK_STOP;
                talk = (talk_t){.ignore_up = true};
            }
            if (action == TALK_START) {
                audio_play_stop();  // talking over Sheila interrupts her
                audio_mic_start();  // before sending, so the first word isn't lost
                failed |= !session_send("audio_start", NULL);
                listening = true;
                listening_since = now_ms();
                spoke_at = 0;
                ui_chat_you("");
            } else if (action == TALK_STOP && listening) {
                audio_mic_stop();
                failed |= !send_captured() || !session_send("audio_stop", NULL);
                listening = false;
                server_busy = true;
            }
            if (listening) {
                failed |= !send_captured();
                last_activity = now_ms();
            }
            if (event.kind == EV_UI && event.ui.type == UI_VOLUME) {
                volume = clamp(volume + event.ui.index * 10);
                audio_volume(volume);
                store_set_int("volume", volume);
                snprintf(text, sizeof text, "Volume %d%%", volume);
                ui_toast(text);
            } else if (event.kind == EV_UI && event.ui.type == UI_BACK) {
                if (listening) audio_mic_stop();
                listening = false;
                talk = (talk_t){0};
                audio_play_stop();
                failed |= !session_send("cancel", NULL);
                server_busy = false;
                ui_models(models, count);
                screen = SCREEN_MODELS;
            }
        } else if (screen == SCREEN_MODELS && event.kind == EV_UI) {
            if (event.ui.type == UI_SETTINGS) {
                settings();
                ui_models(models, count);
            }
            if (event.ui.type == UI_PICK && event.ui.index < count) {
                const ui_model_t *m = &models[event.ui.index];
                char greeting[160];
                snprintf(greeting, sizeof greeting,
                         "G'day, I'm Sheila. You're talking to %s. What would you like to know?", m->name);
                audio_play_stop();
                failed |= !session_send("select_model", m->key);
                ui_chat(m, greeting);
                talk = (talk_t){0};
                shown = UI_READY;
                server_busy = false;
                spoke_at = 0;
                screen = SCREEN_CHAT;
            }
        }

        if (screen == SCREEN_CHAT) {
            if (audio_playing()) last_activity = spoke_at = now_ms();
            // Sheila stays on screen through the short gaps between sentences.
            bool speaking = spoke_at && now_ms() - spoke_at < (server_busy ? 1500 : 300);
            ui_state_t state = listening ? UI_LISTENING : speaking ? UI_SPEAKING : server_busy ? UI_THINKING : UI_READY;
            if (state != shown) ui_state(shown = state);
        }
        if (failed) {
            ESP_LOGW(TAG, "sending failed");
            post(&(event_t){.kind = EV_CLOSED});
        }
        if (idle() && !listening) {
            session_close();
            nap();
            return;
        }
    }
}

static void app_task(void *arg)
{
    last_activity = now_ms();
    if (!display_calibrated()) calibrate();
    if (!store_backend(&backend))
        for (;;) message_wait("Not set up yet", "Run flash.py with your outputs.json file.", "OK");
    for (;;) {
        char *access = get_access();
        in_call = true;
        converse(access);
        in_call = false;
        mbedtls_platform_zeroize(access, strlen(access));
        free(access);
        ESP_LOGI(TAG, "free memory: %u internal, %u total", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)esp_get_free_heap_size());
    }
}

void app_main(void)
{
    board_hold_power();
    ESP_ERROR_CHECK(store_init());
    events = xQueueCreate(32, sizeof(event_t));
    board_init();
    display_init();
    ui_init(on_ui, audio_loudness);
    ui_message("G'day", NULL, NULL);
    clip = heap_caps_malloc(WAV_HEADER + CLIP_MAX, MALLOC_CAP_SPIRAM);
    ESP_ERROR_CHECK(events && clip ? ESP_OK : ESP_ERR_NO_MEM);
    volume = store_get_int("volume", 70);
    audio_init(volume);
    net_init();
    xTaskCreate(button_task, "buttons", 6144, NULL, 4, NULL);
    xTaskCreatePinnedToCore(app_task, "app", 16 * 1024, NULL, 4, NULL, 0);
}
