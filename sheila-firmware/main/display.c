#include "display.h"
#include <math.h>
#include "board.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "store.h"

// x = m[0] rx + m[1] ry + m[2], y = m[3] rx + m[4] ry + m[5]
static float matrix[6];
static bool calibrated, flipped;
static volatile bool asleep, light_pending = true;

static uint32_t tick_ms(void) { return esp_timer_get_time() / 1000; }

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    // LVGL draws the changed parts straight into one full-size buffer.
    // The panel can only be written from the top, so send the whole frame.
    if (lv_display_flush_is_last(display) && !asleep) {
        board_lcd_draw((const uint16_t *)pixels, flipped);
        if (light_pending) {  // keep the light off until there is something to see
            light_pending = false;
            board_backlight(true);
        }
    }
    lv_display_flush_ready(display);
}

static void read_touch(lv_indev_t *indev, lv_indev_data_t *data)
{
    int rx, ry;
    data->state = LV_INDEV_STATE_RELEASED;
    if (!calibrated || asleep || !board_touch_read(&rx, &ry)) return;
    float x = matrix[0] * rx + matrix[1] * ry + matrix[2];
    float y = matrix[3] * rx + matrix[4] * ry + matrix[5];
    if (flipped) {
        x = DISPLAY_W - 1 - x;
        y = DISPLAY_H - 1 - y;
    }
    data->point.x = LV_CLAMP(0, (int)x, DISPLAY_W - 1);
    data->point.y = LV_CLAMP(0, (int)y, DISPLAY_H - 1);
    data->state = LV_INDEV_STATE_PRESSED;
}

static void task(void *arg)
{
    for (;;) {
        uint32_t wait = lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(LV_CLAMP(5, wait, 30)));
    }
}

void display_init(void)
{
    flipped = store_get_int("flip", 0);
    calibrated = store_get_blob("touch", matrix, sizeof matrix);

    lv_init();
    lv_tick_set_cb(tick_ms);
    size_t size = DISPLAY_W * DISPLAY_H * 2;
    void *buffer = heap_caps_aligned_alloc(64, size, MALLOC_CAP_SPIRAM);
    ESP_ERROR_CHECK(buffer ? ESP_OK : ESP_ERR_NO_MEM);
    lv_display_t *display = lv_display_create(DISPLAY_W, DISPLAY_H);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, buffer, NULL, size, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(display, flush);
    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, read_touch);
    xTaskCreatePinnedToCore(task, "display", 10 * 1024, NULL, 3, NULL, 1);
}

static void redraw(void)
{
    lv_lock();
    lv_obj_invalidate(lv_screen_active());
    lv_unlock();
}

void display_flip(void)
{
    flipped = !flipped;
    store_set_int("flip", flipped);
    redraw();
}

void display_sleep(bool sleep)
{
    if (sleep == asleep) return;
    if (sleep) {
        asleep = true;
        board_backlight(false);
    } else {
        light_pending = true;
        asleep = false;
        redraw();
    }
}

bool display_asleep(void) { return asleep; }
bool display_calibrated(void) { return calibrated; }
bool display_raw_touch(int *x, int *y) { return board_touch_read(x, y); }

bool display_calibrate(const int raw[3][2], const int shown[3][2])
{
    // Solve for the line-up between the touch layer and the screen from three points.
    float ax = raw[1][0] - raw[0][0], ay = raw[1][1] - raw[0][1];
    float bx = raw[2][0] - raw[0][0], by = raw[2][1] - raw[0][1];
    float det = ax * by - bx * ay;
    if (fabsf(det) < 2000) return false;  // the points are too close together or in a line
    float m[6];
    for (int i = 0; i < 2; i++) {
        float s0 = shown[0][i], s1 = shown[1][i] - s0, s2 = shown[2][i] - s0;
        if (flipped) {  // store the mapping for the unflipped picture
            s0 = (i ? DISPLAY_H : DISPLAY_W) - 1 - s0;
            s1 = -s1;
            s2 = -s2;
        }
        m[3 * i] = (s1 * by - s2 * ay) / det;
        m[3 * i + 1] = (s2 * ax - s1 * bx) / det;
        m[3 * i + 2] = s0 - m[3 * i] * raw[0][0] - m[3 * i + 1] * raw[0][1];
    }
    lv_lock();
    for (int i = 0; i < 6; i++) matrix[i] = m[i];
    calibrated = true;
    lv_unlock();
    store_set_blob("touch", m, sizeof m);
    return true;
}
