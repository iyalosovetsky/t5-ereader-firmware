#include "ui_sdformat.h"
#include "ui_focus.h"
#include "../display.h"
#include "../library.h"
#include "config.h"

extern void drawHeader(const char* title, bool showBattery);
void wd_beat(const char* stage);

static const int W = PORTRAIT_W;
static const int H = PORTRAIT_H;
static const int BTN_Y = 560, BTN_H = 90, BTN_GAP = 30;
static const int BTN_W = (W - MARGIN_X * 2 - BTN_GAP) / 2;

static String s_result;          // повідомлення після спроби (помилка)

void ui_sdformat_open() { s_result = ""; }

static void centered(int y, const char* t, uint8_t c) {
    display_draw_text((W - display_text_width(t)) / 2, y, t, c);
}

static void button(int x, const char* label, bool strong) {
    if (strong) {
        display_draw_filled_rect(x, BTN_Y, BTN_W, BTN_H, 0);
    } else {
        display_draw_rect(x, BTN_Y, BTN_W, BTN_H, 0);
        display_draw_rect(x + 1, BTN_Y + 1, BTN_W - 2, BTN_H - 2, 0);
    }
    display_draw_text(x + (BTN_W - display_text_width(label)) / 2, BTN_Y + BTN_H / 2 + 12, label, strong ? 15 : 0);
}

void ui_sdformat_draw() {
    display_fill_screen(15);
    display_set_font_size(2);
    drawHeader("Форматування картки", true);

    centered(220, "Усе, що є на картці,", 0);
    centered(264, "буде стерто.", 0);
    display_set_font_size(1);
    centered(340, "Картка стане FAT32 — такою,", 6);
    centered(374, "яку читає читалка й комп'ютер.", 6);
    centered(420, "Картку, яку читалка вже читає,", 6);
    centered(454, "вона не форматує ніколи.", 6);
    display_set_font_size(2);

    button(MARGIN_X, "Скасувати", false);
    button(MARGIN_X + BTN_W + BTN_GAP, "Форматувати", true);
    focus_add(MARGIN_X, BTN_Y, BTN_W, BTN_H);                       // спершу безпечне «Скасувати»
    focus_add(MARGIN_X + BTN_W + BTN_GAP, BTN_Y, BTN_W, BTN_H);

    if (s_result.length()) {
        display_set_font_size(1);
        centered(BTN_Y + BTN_H + 70, s_result.c_str(), 0);
        display_set_font_size(2);
    }
    display_update_medium();
}

static void drawBusy() {
    display_set_font_size(2);
    display_draw_filled_rect(0, BTN_Y - 20, W, BTN_H + 140, 15);
    centered(BTN_Y + BTN_H / 2 + 12, "Форматую…", 0);
    display_set_font_size(1);
    centered(BTN_Y + BTN_H + 50, "До хвилини, не вимикайте", 6);
    display_set_font_size(2);
    display_update_fast();
}

AppState ui_sdformat_touch(int x, int y) {
    if (y < BTN_Y - 20 || y > BTN_Y + BTN_H + 20) return STATE_SD_FORMAT;
    if (x < MARGIN_X + BTN_W + BTN_GAP / 2) return STATE_LIBRARY;     // «Скасувати»

    drawBusy();
    wd_beat("sd-format");
    String err;
    if (library_sd_format(err)) {
        Serial.println("SD format: готово, монтую");
        return STATE_LIBRARY;       // main змонтує й просканує (повторна спроба в бібліотеці)
    }
    Serial.printf("SD format: %s\n", err.c_str());
    s_result = err;
    return STATE_SD_FORMAT;
}
