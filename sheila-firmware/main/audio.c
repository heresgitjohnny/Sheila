#include "audio.h"
#include "board.h"
#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "face.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

#define RATE 16000
#define PIN_MCLK GPIO_NUM_7
#define PIN_BCLK GPIO_NUM_15
#define PIN_WS   GPIO_NUM_46
#define PIN_DIN  GPIO_NUM_6
#define PIN_DOUT GPIO_NUM_45
#define MIC_GAIN_DB 30
#define PLAY_CHUNK  640  // 20 ms
#define LAG         3    // chunks: sound waits about 90 ms in the driver, and a picture takes about 30 to show

static const char *TAG = "audio";
static esp_codec_dev_handle_t speaker, mics;
static StreamBufferHandle_t captured, queued;
static volatile int loudness[8];
static volatile unsigned chunks;
static volatile bool capturing, capture_idle = true, discard, writing;

static void mic_task(void *arg)
{
    void *chunk = heap_caps_malloc(AUDIO_CHUNK, MALLOC_CAP_INTERNAL);
    ESP_ERROR_CHECK(chunk ? ESP_OK : ESP_ERR_NO_MEM);
    for (;;) {
        if (esp_codec_dev_read(mics, chunk, AUDIO_CHUNK) != ESP_CODEC_DEV_OK) {
            vTaskDelay(pdMS_TO_TICKS(100));
        } else if (capturing) {
            capture_idle = false;
            xStreamBufferSend(captured, chunk, AUDIO_CHUNK, 0);
        }
        if (!capturing) capture_idle = true;
    }
}

static void play_task(void *arg)
{
    static int16_t chunk[PLAY_CHUNK / 2];
    for (;;) {
        size_t n = xStreamBufferReceive(queued, chunk, sizeof chunk, pdMS_TO_TICKS(50));
        if (n == 0 || discard) {
            writing = false;
            for (int i = 0; i < 8; i++) loudness[i] = 0;
            continue;
        }
        writing = true;
        loudness[(chunks + 1) % 8] = face_loudness(chunk, n / 2);
        chunks++;
        esp_codec_dev_write(speaker, chunk, n & ~1u);
    }
}

static void codec_init(void)
{
    i2s_chan_handle_t tx, rx;
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.auto_clear = true;
    ESP_ERROR_CHECK(i2s_new_channel(&channel, &tx, &rx));
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx, &(i2s_std_config_t){
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = PIN_MCLK, .bclk = PIN_BCLK, .ws = PIN_WS, .dout = PIN_DOUT, .din = I2S_GPIO_UNUSED},
    }));
    // The microphone chip sends four slots. Slot 0 is a microphone.
    ESP_ERROR_CHECK(i2s_channel_init_tdm_mode(rx, &(i2s_tdm_config_t){
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO,
            I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3),
        .gpio_cfg = {.mclk = PIN_MCLK, .bclk = PIN_BCLK, .ws = PIN_WS, .dout = I2S_GPIO_UNUSED, .din = PIN_DIN},
    }));
    ESP_ERROR_CHECK(i2s_channel_enable(tx));
    ESP_ERROR_CHECK(i2s_channel_enable(rx));

    const audio_codec_data_if_t *data = audio_codec_new_i2s_data(
        &(audio_codec_i2s_cfg_t){.port = I2S_NUM_0, .tx_handle = tx, .rx_handle = rx});
    const audio_codec_gpio_if_t *gpio = audio_codec_new_gpio();

    const audio_codec_ctrl_if_t *out_control = audio_codec_new_i2c_ctrl(
        &(audio_codec_i2c_cfg_t){.addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = board_i2c()});
    const audio_codec_if_t *out_codec = es8311_codec_new(&(es8311_codec_cfg_t){
        .ctrl_if = out_control, .gpio_if = gpio, .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = -1, .use_mclk = true,
        .hw_gain = {.pa_voltage = 5.0, .codec_dac_voltage = 3.3},
    });
    const audio_codec_ctrl_if_t *in_control = audio_codec_new_i2c_ctrl(
        &(audio_codec_i2c_cfg_t){.addr = ES7210_CODEC_DEFAULT_ADDR, .bus_handle = board_i2c()});
    const audio_codec_if_t *in_codec = es7210_codec_new(&(es7210_codec_cfg_t){
        .ctrl_if = in_control,
        .mic_selected = ES7120_SEL_MIC1 | ES7120_SEL_MIC2 | ES7120_SEL_MIC3 | ES7120_SEL_MIC4,
    });
    if (!out_codec || !in_codec) {
        ESP_LOGE(TAG, "audio chips not answering (speaker %d, microphones %d)", !!out_codec, !!in_codec);
        return;
    }
    speaker = esp_codec_dev_new(&(esp_codec_dev_cfg_t){
        .dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = out_codec, .data_if = data});
    mics = esp_codec_dev_new(&(esp_codec_dev_cfg_t){
        .dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = in_codec, .data_if = data});

    int err = esp_codec_dev_open(mics, &(esp_codec_dev_sample_info_t){
        .bits_per_sample = 16, .channel = 4, .channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0),
        .sample_rate = RATE});
    if (err) ESP_LOGE(TAG, "microphones failed to open: %d", err);
    esp_codec_dev_set_in_channel_gain(mics, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0), MIC_GAIN_DB);
    err = esp_codec_dev_open(speaker, &(esp_codec_dev_sample_info_t){
        .bits_per_sample = 16, .channel = 1, .sample_rate = RATE});
    if (err) ESP_LOGE(TAG, "speaker failed to open: %d", err);
}

void audio_init(int volume)
{
    captured = xStreamBufferCreateWithCaps(15 * 10 * AUDIO_CHUNK, 1, MALLOC_CAP_SPIRAM);
    queued = xStreamBufferCreateWithCaps(90 * 10 * AUDIO_CHUNK, 1, MALLOC_CAP_SPIRAM);
    ESP_ERROR_CHECK(captured && queued ? ESP_OK : ESP_ERR_NO_MEM);
    codec_init();
    if (!speaker || !mics) return;
    audio_volume(volume);
    xTaskCreatePinnedToCore(mic_task, "mic", 4096, NULL, 10, NULL, 0);
    xTaskCreatePinnedToCore(play_task, "play", 4096, NULL, 10, NULL, 0);
}

void audio_volume(int percent)
{
    if (speaker) esp_codec_dev_set_out_vol(speaker, percent);
}

void audio_mic_start(void)
{
    uint8_t junk[256];
    while (xStreamBufferReceive(captured, junk, sizeof junk, 0)) { }
    capturing = true;
}

size_t audio_mic_read(void *out, size_t size) { return xStreamBufferReceive(captured, out, size, 0); }

void audio_mic_stop(void)
{
    vTaskDelay(pdMS_TO_TICKS(100));  // catch the end of the last word
    capturing = false;
    for (int i = 0; i < 20 && !capture_idle; i++) vTaskDelay(pdMS_TO_TICKS(10));
}

void audio_play(const void *pcm, size_t size)
{
    const uint8_t *from = pcm;
    while (size && !discard && speaker) {
        size_t n = xStreamBufferSend(queued, from, size, pdMS_TO_TICKS(50));
        from += n;
        size -= n;
    }
}

void audio_play_stop(void) { discard = true; }

void audio_play_allow(void)
{
    while (speaker && !xStreamBufferIsEmpty(queued)) vTaskDelay(pdMS_TO_TICKS(5));
    discard = false;
}

bool audio_playing(void) { return writing || !xStreamBufferIsEmpty(queued); }

int audio_loudness(void) { return loudness[(chunks - LAG) % 8]; }
