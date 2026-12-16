#include "session.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_websocket_client.h"

#define TEXT_MAX (64 * 1024)

static const char *TAG = "session";
static esp_websocket_client_handle_t client;
static session_callback_t callback;
static char *text;
static size_t text_length;
static uint8_t kind;      // 1 text, 2 audio
static bool ended;

static void finish(int status)
{
    if (ended) return;
    ended = true;
    callback(NULL, status);
}

static void on_text(void)
{
    text[text_length] = 0;
    cJSON *json = cJSON_Parse(text);
    text_length = 0;
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItem(json, "type"));
    if (!type) {
        cJSON_Delete(json);
        return;
    }
    // After an interruption, audio from the old answer can still be on its way.
    // These messages mark the start of something new, so audio counts again.
    // This has to happen here, in step with the audio frames.
    if (!strcmp(type, "question") || !strcmp(type, "prompt")) audio_play_allow();
    callback(json, 0);
}

static void on_data(const esp_websocket_event_data_t *d)
{
    if (d->op_code == 1 || d->op_code == 2) kind = d->op_code;
    else if (d->op_code != 0) return;  // ping, pong or close
    if (kind == 2) {
        audio_play(d->data_ptr, d->data_len);
        return;
    }
    if (text_length + d->data_len > TEXT_MAX) text_length = 0;
    else memcpy(text + text_length, d->data_ptr, d->data_len), text_length += d->data_len;
    if (d->fin && d->payload_offset + d->data_len >= d->payload_len) on_text();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_websocket_event_data_t *d = data;
    switch (id) {
    case WEBSOCKET_EVENT_DATA:
        on_data(d);
        break;
    case WEBSOCKET_EVENT_ERROR:
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_FINISH:
        ESP_LOGI(TAG, "connection ended, event %d, HTTP %d", (int)id, d ? d->error_handle.esp_ws_handshake_status_code : 0);
        finish(d ? d->error_handle.esp_ws_handshake_status_code : 0);
        break;
    default:
        break;
    }
}

bool session_open(const char *url, const char *token, session_callback_t cb)
{
    static const char format[] = "Authorization: Bearer %s\r\n"
        "X-Amzn-Bedrock-AgentCore-Runtime-Session-Id: sheila-%08lx%08lx%08lx%08lx\r\n";
    size_t size = sizeof format + strlen(token) + 64;
    char *headers = malloc(size);
    if (!text) text = heap_caps_malloc(TEXT_MAX + 1, MALLOC_CAP_SPIRAM);
    if (!headers || !text) {
        free(headers);
        return false;
    }
    snprintf(headers, size, format, token, (unsigned long)esp_random(), (unsigned long)esp_random(),
             (unsigned long)esp_random(), (unsigned long)esp_random());
    callback = cb;
    text_length = kind = 0;
    ended = false;
    client = esp_websocket_client_init(&(esp_websocket_client_config_t){
        .uri = url,
        .headers = headers,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_reconnect = true,
        .buffer_size = 8192,
        .task_stack = 8192,
        .network_timeout_ms = 30000,  // the service can take a while to start
        .ping_interval_sec = 20,
    });
    free(headers);
    if (!client) return false;
    esp_websocket_register_events(client, WEBSOCKET_EVENT_ANY, on_event, NULL);
    return esp_websocket_client_start(client) == ESP_OK;
}

bool session_send(const char *type, const char *key)
{
    char message[128];
    int n = key ? snprintf(message, sizeof message, "{\"type\":\"%s\",\"key\":\"%s\"}", type, key)
                : snprintf(message, sizeof message, "{\"type\":\"%s\"}", type);
    return client && n < (int)sizeof message &&
           esp_websocket_client_send_text(client, message, n, pdMS_TO_TICKS(5000)) == n;
}

bool session_send_audio(const void *pcm, size_t size)
{
    return client && esp_websocket_client_send_bin(client, pcm, size, pdMS_TO_TICKS(5000)) == (int)size;
}

void session_close(void)
{
    if (!client) return;
    ended = true;         // no more callbacks
    audio_play_stop();    // frees the network task if it is waiting to queue audio
    if (esp_websocket_client_is_connected(client)) esp_websocket_client_close(client, pdMS_TO_TICKS(2000));
    esp_websocket_client_destroy(client);
    client = NULL;
}
