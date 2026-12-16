#include "net.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#define UP 1
#define FAILED 2

static const char *TAG = "net";
static EventGroupHandle_t events;
static volatile bool want_connection, trying;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(events, UP);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *why = data;
        ESP_LOGW(TAG, "Wi-Fi disconnected, reason %d", why->reason);
        xEventGroupClearBits(events, UP);
        bool refused = why->reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
                       why->reason == WIFI_REASON_HANDSHAKE_TIMEOUT || why->reason == WIFI_REASON_AUTH_FAIL;
        if (trying && refused) xEventGroupSetBits(events, FAILED);
        else if (want_connection) esp_wifi_connect();
    }
}

void net_init(void)
{
    events = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&config));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));  // store.c keeps the password, encrypted
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);  // steadier audio
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    ESP_ERROR_CHECK(esp_netif_sntp_init(&sntp));
}

int net_scan(char names[NET_SCAN_MAX][33])
{
    want_connection = false;
    esp_wifi_disconnect();
    if (esp_wifi_scan_start(NULL, true) != ESP_OK) return 0;
    uint16_t found = 40;
    wifi_ap_record_t *list = calloc(found, sizeof *list);
    int count = 0;
    if (list && esp_wifi_scan_get_ap_records(&found, list) == ESP_OK) {  // sorted by signal strength
        for (int i = 0; i < found && count < NET_SCAN_MAX; i++) {
            bool seen = list[i].ssid[0] == 0;
            for (int j = 0; j < count; j++) seen |= strcmp(names[j], (char *)list[i].ssid) == 0;
            if (!seen) strlcpy(names[count++], (char *)list[i].ssid, 33);
        }
    }
    free(list);
    return count;
}

bool net_connect(const char *name, const char *password, int timeout_ms)
{
    wifi_config_t config = {.sta = {.sae_pwe_h2e = WPA3_SAE_PWE_BOTH}};
    strlcpy((char *)config.sta.ssid, name, sizeof config.sta.ssid);
    strlcpy((char *)config.sta.password, password, sizeof config.sta.password);
    want_connection = false;
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(200));
    xEventGroupClearBits(events, UP | FAILED);
    if (esp_wifi_set_config(WIFI_IF_STA, &config) != ESP_OK) return false;
    want_connection = trying = true;
    esp_wifi_connect();
    EventBits_t bits = xEventGroupWaitBits(events, UP | FAILED, pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
    trying = false;
    if (!(bits & UP)) want_connection = false;
    return bits & UP;
}

bool net_up(void) { return xEventGroupGetBits(events) & UP; }

bool net_clock(int timeout_ms)
{
    for (int waited = 0; time(NULL) < 1760000000; waited += 250) {
        if (waited >= timeout_ms) return false;
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    return true;
}

int net_http(const char *method, const char *url, const char *const headers[][2], int header_count,
             const void *body, size_t body_size, char **reply, size_t *reply_size, size_t reply_max)
{
    int status = 0;
    size_t size = 0;
    char *text = heap_caps_malloc(reply_max + 1, MALLOC_CAP_SPIRAM);
    esp_http_client_handle_t http = esp_http_client_init(&(esp_http_client_config_t){
        .url = url,
        .method = !strcmp(method, "PUT") ? HTTP_METHOD_PUT : !strcmp(method, "POST") ? HTTP_METHOD_POST : HTTP_METHOD_GET,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 20000,
        .buffer_size = 4096,
        .buffer_size_tx = 4096,  // upload links are long
        .disable_auto_redirect = true,
    });
    if (!text || !http) goto done;
    for (int i = 0; i < header_count; i++) esp_http_client_set_header(http, headers[i][0], headers[i][1]);
    if (esp_http_client_open(http, body_size) != ESP_OK) goto done;
    for (size_t sent = 0; sent < body_size;) {
        int n = esp_http_client_write(http, (const char *)body + sent, body_size - sent > 4096 ? 4096 : body_size - sent);
        if (n <= 0) goto done;
        sent += n;
    }
    if (esp_http_client_fetch_headers(http) < 0) goto done;
    while (size < reply_max) {
        int n = esp_http_client_read(http, text + size, reply_max - size);
        if (n < 0) goto done;
        if (n == 0) break;
        size += n;
    }
    text[size] = 0;
    status = esp_http_client_get_status_code(http);
done:
    if (http) esp_http_client_cleanup(http);
    if (status == 0) ESP_LOGW(TAG, "no answer to %s request", method);
    if (status && reply) {
        *reply = text;
        if (reply_size) *reply_size = size;
    } else {
        free(text);
        if (reply) *reply = NULL;
    }
    return status;
}
