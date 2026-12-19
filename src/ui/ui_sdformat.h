#pragma once

#include <Arduino.h>
#include "state.h"

// Підтвердження форматування SD-картки без файлової системи (нова, exFAT, пошкоджена).
void     ui_sdformat_open();
void     ui_sdformat_draw();
AppState ui_sdformat_touch(int x, int y);   // STATE_SD_FORMAT — лишаємось, STATE_LIBRARY — назад
