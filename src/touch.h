#pragma once

#include <Arduino.h>

struct TouchPoint {
    int16_t x;
    int16_t y;
};

bool touch_init();
bool touch_read(TouchPoint &pt);

// Debug: report a touch at portrait (x, y) for holdMs (tap ≈ 80 ms, long press ≥ 800 ms)
void touch_inject(int16_t x, int16_t y, unsigned long holdMs);
