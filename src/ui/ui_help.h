#pragma once

#include <Arduino.h>
#include "state.h"

// Довідка: як керувати тапами й кнопками. Кілька сторінок; відкривається з меню читання
// й з бібліотеки («?» унизу), повертає туди, звідки відкрили.
void     ui_help_open(AppState from);
AppState ui_help_return_state();
void     ui_help_draw();
bool     ui_help_turn(int delta);               // кнопки: ±1 сторінка; false — далі нікуди
AppState ui_help_touch(int x, int y);           // STATE_HELP — лишаємось, інакше — куди повернутись
