#pragma once
#include <Arduino.h>

// Годинник і батарея в правому куті заголовка. Годинник щохвилини оновлюється сам (лише цей куток), тож
// видно, що читалка жива: застиглий час — зависла. Час — із заголовка Date відповідей домашнього сервера
// (sync.cpp), переживає сон; після RST чи вимкнення — з апаратного годинника PCF8563 на платі.

void clock_set_from_http_date(const String& date);   // «Sat, 19 Dec 2026 20:53:14 GMT»
bool clock_valid();
// Апаратний годинник PCF8563: на старті (після Wire.begin) — узяти час, якщо в нього писали ми й батарейка
// не сідала; у головному циклі — записати свіжий час після синхронізації з сервером.
bool clock_from_rtc();
void clock_rtc_tick();

// size — шрифт інтерфейсу (1 — у темних заголовках, 2 — над книжкою), поточного не змінює
// days — біля значка батареї «12 дн.» (на скільки днів вистачить) замість відсотків, коли це вже відомо (бібліотека)
int  ui_status_width(int size = 1, bool days = false); // скільки місця займає (для назви ліворуч)
void ui_status_draw(int rightX, int baselineY, bool onDark, int size = 1, bool days = false);
// Раз на цикл: змінилась хвилина — перемалювати куток і оновити лише його. true — оновлено.
bool ui_status_tick(int rightX, int baselineY, bool onDark, uint8_t bg, int size = 1, bool days = false);

// Смуга сну (верхні ui_sleep_bar_height() px): великий годинник, дата, батарея — поверх картинки сну.
// Оновлюється коротким пробудженням за таймером раз на 10 хв (main.cpp).
int  ui_sleep_bar_height();
void ui_sleep_bar_draw();
