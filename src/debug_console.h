#pragma once
// USB serial debug console for tests (tools/t5ctl.py):
//   shot          → "SHOT 540 960 259200\n" + raw portrait framebuffer + "\nEND\n"
//   tap X Y       → touch at portrait X,Y (80 ms)
//   hold X Y [MS] → long touch (default 900 ms)
//   btn [N]       → N presses of the top button (IO21): 1 = previous page, 2 = next page
//   boot [N]      → N presses of BOOT (GPIO0): next page; boot -1 — long press (Esc, level up)
//   state         → "STATE <n>"
void debug_console_poll(int appState);
// Із довгої операції (відкриття книжки): лише shot/state/heap, решта — BUSY
void debug_console_poll_passive(int appState);
// Pending virtual button presses (consumed by loop())
int debug_console_take_button();
// Віртуальні натискання BOOT (GPIO0) з консолі
int debug_console_take_boot();
// A USB host (not just a charger) is talking to the board: SOF frames are arriving.
// Light and deep sleep are skipped then — in sleep the USB-JTAG port goes deaf.
bool usb_host_active();

// Програмний сторожовий таймер (main.cpp): «цикл живий», для довгих операцій — з їхніх колбеків прогресу
void wd_beat(const char* stage);
