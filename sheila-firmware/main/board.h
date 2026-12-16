// Waveshare ESP32-S3-Touch-LCD-3.49, V1 and V2.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"

#define PANEL_W 172  // the panel's own orientation is portrait
#define PANEL_H 640

typedef enum { BUTTON_BOOT, BUTTON_PWR } board_button_t;

void board_init(void);
i2c_master_bus_handle_t board_i2c(void);
bool board_button_pressed(board_button_t button);
void board_backlight(bool on);
void board_power_off(void);  // returns if the board is on USB power

// frame is landscape, 640 x 172, RGB565. flip turns the picture upside down.
void board_lcd_draw(const uint16_t *frame, bool flip);
bool board_touch_read(int *raw_x, int *raw_y);
