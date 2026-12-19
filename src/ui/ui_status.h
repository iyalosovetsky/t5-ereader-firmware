#pragma once
#include <Arduino.h>

// Годинник і батарея в правому куті заголовка. Годинник щохвилини оновлюється сам (лише цей куток), тож
// видно, що читалка жива: застиглий час — зависла. Час — із заголовка Date відповідей домашнього сервера
// (sync.cpp), переживає сон; після RST чи вимкнення — до першої синхронізації годинника немає.

void clock_set_from_http_date(const String& date);   // «Sat, 19 Dec 2026 20:53:14 GMT»
bool clock_valid();

// size — шрифт інтерфейсу (1 — у темних заголовках, 2 — над книжкою), поточного не змінює
int  ui_status_width(int size = 1);                    // скільки місця займає (для назви ліворуч)
void ui_status_draw(int rightX, int baselineY, bool onDark, int size = 1);
// Раз на цикл: змінилась хвилина — перемалювати куток і оновити лише його. true — оновлено.
bool ui_status_tick(int rightX, int baselineY, bool onDark, uint8_t bg, int size = 1);
