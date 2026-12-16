#pragma once
#include <stdbool.h>

#define DISPLAY_W 640
#define DISPLAY_H 172

void display_init(void);
void display_flip(void);
void display_sleep(bool sleep);
bool display_asleep(void);

// Touch calibration. Until it has been done, touches are ignored.
bool display_calibrated(void);
bool display_raw_touch(int *x, int *y);
bool display_calibrate(const int raw[3][2], const int shown[3][2]);
