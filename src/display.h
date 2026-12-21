#pragma once

#include <Arduino.h>

void display_init();
void display_clear();
void display_fill_screen(uint8_t gray4);
void display_draw_text(int x, int y, const char* text, uint8_t fg_color = 0);
void display_draw_pixel(int x, int y, uint8_t gray4);
uint8_t display_get_pixel(int x, int y);   // 0..15; поза кадром — 15
void display_draw_filled_rect(int x, int y, int w, int h, uint8_t gray4);
void display_draw_hline(int x, int y, int w, uint8_t gray4);
void display_draw_vline(int x, int y, int h, uint8_t gray4);
void display_draw_rect(int x, int y, int w, int h, uint8_t gray4);
void display_update();               // full refresh (heavy clear + draw, ~3s, 6 cycles)
void display_update_sleep();         // full refresh for sleep image; preserves panel hold state
void display_update_medium();        // medium refresh for chapter jumps (~1s, 2 cycles)
void display_update_fast();          // lighter full-screen refresh for page turns (1 cycle)
void display_update_reader_body(int x, int y, int w, int h, bool strongCleanup = false);
void display_update_partial();
void display_update_area_add(int x, int y, int w, int h);   // без очищення: лише дописати темніше (смужка поступу)        // partial update (no clear, no flash)
void display_update_mode(bool fullRefresh);  // select mode
int  display_text_width(const char* text);
// Drop the last whole UTF-8 character (and a previous ellipsis) and append "…" — for fitting titles to a width
String text_shorten(const String& s);
// Portrait framebuffer, 540×960, 4 bpp packed (high nibble = even x); 0 = black, 15 = white
const uint8_t* display_portrait_fb();
int  display_font_height();
// Шрифт явно (не поточний): фонова розкладка розділу міряє рядки, не чіпаючи шрифт, яким малює інтерфейс
const void* display_font_for(int sizeLevel, bool serif);
int  display_text_width_in(const void* font, const char* text);
int  display_font_height_in(const void* font);
int  display_font_ascender();
int  display_width();                 // логічна ширина: 540 у книжковій орієнтації, 960 в альбомній
int  display_height();
void display_set_font_size(int sizeLevel);        // 0-6: XS,S,M,ML,L,XL,XXL (legacy, sans only)
void display_set_font(int sizeLevel, bool serif);  // 0-6 size level, serif/sans toggle
void display_push_font();             // зберегти поточний шрифт (індикатор поверх верстки)
void display_pop_font();              // повернути збережений
void display_power_off();
// Орієнтація кадру: 0 — книжкова, 1 — альбомна, 2 — альбомна на 180°. Зміна очищає кадр.
void display_set_orientation(int o);
int  display_orientation();
// Кнопка BOOT (GPIO0 = CFG_STR панелі): читати лише між оновленнями екрана
void display_boot_button_init();
bool display_boot_button_pressed();             // ensure EPD power rail is off
