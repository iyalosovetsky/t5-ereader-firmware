#pragma once

#include <Arduino.h>

void  battery_init();
int   battery_mv();               // середнє з 16 вимірів, мВ
int   battery_percent();
int   battery_shown_percent();    // для показу: під зарядкою — заряд до неї; -1 — заряджається, з якого невідомо
float battery_voltage();

// Облік розряду: викликати на старті, раз на кілька хвилин наяву, перед сном і в оновленнях годинника у сні.
// event — що сталось (для журналу /books/.battery.csv): 'b' старт, 'a' наяву, 's' перед сном, 'k' годинник у сні.
void  battery_track(bool usbPowered, char event, bool sdOk);
int   battery_days_left_x10();    // днів роботи лишилось ×10; -1 — ще рано оцінювати
enum { BAT_DISCHARGING = 0, BAT_CHARGING = 1, BAT_FULL = 2 };
int   battery_mode();             // режим живлення: за поведінкою напруги (і чи підключений комп'ютер)
bool  battery_charging();         // заряджається чи заряджено (не на акумуляторі)
String battery_status_line();     // «Акумулятор 87 % · вистачить ≈ 12 дн.»
void  battery_print_status();     // консоль: battery
void  battery_debug_fake(int d10);
void  battery_debug_reset();      // консоль batreset: забути режим і базу  // консоль batfake N: підставна оцінка ×10 (-2 — вимкнути)
