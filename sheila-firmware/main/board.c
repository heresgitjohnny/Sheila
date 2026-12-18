// V1 and V2 differ in two swapped pairs of pins:
//
//              backlight   I/O expander interrupt   LCD reset   LCD tearing signal
//   V1         GPIO8       GPIO42                   GPIO21      expander pin 5
//   V2         GPIO42      GPIO8                    expander 5  GPIO21
//
// This code works on both without knowing which it is on. It never drives any of
// these lines high, only pulls them low or lets them go. The backlight is on when
// its line is low, and pulling the (unused) interrupt line low does no harm.
// Resetting the screen pulls both reset candidates low before the panel's
// tearing signal has been turned on.
#include "board.h"
#include <string.h>
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define PIN_LCD_CS    GPIO_NUM_9
#define PIN_LCD_CLK   GPIO_NUM_10
#define PIN_LCD_D0    GPIO_NUM_11
#define PIN_LCD_D1    GPIO_NUM_12
#define PIN_LCD_D2    GPIO_NUM_13
#define PIN_LCD_D3    GPIO_NUM_14
#define PIN_LCD_RESET GPIO_NUM_21
#define PIN_LIGHT_V1  GPIO_NUM_8
#define PIN_LIGHT_V2  GPIO_NUM_42
#define PIN_TOUCH_SDA GPIO_NUM_17
#define PIN_TOUCH_SCL GPIO_NUM_18
#define PIN_SDA       GPIO_NUM_47
#define PIN_SCL       GPIO_NUM_48
#define PIN_BOOT      GPIO_NUM_0
#define PIN_PWR       GPIO_NUM_16

// TCA9554 I/O expander
#define EXPANDER_ADDR   0x20
#define EXPANDER_OUTPUT 1
#define EXPANDER_CONFIG 3
#define EX_LIGHT_ENABLE (1 << 1)
#define EX_LCD_RESET    (1 << 5)
#define EX_POWER_HOLD   (1 << 6)  // keeps the board on when it runs from the battery
#define EX_AMPLIFIER    (1 << 7)
#define EX_ON (EX_LIGHT_ENABLE | EX_POWER_HOLD | EX_AMPLIFIER)

#define TOUCH_ADDR 0x3B

#define CHUNK_ROWS 64
#define CHUNK_PIXELS (PANEL_W * CHUNK_ROWS)

static const char *TAG = "board";
static i2c_master_bus_handle_t i2c, touch_i2c;
static i2c_master_dev_handle_t expander, touch;
static esp_lcd_panel_io_handle_t lcd;
static SemaphoreHandle_t sent;
static uint16_t *chunk;

static esp_err_t expander_write(uint8_t reg, uint8_t value)
{
    return i2c_master_transmit(expander, (uint8_t[]){reg, value}, 2, 100);
}

static void pin_open_drain(gpio_num_t pin)
{
    gpio_set_level(pin, 1);  // released
    gpio_config(&(gpio_config_t){
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    });
}

static bool IRAM_ATTR on_sent(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(sent, &woken);
    return woken == pdTRUE;
}

static void lcd_command(uint8_t command, const void *data, size_t size)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(
        esp_lcd_panel_io_tx_param(lcd, 0x02 << 24 | command << 8, data, size));
}

static void lcd_reset(bool active)
{
    gpio_set_level(PIN_LCD_RESET, !active);
    // Active: expander pin 5 is an output at 0. Released: it is an input with a pull-up.
    ESP_ERROR_CHECK_WITHOUT_ABORT(expander_write(EXPANDER_OUTPUT, EX_ON));
    ESP_ERROR_CHECK_WITHOUT_ABORT(
        expander_write(EXPANDER_CONFIG, (uint8_t)~(EX_ON | (active ? EX_LCD_RESET : 0))));
}

static void lcd_init(void)
{
    sent = xSemaphoreCreateBinary();
    chunk = heap_caps_malloc(CHUNK_PIXELS * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_ERROR_CHECK(chunk && sent ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &(spi_bus_config_t){
        .sclk_io_num = PIN_LCD_CLK,
        .data0_io_num = PIN_LCD_D0,
        .data1_io_num = PIN_LCD_D1,
        .data2_io_num = PIN_LCD_D2,
        .data3_io_num = PIN_LCD_D3,
        .max_transfer_sz = CHUNK_PIXELS * 2,
    }, SPI_DMA_CH_AUTO));
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &(esp_lcd_panel_io_spi_config_t){
        .cs_gpio_num = PIN_LCD_CS,
        .dc_gpio_num = -1,
        .spi_mode = 3,
        .pclk_hz = 40 * 1000 * 1000,
        .trans_queue_depth = 10,
        .on_color_trans_done = on_sent,
        .lcd_cmd_bits = 32,
        .lcd_param_bits = 8,
        .flags.quad_mode = true,
    }, &lcd));

    lcd_reset(false);
    vTaskDelay(pdMS_TO_TICKS(30));
    lcd_reset(true);
    vTaskDelay(pdMS_TO_TICKS(250));
    lcd_reset(false);
    vTaskDelay(pdMS_TO_TICKS(30));
    lcd_command(0x11, NULL, 0);  // leave sleep
    vTaskDelay(pdMS_TO_TICKS(200));
    lcd_command(0x36, (uint8_t[]){0x00}, 1);  // orientation
    lcd_command(0x3A, (uint8_t[]){0x55}, 1);  // RGB565
    lcd_command(0x29, NULL, 0);  // display on
    vTaskDelay(pdMS_TO_TICKS(100));
}

// On battery, pressing PWR powers the board through the button itself. Setting expander pin 6
// (SYS_EN) keeps the power on after the button is let go, so this runs before anything slow.
void board_hold_power(void)
{
    if (expander) return;
    ESP_ERROR_CHECK(i2c_new_master_bus(&(i2c_master_bus_config_t){
        .i2c_port = I2C_NUM_0, .sda_io_num = PIN_SDA, .scl_io_num = PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true,
    }, &i2c));
    ESP_ERROR_CHECK(i2c_master_bus_add_device(i2c, &(i2c_device_config_t){
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = EXPANDER_ADDR, .scl_speed_hz = 400000,
    }, &expander));
    if (expander_write(EXPANDER_OUTPUT, EX_ON) != ESP_OK || expander_write(EXPANDER_CONFIG, (uint8_t)~EX_ON) != ESP_OK)
        ESP_LOGE(TAG, "I/O expander not answering");
}

void board_init(void)
{
    board_hold_power();
    gpio_config(&(gpio_config_t){
        .pin_bit_mask = 1ULL << PIN_BOOT | 1ULL << PIN_PWR,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    });
    pin_open_drain(PIN_LIGHT_V1);
    pin_open_drain(PIN_LIGHT_V2);
    pin_open_drain(PIN_LCD_RESET);

    ESP_ERROR_CHECK(i2c_new_master_bus(&(i2c_master_bus_config_t){
        .i2c_port = I2C_NUM_1, .sda_io_num = PIN_TOUCH_SDA, .scl_io_num = PIN_TOUCH_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true,
    }, &touch_i2c));
    ESP_ERROR_CHECK(i2c_master_bus_add_device(touch_i2c, &(i2c_device_config_t){
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = TOUCH_ADDR, .scl_speed_hz = 300000,
    }, &touch));
    lcd_init();
}

i2c_master_bus_handle_t board_i2c(void) { return i2c; }

bool board_button_pressed(board_button_t button)
{
    return gpio_get_level(button == BUTTON_BOOT ? PIN_BOOT : PIN_PWR) == 0;
}

void board_backlight(bool on)
{
    gpio_set_level(PIN_LIGHT_V1, !on);
    gpio_set_level(PIN_LIGHT_V2, !on);
}

void board_power_off(void)
{
    // Held PWR also keeps the power on, so the caller waits for it to be let go first.
    expander_write(EXPANDER_OUTPUT, EX_ON & ~EX_POWER_HOLD);
    vTaskDelay(pdMS_TO_TICKS(500));
}

void board_lcd_draw(const uint16_t *frame, bool flip)
{
    lcd_command(0x2A, (uint8_t[]){0, 0, 0, PANEL_W - 1}, 4);
    for (int top = 0; top < PANEL_H; top += CHUNK_ROWS) {
        // Panel row py shows landscape column PANEL_H - 1 - py, or column py when flipped.
        for (int px = 0; px < PANEL_W; px++) {
            uint16_t *to = chunk + px;
            const uint16_t *line = frame + (flip ? PANEL_W - 1 - px : px) * PANEL_H;
            const uint16_t *from = line + (flip ? top : PANEL_H - 1 - top);
            int step = flip ? 1 : -1;
            for (int row = 0; row < CHUNK_ROWS; row++, to += PANEL_W, from += step)
                *to = __builtin_bswap16(*from);
        }
        uint32_t command = top == 0 ? 0x2C : 0x3C;  // start the frame, or continue it
        if (esp_lcd_panel_io_tx_color(lcd, 0x32 << 24 | command << 8, chunk, CHUNK_PIXELS * 2) != ESP_OK) return;
        xSemaphoreTake(sent, pdMS_TO_TICKS(200));
    }
}

bool board_touch_read(int *raw_x, int *raw_y)
{
    static const uint8_t ask[11] = {0xb5, 0xab, 0xa5, 0x5a, 0, 0, 0, 0x0e, 0, 0, 0};
    uint8_t d[32] = {0};
    if (i2c_master_transmit_receive(touch, ask, sizeof ask, d, sizeof d, 50) != ESP_OK) return false;
    if (d[1] < 1 || d[1] > 4) return false;  // number of fingers
    *raw_x = (d[2] & 0x0f) << 8 | d[3];
    *raw_y = (d[4] & 0x0f) << 8 | d[5];
    return true;
}
