#include "store.h"
#include <string.h>
#include "cJSON.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "store";
static nvs_handle_t nvs;

esp_err_t store_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND ||
        err == ESP_ERR_NVS_CORRUPT_KEY_PART || err == ESP_ERR_NVS_WRONG_ENCRYPTION) {
        ESP_LOGW(TAG, "settings unreadable (%s), starting fresh", esp_err_to_name(err));
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "erase");
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "nvs");
    return nvs_open("sheila", NVS_READWRITE, &nvs);
}

bool store_backend(backend_t *out)
{
    static char text[4096];
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "backend");
    if (!part || esp_partition_read(part, 0, text, sizeof text) != ESP_OK) return false;
    text[sizeof text - 1] = 0;
    cJSON *json = cJSON_Parse(text);
    struct { const char *name; char *to; size_t size; } fields[] = {
        {"Region", out->region, sizeof out->region},
        {"UserPoolId", out->pool_id, sizeof out->pool_id},
        {"DeviceClientId", out->client_id, sizeof out->client_id},
        {"WebSocketUrl", out->ws_url, sizeof out->ws_url},
    };
    bool ok = json != NULL;
    for (int i = 0; ok && i < 4; i++) {
        const char *value = cJSON_GetStringValue(cJSON_GetObjectItem(json, fields[i].name));
        ok = value && strlcpy(fields[i].to, value, fields[i].size) < fields[i].size;
    }
    cJSON_Delete(json);
    return ok && strchr(out->pool_id, '_');
}

bool store_get(const char *key, char *out, size_t size)
{
    if (nvs_get_str(nvs, key, out, &size) == ESP_OK && out[0]) return true;
    out[0] = 0;
    return false;
}

void store_set(const char *key, const char *value)
{
    if (value) ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_str(nvs, key, value));
    else nvs_erase_key(nvs, key);
    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_commit(nvs));
}

int store_get_int(const char *key, int fallback)
{
    int32_t value;
    return nvs_get_i32(nvs, key, &value) == ESP_OK ? value : fallback;
}

void store_set_int(const char *key, int value)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_i32(nvs, key, value));
    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_commit(nvs));
}

bool store_get_blob(const char *key, void *out, size_t size)
{
    size_t got = size;
    return nvs_get_blob(nvs, key, out, &got) == ESP_OK && got == size;
}

void store_set_blob(const char *key, const void *value, size_t size)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_blob(nvs, key, value, size));
    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_commit(nvs));
}

void store_erase_all(void)
{
    nvs_erase_all(nvs);
    nvs_commit(nvs);
}
