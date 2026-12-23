#include "debug_console.h"
#include <esp_system.h>
#include <Arduino.h>
#include "config.h"
#include "settings.h"
#include "display.h"
#include "touch.h"
#include "battery.h"
#include "fw_build.h"
#include "ui/ui_focus.h"
#include "library.h"
#include "reader.h"
#include "sync.h"
#include "cover_renderer.h"
#include "sleep_image.h"
#include "wifi_upload.h"
#include "inline_image.h"
#include "ota_update.h"
#include "gnome_splash.h"
#include "opds_store.h"
#include "state.h"
#include "debug_trace.h"
#include "ui/ui_library.h"
#include "ui/ui_reader.h"
#include "ui/ui_settings.h"
#include "ui/ui_update.h"
#include "ui/ui_help.h"
#include "ui/ui_sdformat.h"
#include "ui/ui_search.h"
#include "ui/ui_status.h"
#include <Wire.h>
#include <esp_timer.h>
#include "calibre_index.h"
#include <WiFi.h>
#include <Preferences.h>
#include <SD.h>
#include <qrcode.h>
#include <esp_sleep.h>
#include <esp_task_wdt.h>
#include <esp_heap_caps.h>
#include <driver/gpio.h>

// ─── App State ──────────────────────────────────────────────────────
static AppState       appState = STATE_BOOT;
static bool           firstLibraryDraw = true;  // full refresh after splash to clear ghost
static bool           settingsSoftRefreshOnce = false;  // lighter one-shot refresh when entering Settings from another screen
static unsigned long  lastActivity = 0;
static bool           needsRedraw = true;
static unsigned long  bootTime = 0;          // millis() at setup() end
static bool           lightSleepEnabled = false; // TEMPORARILY DISABLED - debugging sleep issue
static unsigned long  lastTouchOrButtonTime = 0;  // last physical input
static ReaderRefreshState readerRefresh = {false, false, false, 0};

// ─── Library state ──────────────────────────────────────────────────
static std::vector<BookInfo> books;
static int libraryScroll = 0;
static LibraryFilter libraryFilter = FILTER_ALL;
static std::vector<int> filteredIndices;  // indices into books[] matching current filter

// ─── Reader state ───────────────────────────────────────────────────
BookReader reader;

// ─── UI module callbacks ─────────────────────────────────────────────
void setAppState(AppState state) { appState = state; }
void setNeedsRedraw(bool val) { needsRedraw = val; }
void setReaderFastRefresh(bool val) { readerRefresh.fastRefresh = val; }
void resetReaderPageTurns() { readerRefresh.pageTurnsSinceFull = 0; }

// ─── TOC / Bookmarks scroll ─────────────────────────────────────────
static int tocScroll = 0;
static int bmScroll = 0;

// ─── Long-press tracking ────────────────────────────────────────────
static unsigned long touchDownTime = 0;
static bool touchHandled = false;
static const unsigned long LONG_PRESS_MS = 800;

// ─── Top button (GPIO 21): single=prev, double=next, long=sleep; BOOT (GPIO0): next ────
static unsigned long btnDownTime = 0;
static bool btnWasPressed = false;
static unsigned long lastBtnReleaseTime = 0;
static int btnPressCount = 0;
static const unsigned long BUTTON_DEBOUNCE_MS = 50;
static const unsigned long BUTTON_POWER_MS = 600;   // hold 600ms to sleep
static const unsigned long DOUBLE_PRESS_WINDOW_MS = 400;
static unsigned long wakeCooldownEnd = 0;  // No-sleep period after wake

// ─── OTA state ──────────────────────────────────────────────────────
static OtaState otaState = {OTA_IDLE, "", false, 0};

// ─── Layout helpers ─────────────────────────────────────────────────
// Логічний розмір екрана: книжкові екрани — 540×960; екран читання, його меню, зміст, закладки й «Відкриваю…» —
// за орієнтацією читання з налаштувань (альбомна — 960×540)
#define W (display_width())
#define H (display_height())
static const int FONT_H = 50;  // UI font height (medium FiraSans advance_y)

// Book list item height
static const int BOOK_ITEM_H = FONT_H * 2 + 12;  // title + info + padding


static void showWakeFeedback(const char* line1 = "Прокидаюсь…") {
    const int bannerH = 110;
    const int y = H - bannerH;

    display_draw_filled_rect(0, y, W, bannerH, 15);
    display_draw_hline(0, y, W, 10);

    int w1 = display_text_width(line1);
    display_draw_text((W - w1) / 2, y + 42, line1, 2);

    display_draw_filled_rect(80, y + 76, W - 160, 8, 12);
    display_draw_filled_rect(80, y + 76, (W - 160) / 3, 8, 4);

    // Update only the banner so the sleep image remains visible elsewhere,
    // giving immediate confirmation that the wake button press was accepted.
    display_update_reader_body(0, y, W, bannerH, false);
}

static void enterDeepSleep(bool triggeredByButton = false);
static void armAndDeepSleep();
static void sleepClockTick();
// Годинник у сні: раз на 10 хв коротке пробудження за таймером оновлює смугу вгорі (sleepClockTick).
// Таймер сну йде від RC-генератора (похибка — відсотки), тож _rcScale підлаштовується за PCF8563.
static RTC_DATA_ATTR uint8_t _timerWake = 0;     // 1 — пробудження годинника, 2 — консоль dsleep
static RTC_DATA_ATTR float   _rcScale = 1.0f;    // скільки секунд таймера дає одну справжню
static RTC_DATA_ATTR int32_t _sleptAt = 0;       // справжній час засинання (UTC)
static RTC_DATA_ATTR int32_t _sleepWant = 0;     // скільки справжніх секунд хотіли проспати
static const int SLEEP_CLOCK_PERIOD = 600;
static RTC_DATA_ATTR uint16_t _clockTicks = 0;       // скільки разів оновлено в цьому сні (журнал на пробудженні)
static RTC_DATA_ATTR uint16_t _clockTickMs = 0;      // скільки тривало останнє (без старту ROM)
static RTC_DATA_ATTR char     _armWhy = '-';         // як засинали востаннє: k — з годинником, v — час невідомий, b — батарея, d — dsleep
static RTC_DATA_ATTR int32_t  _armWantSec = 0;
static RTC_DATA_ATTR int32_t  _tickActual = 0;       // скільки справжніх секунд минуло до останнього оновлення
static RTC_DATA_ATTR int32_t  _tickAt = 0;           // коли було останнє оновлення (UTC)
static uint16_t _prevTicks = 0;                      // підсумок минулого сну — для консолі sleepstat
static RTC_DATA_ATTR uint16_t _clockTestPeriod = 0;  // консоль dsleep -N: перевірка без очікування 10 хв
static RTC_DATA_ATTR uint8_t  _clockTestLeft = 0;
static uint32_t _dsleepTimerSec = 0;      // консоль dsleep N: прокинутись таймером за N с (перевірка пробудження)

// ═══════════════════════════════════════════════════════════════════
// Drawing helpers
// ═══════════════════════════════════════════════════════════════════

static const char* display_version_text() {
    static char verBuf[32];
    const char* v = FIRMWARE_VERSION;
    if (v[0] == 'v' || v[0] == 'V') v++;
    snprintf(verBuf, sizeof(verBuf), "v%s.%d", v, FW_BUILD_NO);   // номер білда — четвертою цифрою
    return verBuf;
}

void drawHeader(const char* title, bool showBattery = true) {
    display_draw_filled_rect(0, 0, W, HEADER_HEIGHT, 2);
    String t = title;                                    // назва не налазить на годинник і батарею
    int room = W - MARGIN_X * 2 - (showBattery ? ui_status_width() + 16 : 0);
    while (t.length() > 3 && display_text_width(t.c_str()) > room) t = text_shorten(t);
    display_draw_text(MARGIN_X, HEADER_HEIGHT - 18, t.c_str(), 15);

    if (showBattery) ui_status_draw(W - MARGIN_X, HEADER_HEIGHT - 18, true);

    display_draw_hline(0, HEADER_HEIGHT, W, 0);
}

void drawBottomBar(const char* label) {
    int barY = H - FOOTER_HEIGHT;
    display_draw_filled_rect(0, barY, W, FOOTER_HEIGHT, 13);
    display_draw_hline(0, barY, W, 8);
    int tw = display_text_width(label);
    display_draw_text((W - tw) / 2, barY + FOOTER_HEIGHT - 12, label, 3);
}

// Split bottom bar: two buttons
static void drawBottomBarSplit(const char* left, const char* right) {
    int barY = H - FOOTER_HEIGHT;
    display_draw_filled_rect(0, barY, W, FOOTER_HEIGHT, 13);
    display_draw_hline(0, barY, W, 8);
    // Vertical divider
    display_draw_filled_rect(W / 2 - 1, barY + 4, 2, FOOTER_HEIGHT - 8, 8);
    // Left label
    int lw = display_text_width(left);
    display_draw_text(W / 4 - lw / 2, barY + FOOTER_HEIGHT - 12, left, 3);
    // Right label
    int rw = display_text_width(right);
    display_draw_text(W * 3 / 4 - rw / 2, barY + FOOTER_HEIGHT - 12, right, 3);
}

// Стартовий екран (холодний старт без відкритої книжки): картинка з /splash на картці (або з /sleep), знизу —
// невеликий «Запуск…», версія — дрібно в куті. Картинок немає — гном посередині, без рамки.
static void drawGnomeSplash(const char* statusMsg = "Запуск…") {
    display_fill_screen(15);
    bool pic = library_sd_mounted() && splash_image_render();
    if (!pic) {
        int top = (H - SPLASH_ART_HEIGHT) / 2 - 40;
        for (int y = 0; y < SPLASH_ART_HEIGHT; ++y) {
            int rowOffset = y * ((SPLASH_WIDTH + 7) / 8);
            for (int x = 0; x < SPLASH_WIDTH; ++x) {
                uint8_t byte = pgm_read_byte(&GNOME_SPLASH_BITMAP[rowOffset + (x / 8)]);
                if ((byte & (0x80 >> (x & 7))) == 0) display_draw_pixel(x, top + y, 0);
            }
        }
    }
    display_set_font_size(1);
    int sw = display_text_width(statusMsg);
    int bw = sw + 44, bh = 42, bx = (W - bw) / 2, by = H - 110;
    display_draw_filled_rect(bx, by, bw, bh, 15);                  // світла плашка — видно на будь-якій картинці
    if (pic) display_draw_rect(bx, by, bw, bh, 10);
    display_draw_text((W - sw) / 2, by + 29, statusMsg, 4);
    const char* verStr = display_version_text();
    int vw = display_text_width(verStr);
    display_draw_filled_rect(W - vw - 22, H - 36, vw + 16, 30, 15);
    display_draw_text(W - vw - 14, H - 14, verStr, 9);
    display_set_font_size(2);
}

// Консоль splash / unsplash: намалювати стартовий екран лише в кадр (без оновлення панелі) — для знімка,
// тоді повернути кадр як був; людина, що читає, нічого не бачить
static uint8_t* _fbBackup = nullptr;
void debug_splash(bool on, bool sleepView) {
    const size_t n = PORTRAIT_W * PORTRAIT_H / 2;
    uint8_t* fb = (uint8_t*)display_portrait_fb();
    if (!fb) return;
    if (on) {
        if (!_fbBackup) _fbBackup = (uint8_t*)ps_malloc(n);
        if (_fbBackup) memcpy(_fbBackup, fb, n);
        display_push_font();
        if (sleepView) {                      // екран сну: картинка + смуга годинника (без оновлення панелі)
            display_fill_screen(15);
            splash_image_render();
            ui_sleep_bar_draw();
        } else {
            drawGnomeSplash();
        }
        display_pop_font();
    } else if (_fbBackup) {
        memcpy(fb, _fbBackup, n);
    }
    Serial.println("OK");
}

// ═══════════════════════════════════════════════════════════════════
// Library screen
// ═══════════════════════════════════════════════════════════════════

static const int FILTER_TAB_H = 44;

static void updateFilteredIndices() {
    filteredIndices = library_filter(books, libraryFilter);
}

// ─── Програмний сторожовий таймер циклу ───────────────────────────────
// Сторожовий таймер Arduino за циклом не стежить: зависла плата просто стоїть (2026-12-19, бібліотека
// в простої). Окрема задача: цикл не крутився WD_HANG_MS — запис «HANG <крок>» у NVS і перезапуск.
static volatile unsigned long _wdBeat = 0;
static char _wdStageBuf[40] = "boot";       // копія: крок буває і з debug_trace_mark (не лише літерал)
static volatile const char* _wdStage = _wdStageBuf;
static const unsigned long WD_HANG_MS = 90000;
static TaskHandle_t _mainTask = nullptr;   // крок рахується лише від циклу: фонові задачі (позиція, перелік,
                                           // наступний розділ) не мають маскувати зависання головного циклу
void wd_beat(const char* stage) {
    if (_mainTask && xTaskGetCurrentTaskHandle() != _mainTask) return;
    _wdBeat = millis();
    if (stage && strncmp(_wdStageBuf, stage, sizeof _wdStageBuf - 1) != 0) {
        strncpy(_wdStageBuf, stage, sizeof _wdStageBuf - 1);
        _wdStageBuf[sizeof _wdStageBuf - 1] = 0;
    }
}

// Цикл стоїть ≥10 с — мітка «stall» у NVS (крок, секунди, екран); ожив — мітку стерто. Пишеться лише під час
// зупинки, тож флеш не зношується. Хто не чекає 90 с і тисне RST, після старту однаково бачить, де зависло.
static const unsigned long WD_STALL_MS = 10000;
static void watchdogTask(void*) {
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        static bool stallSaved = false;
        static unsigned long stallSavedSec = 0;
        unsigned long stuck = _wdBeat ? millis() - _wdBeat : 0;
        if (stuck >= WD_STALL_MS && (!stallSaved || stuck / 1000 >= stallSavedSec + 5)) {
            Preferences d;                       // на початку зупинки й далі раз на 5 с — скільки вже стоїть
            d.begin("diag", false);
            d.putString("stall", String((const char*)_wdStage) + " " + String(stuck / 1000) + " с, екран " +
                                 String((int)appState));
            d.end();
            stallSaved = true;
            stallSavedSec = stuck / 1000;
        } else if (stallSaved && stuck < WD_STALL_MS) {
            Preferences d;
            d.begin("diag", false);
            d.remove("stall");
            d.end();
            stallSaved = false;
        }
        if (_wdBeat && millis() - _wdBeat > WD_HANG_MS) {
            Preferences d;
            d.begin("diag", false);
            d.putString("hang", String((const char*)_wdStage) + " " + String((millis() - _wdBeat) / 1000) + " с");
            d.end();
            Serial.printf("HANG: цикл стоїть %lu с на кроці «%s» — перезапуск\n", (millis() - _wdBeat) / 1000, (const char*)_wdStage);
            delay(200);
            esp_restart();
        }
    }
}

// ─── Причини перезапусків (NVS «diag»: останні 5) ────────────────────
static String _bootWarning;      // минулий старт — після збою: показати в бібліотеці один раз

static const char* resetName(int r) {
    switch (r) {
        case ESP_RST_POWERON:  return "POWERON";
        case ESP_RST_SW:       return "SW";
        case ESP_RST_PANIC:    return "PANIC";
        case ESP_RST_INT_WDT:  return "INT_WDT";
        case ESP_RST_TASK_WDT: return "TASK_WDT";
        case ESP_RST_WDT:      return "WDT";
        case ESP_RST_DEEPSLEEP:return "DEEPSLEEP";
        case ESP_RST_BROWNOUT: return "BROWNOUT";
        default:               return "OTHER";
    }
}

static void recordResetReason() {
    int r = (int)esp_reset_reason();
    Preferences d;
    d.begin("diag", false);
    uint32_t n = d.getUInt("n", 0) + 1;
    d.putUInt("n", n);
    char key[4];
    snprintf(key, sizeof key, "r%u", (unsigned)(n % 5));
    d.putString(key, String(n) + " " + resetName(r));
    d.end();
    Serial.printf("RESET #%u: %s (%d)\n", (unsigned)n, resetName(r), r);
    if (r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT || r == ESP_RST_BROWNOUT)
        _bootWarning = String("Минулого разу — збій (") + resetName(r) + ")";
    // Перезапуск (RST, живлення), коли цикл уже стояв ≥10 с — зависання, яке не дочекалось сторожа
    d.begin("diag", false);
    String stall = d.getString("stall", "");
    if (stall.length()) {
        d.remove("stall");
        if (!d.getString("hang", "").length() && r != ESP_RST_DEEPSLEEP) {
            snprintf(key, sizeof key, "r%u", (unsigned)(n % 5));
            d.putString(key, String(n) + " " + resetName(r) + " після зависання " + stall);
            int comma = stall.indexOf(',');
            _bootWarning = "Минулого разу — зависання (" + (comma > 0 ? stall.substring(0, comma) : stall) + ")";
            Serial.printf("RESET #%u: перед перезапуском цикл стояв: %s\n", (unsigned)n, stall.c_str());
        }
    }
    d.end();
    d.begin("diag", false);
    String hang = d.getString("hang", "");
    if (hang.length()) {                       // програмний сторожовий таймер перезапустив після зависання
        d.remove("hang");
        snprintf(key, sizeof key, "r%u", (unsigned)(n % 5));
        d.putString(key, String(n) + " HANG " + hang);
        _bootWarning = "Минулого разу — зависання (" + hang + ")";
        Serial.printf("RESET #%u: після зависання на кроці %s\n", (unsigned)n, hang.c_str());
    }
    d.end();
}

void debug_print_resets() {
    Preferences d;
    d.begin("diag", true);
    Serial.printf("RESETS sdfail=%u\n", (unsigned)d.getUInt("sdfail", 0));
    if (d.getUInt("zipfail", 0))                 // збої читання розділу з EPUB (epub.cpp, ZipReader::readFile)
        Serial.printf("RESETS zipfail=%u last: %s\n", (unsigned)d.getUInt("zipfail", 0), d.getString("zip", "").c_str());
    uint32_t n = d.getUInt("n", 0);
    for (uint32_t i = (n > 4 ? n - 4 : 1); i <= n; i++) {
        char key[4];
        snprintf(key, sizeof key, "r%u", (unsigned)(i % 5));
        Serial.printf("RESETS %s\n", d.getString(key, "?").c_str());
    }
    d.end();
}

// Шлях книжки, відкритої востаннє: після повернення в бібліотеку її поступ («Продовжити», відсоток,
// порядок «Нещодавні») перечитується з SD — список у пам'яті інакше лишався з моменту сканування.
static String _lastReaderBook;

static void refreshClosedBook() {
    if (_lastReaderBook.length() == 0 || reader.getFilepath().length() > 0) return;
    for (auto& b : books) {
        if (b.filepath == _lastReaderBook) {
            library_load_progress(b);
            library_sort(books);
            updateFilteredIndices();
            break;
        }
    }
    _lastReaderBook = "";
}

static void drawLibraryScreen() {
    refreshClosedBook();
    ui_library_draw(books, libraryScroll, (int)libraryFilter, filteredIndices, firstLibraryDraw);
    if (_bootWarning.length()) {          // смужка над нижніми кнопками, один раз після збою
        int y = H - FOOTER_HEIGHT - 44;
        display_draw_filled_rect(0, y, W, 40, 0);
        display_set_font_size(1);
        int tw = display_text_width(_bootWarning.c_str());
        display_draw_text((W - tw) / 2, y + 29, _bootWarning.c_str(), 15);
        display_set_font_size(2);
        display_update_reader_body(0, y, W, 40);
        _bootWarning = "";
    }
    needsRedraw = false;
}

// ═══════════════════════════════════════════════════════════════════
// Reader screen
// ═══════════════════════════════════════════════════════════════════

// ─── Екран «Відкриваю…»: етапи довгого відкриття книжки чи розділу ───
// Показується лише на повільному шляху (без кешу рядків): кеш-хіт відкривається за ~0,3 с без нього.
// E-paper повільний — смужка оновлюється частково й не частіше разу на секунду.
static bool _progShown = false;
static String _progTitle, _progAuthor;     // назва на екрані «Відкриваю», поки книжка ще не відкрита (завантаження)
static unsigned long _progLast = 0;
static String _progStage;
#define PROG_Y (H / 2 - 10)                  // книжкова — 470, альбомна — 260
static const int PROG_H = 170;

#define PB_W (W - 140)
#define PB_Y (PROG_Y + 70)
static const int PB_X = 70, PB_H = 18;   // смужка
static int _progFill = 0;                                                    // заповнено пікселів

static void drawProgressBody(const char* stage, int pct) {
    display_draw_filled_rect(0, PROG_Y, W, PROG_H, 15);
    display_set_font_size(2);
    int sw = display_text_width(stage);
    display_draw_text((W - sw) / 2, PROG_Y + 40, stage, 0);
    display_draw_rect(PB_X, PB_Y, PB_W, PB_H, 0);
    _progFill = 0;
    if (pct >= 0) {
        _progFill = (PB_W - 6) * min(pct, 100) / 100;
        display_draw_filled_rect(PB_X + 3, PB_Y + 3, _progFill, PB_H - 6, 0);
    } else {
        display_draw_filled_rect(PB_X + 3, PB_Y + 3, PB_W - 6, PB_H - 6, 12);   // невідомо скільки — сіра смужка
    }
}

static void drawProgressPct(int pct) {      // цифра під смужкою — у малому прямокутнику
    display_draw_filled_rect(W / 2 - 50, PB_Y + PB_H + 12, 100, 36, 15);
    if (pct < 0) return;
    char p[8];
    snprintf(p, sizeof p, "%d%%", min(pct, 100));
    display_set_font_size(1);
    int pw = display_text_width(p);
    display_draw_text((W - pw) / 2, PB_Y + PB_H + 40, p, 6);
}

static void openingProgress(const char* stage, int pct, bool canStart) {
    wd_beat("opening");
    debug_console_poll_passive((int)appState);     // знімки екрана під час відкриття (tools/t5ctl.py shot)
    if (!stage || (!_progShown && !canStart)) return;
    unsigned long now = millis();
    bool newStage = _progStage != stage;
    // оновлення e-paper саме займає ~0,9 с і блокує роботу — не частіше ніж раз на 2,5 с
    if (_progShown && !newStage && now - _progLast < 2500) return;
    display_push_font();
    if (!_progShown) {
        display_fill_screen(15);
        display_set_font_size(4);
        String t = _progTitle.length() ? _progTitle : reader.getTitle();
        while (t.length() > 3 && display_text_width(t.c_str()) > W - 60) t = text_shorten(t);
        int tw = display_text_width(t.c_str());
        display_draw_text((W - tw) / 2, PROG_Y - 140, t.c_str(), 0);
        display_set_font_size(2);
        String a = _progTitle.length() ? _progAuthor : reader.getAuthor();
        while (a.length() > 3 && display_text_width(a.c_str()) > W - 60) a = text_shorten(a);
        int aw = display_text_width(a.c_str());
        display_draw_text((W - aw) / 2, PROG_Y - 80, a.c_str(), 6);
        drawProgressBody(stage, pct);
        drawProgressPct(pct);
        display_update_fast();
        _progShown = true;
    } else if (newStage) {                      // новий етап: підпис і смужка заново (з очищенням)
        drawProgressBody(stage, pct);
        drawProgressPct(pct);
        display_update_reader_body(0, PROG_Y, W, PROG_H);
    } else if (pct >= 0) {                      // той самий етап: відсоток лише росте — дописати новий шматок
        int fill = (PB_W - 6) * min(pct, 100) / 100;
        if (fill > _progFill) {
            display_draw_filled_rect(PB_X + 3 + _progFill, PB_Y + 3, fill - _progFill, PB_H - 6, 0);
            display_update_area_add(PB_X + 3 + _progFill, PB_Y + 3, fill - _progFill, PB_H - 6);
            _progFill = fill;
        }
        drawProgressPct(pct);
        display_update_reader_body(W / 2 - 50, PB_Y + PB_H + 12, 100, 36);
    }
    display_pop_font();
    Serial.printf("PROGRESS %s %d%% (%lums)\n", stage, pct, millis() - now);
    _progLast = millis();
    _progStage = stage;
}

// Екран читання та його меню, зміст, закладки, «Перейти…» — в орієнтації читання з налаштувань; решта — книжкові
static bool readerFamily(AppState st) {
    return st == STATE_READER || st == STATE_MENU || st == STATE_GOTO || st == STATE_TOC || st == STATE_BOOKMARKS;
}
static void applyOrientation() {
    display_set_orientation(readerFamily(appState) ? settings_get().readerOrientation : 0);
}

static void drawReaderScreen() {
    applyOrientation();
    if (_progShown) {                     // після екрана «Відкриваю» — повне очищення від привидів
        _progShown = false;
        _progStage = "";
        readerRefresh.chapterJump = true;
    }
    ui_reader_draw(reader, readerRefresh);
    needsRedraw = false;
}

// ═══════════════════════════════════════════════════════════════════
// Menu overlay (redesigned)
// ═══════════════════════════════════════════════════════════════════

static void drawMenuOverlay() {
    ui_reader_menu_draw(reader);
    needsRedraw = false;
}

static void drawGotoScreen() {
    ui_reader_goto_draw(reader);
    needsRedraw = false;
}

// ═══════════════════════════════════════════════════════════════════
// TOC screen
// ═══════════════════════════════════════════════════════════════════

static void drawTocScreen() {
    ui_reader_toc_draw(reader, tocScroll);
    needsRedraw = false;
}

// ═══════════════════════════════════════════════════════════════════
// Bookmarks screen
// ═══════════════════════════════════════════════════════════════════

static void drawBookmarksScreen() {
    ui_reader_bookmarks_draw(reader, bmScroll);
    needsRedraw = false;
}

// ═══════════════════════════════════════════════════════════════════
// Settings screen (delegated to ui/ui_settings)
// ═══════════════════════════════════════════════════════════════════

static void drawSettingsScreen() {
    ui_settings_draw(settingsSoftRefreshOnce);
    needsRedraw = false;
}

// ═══════════════════════════════════════════════════════════════════
// OTA Update screen (delegated to ui/ui_update)
// ═══════════════════════════════════════════════════════════════════

static void drawOtaScreen() {
    ui_ota_draw(otaState);
    needsRedraw = false;
}

// ═══════════════════════════════════════════════════════════════════
// WiFi Upload screen (delegated to ui/ui_update)
// ═══════════════════════════════════════════════════════════════════

static void drawWifiScreen() {
    ui_wifi_draw();
    needsRedraw = false;
}

static void drawHelpScreen() {
    ui_help_draw();
    needsRedraw = false;
}


// ═══════════════════════════════════════════════════════════════════
// Touch handlers
// ═══════════════════════════════════════════════════════════════════

// Відкрити запис спільного списку: з картки — одразу; з Calibre — докачати (екран «Завантажую»), тоді читати
static String _openError;
bool library_open_entry(int bi) {
    if (bi < 0 || bi >= (int)books.size()) return false;
    BookInfo& b = books[bi];
    _openError = "";
    if (b.remote) {
        _progTitle = b.title;
        _progAuthor = b.author;
        openingProgress("Завантажую з Calibre", 0, true);
        String path, err;
        bool ok = calibre_download(b, path, err, [](int pct) {   // pct < 0 — перевірка: -1 - відсоток
            if (pct >= 0) openingProgress("Завантажую з Calibre", pct, true);
            else openingProgress("Перевіряю книжку", -1 - pct, true);
        });
        if (!ok) {
            _progTitle = "";
            _progShown = false;
            _openError = "Не завантажилось: " + err;
            Serial.printf("CALIBRE: %d не завантажилась: %s\n", b.remoteId, err.c_str());
            firstLibraryDraw = true;          // екран «Завантажую» — стерти повним оновленням
            return false;
        }
        b.remote = false;
        b.filepath = path;
        File f = SD.open(path, FILE_READ);
        if (f) { b.fileSize = f.size(); f.close(); }
        cover_cache_clear();
    }
    Serial.printf("Opening book: %s\n", b.filepath.c_str());
    bool ok = reader.openBook(b.filepath.c_str());
    _progTitle = "";
    if (!ok) _openError = "Книжка не відкрилась";
    return ok;
}

static void handleLibraryTouch(int x, int y) {
    int filter = (int)libraryFilter;
    AppState newState = ui_library_touch(x, y, books, libraryScroll, filter, filteredIndices);
    libraryFilter = (LibraryFilter)filter;

    if (newState == STATE_READER) {
        // First draw after opening a book: use medium refresh for cleaner display
        readerRefresh.fastRefresh = true;
        readerRefresh.pageTurnsSinceFull = settings_get().refreshEveryPages - 1;  // triggers medium refresh
        appState = STATE_READER;
        needsRedraw = true;
        return;
    }

    if (newState == STATE_SETTINGS) {
        settingsSoftRefreshOnce = true;
        appState = STATE_SETTINGS;
        needsRedraw = true;
        return;
    }

    if (newState == STATE_OPDS_BROWSE) {
        appState = STATE_OPDS_BROWSE;
        needsRedraw = true;
        return;
    }

    if (newState == STATE_SD_FORMAT) {
        ui_sdformat_open();
        appState = STATE_SD_FORMAT;
        needsRedraw = true;
        return;
    }

    if (newState == STATE_HELP) {
        ui_help_open(STATE_LIBRARY);
        appState = STATE_HELP;
        needsRedraw = true;
        return;
    }

    if (newState == STATE_SEARCH) {
        ui_search_open(books, filteredIndices, settings_get().librarySortOrder == 1,
                       ui_library_filter_name((int)libraryFilter));
        appState = STATE_SEARCH;
        needsRedraw = true;
        return;
    }

    if (_openError.length()) { _bootWarning = _openError; _openError = ""; }
    needsRedraw = true;
}

static void handleSearchTouch(int x, int y) {
    int open = -1;
    AppState st = ui_search_touch(x, y, &open);
    if (open >= 0) {
        if (library_open_entry(open)) {
            readerRefresh.fastRefresh = true;
            readerRefresh.pageTurnsSinceFull = settings_get().refreshEveryPages - 1;
            appState = STATE_READER;
            needsRedraw = true;
            return;
        }
        ui_search_set_message(_openError);
        _openError = "";
        ui_search_rebuild(filteredIndices);
    }
    if (st == STATE_LIBRARY) { appState = STATE_LIBRARY; firstLibraryDraw = false; }
    needsRedraw = true;
}

static void handleReaderTouch(int x, int y, bool isLongPress) {
    appState = ui_reader_touch(x, y, isLongPress, reader, readerRefresh);
    needsRedraw = true;
}

static void handleMenuTouch(int x, int y) {
    AppState newState = ui_reader_menu_touch(x, y, reader, readerRefresh);
    if (newState == STATE_TOC) ui_reader_toc_open(reader, tocScroll);
    if (newState == STATE_BOOKMARKS) bmScroll = 0;
    if (newState == STATE_HELP) ui_help_open(STATE_MENU);
    appState = newState;
    needsRedraw = true;
}

static void handleGotoTouch(int x, int y) {
    appState = ui_reader_goto_touch(x, y, reader, readerRefresh);
    needsRedraw = true;
}

static void handleTocTouch(int x, int y) {
    appState = ui_reader_toc_touch(x, y, reader, tocScroll, readerRefresh);
    needsRedraw = true;
}

static void handleBookmarksTouch(int x, int y) {
    appState = ui_reader_bookmarks_touch(x, y, reader, bmScroll, readerRefresh);
    needsRedraw = true;
}

static void handleSettingsTouch(int x, int y) {
    AppState newState = ui_settings_touch(x, y, reader, []() { enterDeepSleep(); });
    if (newState == STATE_WIFI) {
        wifi_upload_start();
        lightSleepEnabled = false;  // disable light sleep during WiFi
    }
    if (newState == STATE_OTA_CHECK) {
        lightSleepEnabled = false;  // disable light sleep during OTA
        otaState.phase = OTA_CHECKING;
        otaState.updateAvailable = false;
        otaState.latestVersion = "";
    }
    if (newState == STATE_SETTINGS) {
        settingsSoftRefreshOnce = true;
    }
    if (newState == STATE_READER) {
        readerRefresh.fastRefresh = false;
    }
    appState = newState;
    needsRedraw = true;
}

static void handleOtaTouch(int x, int y) {
    AppState newState = ui_ota_touch(x, y, otaState);
    if (newState != STATE_OTA_CHECK && newState != STATE_WIFI) {
        // Treat this transition as fresh activity so we don't immediately
        // re-enter the idle path after a long OTA check.
        lightSleepEnabled = false;
        lastTouchOrButtonTime = millis();
    }
    if (newState == STATE_SETTINGS) {
        settingsSoftRefreshOnce = true;
    }
    appState = newState;
    needsRedraw = true;
}

static void handleHelpTouch(int x, int y) {
    AppState newState = ui_help_touch(x, y);
    if (newState == STATE_READER || newState == STATE_MENU) readerRefresh.fastRefresh = false;
    appState = newState;
    needsRedraw = true;
}

static void handleSdFormatTouch(int x, int y) {
    appState = ui_sdformat_touch(x, y);
    lastTouchOrButtonTime = millis();
    lastActivity = millis();
    needsRedraw = true;
}

static void handleWifiTouch(int x, int y) {
    AppState newState = ui_wifi_touch(x, y, books, filteredIndices);
    updateFilteredIndices();
    if (newState != STATE_WIFI && newState != STATE_OTA_CHECK) {
        // Reset idle timing after long blocking WiFi flows so the next screen
        // stays interactive.
        lightSleepEnabled = false;
        lastTouchOrButtonTime = millis();
    }
    if (newState == STATE_SETTINGS) {
        settingsSoftRefreshOnce = true;
    }
    appState = newState;
    needsRedraw = true;
}

// ═══════════════════════════════════════════════════════════════════
// Deep sleep
// ═══════════════════════════════════════════════════════════════════

static void enterDeepSleep(bool triggeredByButton) {
    if (Serial) Serial.println("Entering deep sleep...");
    sync_wait_idle();               // фонова синхронізація позиції ще тримає Wi-Fi
    reader.prefetchCancel();        // фонова розкладка наступного розділу — зупинити

    // Save progress whenever a book is open, regardless of which sub-state
    // (reader, menu, TOC, bookmarks, settings) we're currently in.
    if (reader.getTitle().length() > 0) {
        reader.updateReadingTime();
        reader.syncPush();          // верх сторінки → домашній сервер (браузер, Кіра, AlReaderX)
        reader.saveProgress();
    }
    if (wifi_upload_running()) {
        wifi_upload_stop();
    }

    // Persist app state so wake can resume where we left off.
    // Reader sub-screens (menu/TOC/bookmarks) resume to reader.
    // Settings/WiFi/OTA resume to library (transient screens).
    {
        Preferences prefs;
        prefs.begin("ereader", false);

        int resumeState = (int)appState;
        // Collapse reader overlay states back to reader
        if (appState == STATE_MENU || appState == STATE_GOTO || appState == STATE_TOC || appState == STATE_BOOKMARKS) {
            resumeState = (int)STATE_READER;
        }
        if (appState == STATE_HELP) {
            resumeState = (int)(ui_help_return_state() == STATE_LIBRARY ? STATE_LIBRARY : STATE_READER);
        }
        // Transient states resume to library
        if (appState == STATE_WIFI || appState == STATE_OTA_CHECK || appState == STATE_SETTINGS ||
            appState == STATE_OPDS_BROWSE || appState == STATE_OPDS_DOWNLOAD || appState == STATE_SD_FORMAT ||
            appState == STATE_SEARCH) {
            resumeState = (int)STATE_LIBRARY;
        }
        prefs.putInt("sleepState", resumeState);
        prefs.putInt("sleepLibScrl", libraryScroll);

        // Persist open book filepath so we can reopen it on wake
        if (reader.getFilepath().length() > 0) {
            prefs.putString("sleepBook", reader.getFilepath());
        } else {
            prefs.putString("sleepBook", "");
        }

        // Book is stable at sleep time — reset crash guard
        prefs.putInt("crashCount", 0);

        if (Serial) {
            Serial.printf("Sleep: saved state=%d libScrl=%d book=%s\n",
                resumeState, libraryScroll, reader.getFilepath().c_str());
        }
        prefs.end();
    }

    // CRITICAL FIX: Single bounded wait for button release with defensive timeout.
    // Button is active LOW, so we wait for HIGH (released) state.
    if (triggeredByButton) {
        if (Serial) Serial.println("Sleep: waiting for button release (max 1s)...");
        unsigned long waitStart = millis();
        // Wait for HIGH (button released) with 1s timeout
        while (digitalRead(BUTTON_PIN) == LOW && (millis() - waitStart < 1000)) {
            delay(5);  // Faster polling for more responsive check
        }
        if (digitalRead(BUTTON_PIN) == LOW) {
            if (Serial) Serial.println("Sleep: button still LOW after 1s, proceeding anyway");
        } else {
            if (Serial) Serial.println("Sleep: button released");
        }
        delay(50);  // Brief settle time
    }

    // Без Serial.flush(): коли кабель у комп'ютері, а порт ніхто не читає, HWCDC::flush чекає вічно —
    // плата не засинає й не реагує на кнопку (так було 2026-12-20 з пробудженням годинника).
    if (Serial) {
        Serial.println("Sleep: showing sleep image...");
    }

    // Show sleep image (or default screen if no images found)
    display_set_orientation(0);                  // картинка сну й годинник — завжди книжкові
    sleep_image_show_next();
    
    if (Serial) {
        Serial.println("Sleep: display updated");
    }

    battery_track(usb_host_active(), 's', library_sd_mounted());   // облік розряду: перед сном
    delay(50);  // Brief settle time

    armAndDeepSleep();
}

// Скільки секунд таймера до наступного оновлення годинника в сні (0 — без таймера): межа 10 хв + 20 с,
// щоб навіть із похибкою таймера прокинутись уже в «нову» хвилину.
static uint64_t clockSleepUs() {
    if (!clock_valid()) { _armWhy = 'v'; return 0; }
    if (battery_percent() <= 3) { _armWhy = 'b'; return 0; }   // останні краплі — не будити
    _armWhy = 'k';
    time_t now = time(nullptr);
    int32_t want = (int32_t)((now / SLEEP_CLOCK_PERIOD + 1) * SLEEP_CLOCK_PERIOD + 20 - now);
    if (want < 60) want += SLEEP_CLOCK_PERIOD;
    if (_clockTestPeriod) want = _clockTestPeriod;
    _sleptAt = (int32_t)now;
    _sleepWant = want;
    return (uint64_t)((double)want * _rcScale * 1000000.0);
}

static void armAndDeepSleep() {
    // CRITICAL: Disable GPIO wakeup source configured for light sleep.
    // If we don't clear this, the touch INT pin (GPIO 47) can trigger an
    // immediate wake because GPIO wake sources persist across sleep types.
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    // Wake when button goes LOW (active LOW, pressed). Натиснута вже — прокинемось одразу.
    esp_sleep_enable_ext1_wakeup(1ULL << BUTTON_PIN, ESP_EXT1_WAKEUP_ALL_LOW);
    _timerWake = 0;
    if (_dsleepTimerSec) {
        esp_sleep_enable_timer_wakeup((uint64_t)_dsleepTimerSec * 1000000ULL);
        _timerWake = 2;
        _armWhy = 'd';
    } else if (_clockTestPeriod && _clockTestLeft == 0) {     // перевірка скінчилась — повне пробудження
        _clockTestPeriod = 0;
        esp_sleep_enable_timer_wakeup(3000000ULL);
        _timerWake = 2;
    } else if (uint64_t us = clockSleepUs()) {
        if (_clockTestLeft) _clockTestLeft--;
        _armWantSec = _sleepWant;
        esp_sleep_enable_timer_wakeup(us);
        _timerWake = 1;
        if (Serial) Serial.printf("Sleep: годинник — за %ld с (таймер ×%.4f)\n", (long)_sleepWant, _rcScale);
    }
    if (Serial) {
        Serial.println("Sleep: entering deep sleep now");
    }
    delay(20);
    gpio_pullup_en((gpio_num_t)BUTTON_PIN);
    gpio_pulldown_dis((gpio_num_t)BUTTON_PIN);
    esp_task_wdt_reset();
    esp_deep_sleep_start();
}

// Пробудження годинника: час із PCF8563, підлаштувати таймер, перемалювати лише смугу вгорі — і назад у сон.
// Без SD, Wi-Fi, сенсора й сторожа: близько секунди.
// Запобіжник: що б не зависло під час оновлення годинника — за 10 с плата однаково засинає (кнопка й таймер діють)
static void tickDeadline(void*) {
    esp_deep_sleep_start();
}

static void sleepClockTick() {
    unsigned long t0 = millis();
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    esp_sleep_enable_ext1_wakeup(1ULL << BUTTON_PIN, ESP_EXT1_WAKEUP_ALL_LOW);
    esp_sleep_enable_timer_wakeup((uint64_t)SLEEP_CLOCK_PERIOD * 1000000ULL);
    {
        esp_timer_create_args_t a = {};
        a.callback = tickDeadline;
        a.name = "tickdl";
        esp_timer_handle_t h;
        if (esp_timer_create(&a, &h) == ESP_OK) esp_timer_start_once(h, 10 * 1000000ULL);
    }
    pinMode(BUTTON_PIN, INPUT_PULLUP);
    Wire.begin(TOUCH_SDA, TOUCH_SCL);
    bool rtc = clock_from_rtc();
    if (rtc && _sleepWant > 0) {
        int32_t actual = (int32_t)time(nullptr) - _sleptAt;
        if (actual > _sleepWant / 2 && actual < _sleepWant * 2) {
            float measured = (float)_sleepWant * _rcScale / (float)actual;
            _rcScale = constrain(0.6f * _rcScale + 0.4f * measured, 0.8f, 1.25f);
        }
        _tickActual = actual;
        Serial.printf("Clock tick: хотіли %ld с, минуло %ld с → таймер ×%.4f\n", (long)_sleepWant, (long)actual, _rcScale);
    }
    battery_init();
    battery_track(false, 'k', false);            // облік розряду (NVS; картка в цьому пробудженні не вмикається)
    display_init();
    ui_sleep_bar_draw();
    display_update_reader_body(0, 0, display_width(), ui_sleep_bar_height(), true);
    _clockTicks++;
    _tickAt = (int32_t)time(nullptr);
    _clockTickMs = (uint16_t)min(millis(), 65535UL);  // від старту програми до сну
    Serial.printf("Clock tick: %lu мс\n", millis() - t0);
    armAndDeepSleep();
}

// ═══════════════════════════════════════════════════════════════════
// Light Sleep — idle power reduction (~40mA → ~2mA)
// ═══════════════════════════════════════════════════════════════════

static bool lightSleepConfigured = false;
static const unsigned long LIGHT_SLEEP_IDLE_MS = 500; // idle before sleeping

static void configureLightSleep() {
    if (lightSleepConfigured) return;

    // TEMPORARILY DISABLED - debugging button/sleep issue
    // gpio_wakeup_enable((gpio_num_t)TOUCH_INT_PIN, GPIO_INTR_LOW_LEVEL);
    // esp_sleep_enable_gpio_wakeup();
    // gpio_wakeup_enable((gpio_num_t)BUTTON_PIN, GPIO_INTR_LOW_LEVEL);

    lightSleepConfigured = true;
    Serial.println("Light sleep DISABLED for debugging");
}

static bool canEnterLightSleep() {
    // Don't sleep during WiFi-active states
    if (appState == STATE_WIFI || appState == STATE_OTA_CHECK ||
        appState == STATE_OPDS_BROWSE || appState == STATE_OPDS_DOWNLOAD) {
        return false;
    }

    // Don't sleep if WiFi is connected (upload/OTA in progress)
    if (wifi_upload_running()) return false;

    // Don't sleep if light sleep is explicitly disabled
    if (!lightSleepEnabled) return false;

    // Connected to a computer: keep the USB console alive
    if (usb_host_active()) return false;

    // Don't sleep in the first 3 seconds after boot (let display settle)
    if (millis() - bootTime < 3000) return false;

    // Don't sleep if there's a pending redraw
    if (needsRedraw) return false;

    // Don't sleep if we just had input recently
    if (millis() - lastTouchOrButtonTime < LIGHT_SLEEP_IDLE_MS) return false;

    return true;
}

// ═══════════════════════════════════════════════════════════════════
// Arduino setup/loop
// ═══════════════════════════════════════════════════════════════════

void setup() {
    // Дрібні malloc (рядки розбору книжки: імена файлів архіву, маніфест, зміст — ~60 КБ на книжку, а фонова
    // підготовка розділу відкриває її вдруге) — у PSRAM, а не у внутрішню пам'ять: її разом із Wi-Fi лишалось
    // кілька сотень байт, і кадри екрана не малювались (білий екран). Wi-Fi, lwIP, стеки завдань і DMA-буфери
    // просять внутрішню пам'ять явно (heap_caps), тож їх це не зачіпає. Було: усе до 4 КБ — внутрішня.
    heap_caps_malloc_extmem_enable(16);
    Serial.begin(115200);
    // USB-JTAG CDC: after the host has read once, every byte may wait 100 ms when nobody reads —
    // with the port closed and logging on, loop() crawls. Drop output instead; the console raises it for transfers.
    Serial.setTxTimeoutMs(0);
    reader_set_progress(openingProgress);
    delay(100);                      // було 500: кожна мілісекунда до сторінки книжки на старті на виду
    Serial.println("\n=== T5 E-Reader Firmware (Portrait) ===");
    debug_trace_boot_report();
    debug_trace_mark("setup:start");

    esp_sleep_wakeup_cause_t wakeReason = esp_sleep_get_wakeup_cause();
    if (wakeReason == ESP_SLEEP_WAKEUP_TIMER && _timerWake == 1) sleepClockTick();   // не повертається
    bool wakingFromSleep = (wakeReason == ESP_SLEEP_WAKEUP_EXT1 ||
                            wakeReason == ESP_SLEEP_WAKEUP_TIMER);
    Serial.printf("Wakeup cause: %d (fromSleep=%d)\n", (int)wakeReason, wakingFromSleep);
    if (wakeReason != ESP_SLEEP_WAKEUP_TIMER || _timerWake != 1) {   // повне пробудження: підсумок сну — у sleepstat
        _prevTicks = _clockTicks;
        _clockTicks = 0;
    }
    // Холодний старт (RST, увімкнення) з відкритою книжкою — так само одразу в книжку, без гнома
    bool coldResume = false;
    if (!wakingFromSleep) {
        Preferences rp;
        rp.begin("ereader", true);
        coldResume = rp.getInt("sleepState", (int)STATE_LIBRARY) == (int)STATE_READER &&
                     rp.getString("sleepBook", "").length() > 0;
        rp.end();
        Serial.printf("Cold boot: resume book=%d\n", (int)coldResume);
    }
    recordResetReason();
    _mainTask = xTaskGetCurrentTaskHandle();
    wd_beat("setup");                // сторож стежить і за стартом (відкриття книжки після RST теж може зависнути)
    xTaskCreatePinnedToCore(watchdogTask, "wd", 3072, nullptr, 1, nullptr, 0);

    // Top button is sleep / wake; middle button is for page turns.
    // Both are active LOW.
    pinMode(BUTTON_PIN, INPUT_PULLUP);
    // Корпус V6: BOOT (GPIO0) — друга кнопка поруч, «наступна сторінка». GPIO0 — ще й CFG_STR панелі:
    // читається через display_boot_button_pressed(). Strapping-пін: тримати під час скидання — режим
    // прошивки; пробудження з глибокого сну лишається лише на GPIO21 (ext1).
    display_boot_button_init();

    // Set wake cooldown if waking from sleep
    if (wakingFromSleep) {
        wakeCooldownEnd = millis() + 2000;  // No-sleep for 2s after wake
    }

    // Critical: wait for button release before proceeding when waking from sleep.
    // If we don't wait, the still-held button triggers immediate re-sleep.
    if (wakingFromSleep) {
        Serial.println("Wake: waiting for button release...");
        unsigned long waitStart = millis();
        while (digitalRead(BUTTON_PIN) == LOW && millis() - waitStart < 2000) {
            delay(10);
        }
        delay(100);  // Additional debounce
        Serial.println("Wake: button released, proceeding");
    }

    debug_trace_mark("setup:before_display_init");
    battery_init();
    battery_boot_sample();           // напруга «у спокої» — до екрана й картки (облік розряду, battery_track 'b')
    display_init();
    debug_trace_mark("setup:after_display_init");

    if (wakingFromSleep) {
        showWakeFeedback();
    } else if (coldResume) {
        showWakeFeedback("Запускаюсь…");     // RST, увімкнення: одразу видно, що читалка ожила й відкриває книжку
    }

    if (!wakingFromSleep && !coldResume) {
        // Cold boot without an open book: splash (картинка з картки — тому картку спершу)
        library_init();
        display_clear();
        drawGnomeSplash();
        display_update();
    }
    // Wake path: do NOT call display_clear() — the sleep image is still
    // latched on the panel.  The first drawXxxScreen() call will overwrite
    // the framebuffer and push a full refresh, which cleanly replaces the
    // sleep image with the restored UI.

    debug_trace_mark("setup:before_battery_init");
    battery_init();
    debug_trace_mark("setup:after_battery_init");
    Serial.printf("Battery: %.2fV (%d%%)\n", battery_voltage(), battery_percent());

    debug_trace_mark("setup:before_touch_init");
    if (!touch_init()) {
        Serial.println("WARNING: Touch not available");
    }
    debug_trace_mark("setup:after_touch_init");
    clock_from_rtc();                                  // годинник на екрані одразу, без мережі

    debug_trace_mark("setup:before_library_init");
    if (!library_sd_mounted() && !library_init()) {
        {   // для діагностики: скільки разів і коли картка не змонтувалась на старті (консоль: resets)
            Preferences d;
            d.begin("diag", false);
            d.putUInt("sdfail", d.getUInt("sdfail", 0) + 1);
            d.end();
        }
        display_fill_screen(15);
        const char* err = "Помилка SD-картки!";
        int ew = display_text_width(err);
        display_draw_text((W - ew) / 2, H / 2 - 20, err, 0);
        const char* hint = "Перевірте картку — спробую ще раз";
        int hw = display_text_width(hint);
        display_draw_text((W - hw) / 2, H / 2 + 40, hint, 6);
        display_update();
    }

    debug_trace_mark("setup:after_library_init");
    settings_init();
    debug_trace_mark("setup:after_settings_init");
    battery_track(usb_host_active(), 'b', library_sd_mounted());   // облік розряду: старт (годинник уже з RTC)
    display_set_font(settings_get().fontSizeLevel, settings_get().serifFont);
    debug_trace_mark("setup:before_library_scan");
    books = library_scan();
    debug_trace_mark("setup:after_library_scan", String(books.size()));
    updateFilteredIndices();
    cover_cache_clear();
    wifi_upload_init();
    wifi_upload_set_reader(&reader);

    // Restore state from before deep sleep (or the book open at RST), or default to library
    if (wakingFromSleep || coldResume) {
        Preferences prefs;
        prefs.begin("ereader", true);  // read-only
        int savedState = prefs.getInt("sleepState", (int)STATE_LIBRARY);
        libraryScroll = prefs.getInt("sleepLibScrl", 0);
        String savedBook = prefs.getString("sleepBook", "");
        prefs.end();

        Serial.printf("Wake: restoring state=%d libScrl=%d book=%s\n",
            savedState, libraryScroll, savedBook.c_str());

        // Clamp libraryScroll to valid range
        if (libraryScroll < 0) libraryScroll = 0;
        if (libraryScroll >= (int)books.size()) libraryScroll = 0;

        bool resumedReader = false;
        if (savedState == (int)STATE_READER && savedBook.length() > 0) {
            debug_trace_mark("wake:before_openBook", savedBook);
            // ── Crash guard: increment count BEFORE the risky openBook call ──
            {
                Preferences cgPrefs;
                cgPrefs.begin("ereader", false);
                int crashCount = cgPrefs.getInt("crashCount", 0);
                crashCount++;
                cgPrefs.putInt("crashCount", crashCount);
                cgPrefs.end();

                if (crashCount >= 2) {
                    Serial.println("Crash guard triggered: clearing saved book");
                    Preferences clrPrefs;
                    clrPrefs.begin("ereader", false);
                    clrPrefs.putString("sleepBook", "");
                    clrPrefs.putInt("crashCount", 0);
                    clrPrefs.end();
                    savedBook = "";
                }
            }

            if (savedBook.length() > 0) {
                // Reopen the book — openBook() calls loadProgress() internally,
                // which restores chapter + page from the progress JSON on SD.
                if (reader.openBook(savedBook.c_str())) {
                    debug_trace_mark("wake:after_openBook", savedBook);
                    // Book opened successfully — reset crash guard
                    Preferences okPrefs;
                    okPrefs.begin("ereader", false);
                    okPrefs.putInt("crashCount", 0);
                    okPrefs.end();

                    appState = STATE_READER;
                    readerRefresh.fastRefresh = false;
                    readerRefresh.forceFullRefresh = true;
                    readerRefresh.pageTurnsSinceFull = 0;
                    resumedReader = true;
                    Serial.printf("Wake: resumed reader — %s ch%d pg%d\n",
                        reader.getTitle().c_str(),
                        reader.getCurrentChapter(), reader.getCurrentPage());
                } else {
                    Serial.printf("Wake: failed to reopen %s, falling back to library\n",
                        savedBook.c_str());
                }
            }
        }

        if (!resumedReader) {
            appState = STATE_LIBRARY;
        }
        debug_trace_mark("wake:post_restore", String((int)appState));

        // Draw the restored screen immediately after the wake banner so the
        // user gets instant acknowledgement first, then the restored content.
        firstLibraryDraw = true;
        needsRedraw = true;
        if (appState == STATE_READER) {
            debug_trace_mark("wake:before_draw_reader");
            drawReaderScreen();
            debug_trace_mark("wake:after_draw_reader");
        } else {
            debug_trace_mark("wake:before_draw_library");
            drawLibraryScreen();
            debug_trace_mark("wake:after_draw_library");
        }
        needsRedraw = false;
        Serial.println("Wake: immediate screen draw complete");
    } else {
        appState = STATE_LIBRARY;
        needsRedraw = true;
    }

    lastActivity = millis();
    lastTouchOrButtonTime = millis();
    bootTime = millis();

    // Configure light sleep with GPIO wakeup
    configureLightSleep();

    debug_trace_mark("setup:complete");
    Serial.println("Setup complete");
}

// Helper: advance or go back one page via the physical button
static void buttonPageForward() {
    lastActivity = millis();
    if (appState == STATE_SEARCH) {
        if (ui_search_turn(1)) needsRedraw = true;
    } else if (appState == STATE_HELP) {
        if (ui_help_turn(1)) needsRedraw = true;
    } else if (appState == STATE_TOC) {
        if (ui_reader_toc_turn(reader, tocScroll, 1)) needsRedraw = true;
    } else if (appState == STATE_BOOKMARKS) {
        if (ui_reader_bookmarks_turn(reader, bmScroll, 1)) needsRedraw = true;
    } else if (appState == STATE_SETTINGS) {
        if (ui_settings_turn(1)) needsRedraw = true;
    } else if (appState == STATE_OPDS_BROWSE) {
        if (opds_store_turn(1)) needsRedraw = true;
    } else if (appState == STATE_READER) {
        if (reader.nextPage()) {
            readerRefresh.fastRefresh = !reader.didChapterChange();
            if (reader.didChapterChange()) readerRefresh.chapterJump = true;
            needsRedraw = true;
        }
    } else if (appState == STATE_LIBRARY && !filteredIndices.empty()) {
        int numVis = (int)filteredIndices.size();
        int itemsPerPage = ui_library_per_page(books, (int)libraryFilter);   // як малює бібліотека
        if (libraryScroll + itemsPerPage < numVis) {
            libraryScroll += itemsPerPage;
            needsRedraw = true;
        }
    }
}

static void buttonPageBackward() {
    lastActivity = millis();
    if (appState == STATE_SEARCH) {
        if (ui_search_turn(-1)) needsRedraw = true;
    } else if (appState == STATE_HELP) {
        if (ui_help_turn(-1)) needsRedraw = true;
    } else if (appState == STATE_TOC) {
        if (ui_reader_toc_turn(reader, tocScroll, -1)) needsRedraw = true;
    } else if (appState == STATE_BOOKMARKS) {
        if (ui_reader_bookmarks_turn(reader, bmScroll, -1)) needsRedraw = true;
    } else if (appState == STATE_SETTINGS) {
        if (ui_settings_turn(-1)) needsRedraw = true;
    } else if (appState == STATE_OPDS_BROWSE) {
        if (opds_store_turn(-1)) needsRedraw = true;
    } else if (appState == STATE_READER) {
        if (reader.prevPage()) {
            readerRefresh.fastRefresh = !reader.didChapterChange();
            if (reader.didChapterChange()) readerRefresh.chapterJump = true;
            needsRedraw = true;
        }
    } else if (appState == STATE_LIBRARY && !filteredIndices.empty()) {
        int itemsPerPage = ui_library_per_page(books, (int)libraryFilter);   // як малює бібліотека
        if (libraryScroll > 0) {
            libraryScroll -= itemsPerPage;
            if (libraryScroll < 0) libraryScroll = 0;
            needsRedraw = true;
        }
    }
}

void debug_jump(int spine, const String& quote) {
    unsigned long t0 = millis();
    bool ok = reader.jumpToQuote(spine, quote);
    Serial.printf("JUMP %s %lums page=%d\n", ok ? "OK" : "FAIL", millis() - t0, reader.getCurrentPage());
    needsRedraw = true;
}

static unsigned long _sdHoldUntil = 0;     // консоль sddrop N: N секунд не монтувати (щоб побачити екран)

void debug_sd_drop(int holdSec, int fakeStatus) {
    _sdHoldUntil = millis() + holdSec * 1000UL;
    library_sd_unmount();
    if (fakeStatus >= 0) library_sd_fake_status((SdStatus)fakeStatus);
    books.clear();
    updateFilteredIndices();
    appState = STATE_LIBRARY;
    needsRedraw = true;
}

void debug_sleep_stat() {
    time_t now = time(nullptr);
    Serial.printf("SLEEPSTAT armed=%c want=%lds ticks=%u lastTick=%lds ago actual=%lds tickMs=%u scale=%.4f wake=%d\n",
                  _armWhy, (long)_armWantSec, _prevTicks, _tickAt ? (long)(now - _tickAt) : -1L, (long)_tickActual,
                  _clockTickMs, _rcScale, (int)esp_sleep_get_wakeup_cause());
}

void debug_deep_sleep(int sec) {
    _dsleepTimerSec = sec > 0 ? sec : 0;
    _clockTestPeriod = sec < 0 ? -sec : 0;    // dsleep -N: годинник у сні кожні N с, 3 рази, тоді повне пробудження
    _clockTestLeft = sec < 0 ? 3 : 0;
    enterDeepSleep(false);
}

void debug_open(const String& path) {
    bool ok = reader.openBook(path.c_str());
    if (ok) { appState = STATE_READER; needsRedraw = true; }
    Serial.printf("OPEN %s %s\n", ok ? "OK" : "FAIL", path.c_str());
}

void debug_dump_page() {
    const auto& lines = reader.getPageLines();
    Serial.printf("PAGE ch=%d page=%d/%d lines=%d\n", reader.getCurrentChapter(), reader.getCurrentPage(),
                  reader.getTotalPages(), (int)lines.size());
    for (const auto& l : lines) { Serial.print("|"); Serial.print(l); Serial.println("|"); }
}

// Каталог: «__BACK__» від дотику до «< Назад» (чи довгого BOOT) — у бібліотеку, оновивши її
static void opdsAfterTouch() {
    OpdsStoreState& os = opds_store_state();
    if (os.openPath.length()) {                  // книжка з каталогу: щойно завантажена чи вже була — читати
        String path = os.openPath;
        os.openPath = "";
        if (opds_store_needs_library_refresh()) {
            books = library_scan();
            updateFilteredIndices();
            cover_cache_clear();
            opds_store_clear_refresh_flag();
        }
        int bi = -1;
        for (int i = 0; i < (int)books.size(); i++)
            if (!books[i].remote && books[i].filepath == path) { bi = i; break; }
        bool ok = bi >= 0 ? library_open_entry(bi) : reader.openBook(path.c_str());
        Serial.printf("STORE: відкрити %s — %s\n", path.c_str(), ok ? "OK" : "не відкрилась");
        if (ok) {
            readerRefresh.fastRefresh = true;
            readerRefresh.pageTurnsSinceFull = settings_get().refreshEveryPages - 1;
            appState = STATE_READER;
            needsRedraw = true;
            return;
        }
        os.statusMsg = "Книжка не відкрилась";
    }
    if (os.statusMsg == "__BACK__") {
        os.statusMsg = "";
        if (opds_store_needs_library_refresh()) {
            books = library_scan();
            updateFilteredIndices();   // інакше нові книжки не видно до перезапуску
            cover_cache_clear();
            opds_store_clear_refresh_flag();
        }
        appState = STATE_LIBRARY;
    }
    needsRedraw = true;
}

// Довге натискання BOOT — «Esc»: на рівень вище
static void escapeLevel() {
    lastActivity = millis();
    Serial.printf("BOOT long — вихід на рівень вище (state=%d)\n", (int)appState);
    switch (appState) {
        case STATE_READER:                       // книжка → бібліотека (як «Бібліотека» в меню)
            reader.saveProgress();
            reader.closeBook();
            appState = STATE_LIBRARY;
            needsRedraw = true;
            break;
        case STATE_SEARCH:                       // пошук: на рівень плиток вище, з кореня — у бібліотеку
            if (!ui_search_up()) appState = STATE_LIBRARY;
            needsRedraw = true;
            break;
        case STATE_MENU: case STATE_GOTO: case STATE_TOC: case STATE_BOOKMARKS:
            appState = STATE_READER;             // меню, зміст, закладки → назад у книжку
            readerRefresh.fastRefresh = false;
            needsRedraw = true;
            break;
        case STATE_SETTINGS:                     // як «[ Назад ]»: у книжку, якщо відкрита, інакше в бібліотеку
            handleSettingsTouch(W / 2, H - 20);
            break;
        case STATE_WIFI:
            handleWifiTouch(W / 2, H - 20);
            break;
        case STATE_OTA_CHECK:
            handleOtaTouch(W / 2, H - 20);
            break;
        case STATE_SD_FORMAT:                    // як «Скасувати»
            appState = STATE_LIBRARY;
            needsRedraw = true;
            break;
        case STATE_HELP:                         // як «[ Закрити ]»
            handleHelpTouch(W / 2, H - 10);
            break;
        case STATE_OPDS_BROWSE: {                // каталог: на рівень вище, з кореня — у бібліотеку
            OpdsStoreState& os = opds_store_state();
            if (!os.navStack.empty()) opds_store_handle_touch(10, H - 10);   // «< Назад» унизу
            else os.statusMsg = "__BACK__";
            opdsAfterTouch();
            break;
        }
        default: break;
    }
}

// Дотик у точці (x, y) — і пальцем, і «тапом» кнопки (ui_focus)
static void dispatchTap(int tx, int ty) {
    switch (appState) {
        case STATE_LIBRARY:   handleLibraryTouch(tx, ty);           break;
        case STATE_READER:    handleReaderTouch(tx, ty, false);     break;
        case STATE_MENU:      handleMenuTouch(tx, ty);              break;
        case STATE_GOTO:      handleGotoTouch(tx, ty);              break;
        case STATE_TOC:       handleTocTouch(tx, ty);               break;
        case STATE_BOOKMARKS: handleBookmarksTouch(tx, ty);         break;
        case STATE_SETTINGS:  handleSettingsTouch(tx, ty);          break;
        case STATE_OTA_CHECK: handleOtaTouch(tx, ty);               break;
        case STATE_WIFI:      handleWifiTouch(tx, ty);              break;
        case STATE_HELP:      handleHelpTouch(tx, ty);              break;
        case STATE_SD_FORMAT: handleSdFormatTouch(tx, ty);          break;
        case STATE_SEARCH:    handleSearchTouch(tx, ty);            break;
        case STATE_OPDS_BROWSE:
        case STATE_OPDS_DOWNLOAD:
            opds_store_handle_touch(tx, ty);
            opdsAfterTouch();
            break;
        default: break;
    }
}

// Кнопки поза книжкою: нижня (BOOT) — позначка на наступний елемент (по колу), верхня (IO21) — «тапнути»
// вибраний, подвійна верхня — позначка на попередній. У книжці — як і раніше, сторінки.
static bool focusScreen() {
    return appState != STATE_READER && appState != STATE_BOOT && appState != STATE_OPDS_DOWNLOAD;
}

static void buttonDown() {                       // BOOT коротко
    lastActivity = millis();
    if (!focusScreen()) { buttonPageForward(); return; }
    int r = focus_move(1);
    if (r == 2) needsRedraw = true;
    else if (r == 0) buttonPageForward();        // екран без елементів — як раніше
}

static void buttonUpSingle() {                   // IO21 одне натискання
    lastActivity = millis();
    if (!focusScreen()) { buttonPageBackward(); return; }
    int x, y;
    if (!focus_target(x, y)) { buttonPageBackward(); return; }
    if (!focus_visible()) { needsRedraw = true; return; }   // позначки на екрані немає — спершу показати
    Serial.printf("FOCUS: тап кнопкою %d,%d (state=%d)\n", x, y, (int)appState);
    dispatchTap(x, y);
}

static void buttonUpDouble() {                   // IO21 двічі
    lastActivity = millis();
    if (appState == STATE_READER) {              // у книжці — меню, як дотик посередині сторінки
        Serial.println("BUTTON: двічі верхня — меню книжки");
        dispatchTap(W / 2, H / 2);
        return;
    }
    if (!focusScreen()) { buttonPageForward(); return; }
    int r = focus_next_group();                  // до наступної групи (вкладки, нижні кнопки, «Далі»…)
    if (r == 2) needsRedraw = true;
    else if (r == 0) buttonPageForward();
}

void loop() {
    wd_beat("console");
    debug_console_poll((int)appState);
    if (appState == STATE_WIFI) {
        wifi_upload_handle();

        // Periodic redraw during connection phase for animation.
        static unsigned long lastWifiRedraw = 0;
        if (wifi_upload_connecting() && millis() - lastWifiRedraw >= 500) {
            needsRedraw = true;
            lastWifiRedraw = millis();
        }

        // Also redraw once on error state transition.
        static bool shownWifiError = false;
        if (wifi_upload_has_error()) {
            if (!shownWifiError) {
                needsRedraw = true;
                shownWifiError = true;
            }
        } else {
            shownWifiError = false;
        }
    }

    // Poll top button (GPIO 21): single=next page, double=prev page, hold=sleep — active LOW
    wd_beat("button");
    bool btnPressed = (digitalRead(BUTTON_PIN) == LOW);
    {   // діагностика: кожна зміна стану кнопки — у журнал
        static int lastRaw = -1;
        if ((int)btnPressed != lastRaw) {
            Serial.printf("BTN %s t=%lu\n", btnPressed ? "LOW" : "HIGH", millis());
            lastRaw = btnPressed;
        }
    }
    if (btnPressed && !btnWasPressed) {
        // Fresh press
        btnDownTime = millis();
        lastTouchOrButtonTime = millis();
    } else if (btnPressed && btnWasPressed) {
        // Still held — check for long-press sleep trigger
        unsigned long heldMs = millis() - btnDownTime;
        // Only allow sleep after wake cooldown expires
        if (heldMs >= BUTTON_POWER_MS && millis() >= wakeCooldownEnd) {
            Serial.println("Top button long-press — entering deep sleep");
            btnPressCount = 0;  // clear any queued presses
            enterDeepSleep(true);
        }
    } else if (!btnPressed && btnWasPressed) {
        // Released — only count as tap if it wasn't a long-press
        unsigned long heldMs = millis() - btnDownTime;
        if (heldMs >= BUTTON_DEBOUNCE_MS && heldMs < BUTTON_POWER_MS) {
            btnPressCount++;
            lastBtnReleaseTime = millis();
        }
    }
    btnWasPressed = btnPressed;

    // Virtual presses from the USB debug console
    if (int vb = debug_console_take_button()) {
        btnPressCount = vb;
        lastBtnReleaseTime = millis() - DOUBLE_PRESS_WINDOW_MS;
    }

    // Портретно BOOT (GPIO0) — нижня кнопка: коротке — наступна сторінка (довге ігноруємо).
    // IO21 — верхня: коротке — попередня, подвійне — наступна, довге — сон.
    {
        static bool bootWas = false;
        static unsigned long bootDown = 0;
        static bool bootLongDone = false;
        bool bootPressed = display_boot_button_pressed();
        if (bootPressed && !bootWas) {
            bootDown = millis();
            bootLongDone = false;
            lastTouchOrButtonTime = millis();
        } else if (bootPressed && bootWas && !bootLongDone && millis() - bootDown >= BUTTON_POWER_MS) {
            bootLongDone = true;                 // довге — одразу, ще поки тримають
            escapeLevel();
        } else if (!bootPressed && bootWas) {
            unsigned long held = millis() - bootDown;
            if (!bootLongDone && held >= BUTTON_DEBOUNCE_MS && held < BUTTON_POWER_MS && millis() >= wakeCooldownEnd) {
                Serial.println("BOOT button — next page / next element");
                buttonDown();
            }
        }
        bootWas = bootPressed;
        if (int vb = debug_console_take_boot()) {
            if (vb < 0) escapeLevel();           // консоль: boot -1 — довге натискання
            else while (vb--) buttonDown();
        }
    }

    // Resolve single vs double press after the window expires
    if (btnPressCount > 0 && !btnPressed &&
        (millis() - lastBtnReleaseTime >= DOUBLE_PRESS_WINDOW_MS)) {
        if (btnPressCount >= 2) {
            Serial.println("Top button double-press — next page / previous element");
            buttonUpDouble();
        } else {
            Serial.println("Top button single-press — previous page / activate element");
            buttonUpSingle();
        }
        btnPressCount = 0;
    }

    // Poll touch with long-press detection
    static bool lastTouchState = false;
    static TouchPoint lastTouchPt;

    TouchPoint currentPt;
    wd_beat("touch");
    bool currentTouch = touch_read(currentPt);
    wd_beat("touch-done");

    if (currentTouch && !lastTouchState) {
        // Touch down
        lastTouchPt = currentPt;
        touchDownTime = millis();
        touchHandled = false;
        lastTouchOrButtonTime = millis();
    } else if (currentTouch && lastTouchState) {
        // Touch held — keep awake
        lastTouchOrButtonTime = millis();
    } else if (!currentTouch && lastTouchState) {
        // Touch up — process tap or swipe
        lastActivity = millis();

        if (!touchHandled) {
            int tx = lastTouchPt.x;
            int ty = lastTouchPt.y;
            int dx = 0;
            int dy = 0;
            int absDx = 0;
            int absDy = 0;
            unsigned long duration = millis() - touchDownTime;
            bool isLongPress = (duration >= LONG_PRESS_MS);
            Serial.printf("TOUCH %d,%d %lums state=%d\n", tx, ty, duration, (int)appState);

            // Detect horizontal swipe in reader and library modes.
            // We only have a valid end coordinate while the finger is still down;
            // on release currentPt may be stale/undefined, so treat release as tap
            // unless/until we add explicit move tracking.
            bool swipeHandled = false;
            if (absDx > 60 && absDy < 80) {
                if (appState == STATE_READER) {
                    if (dx < 0) {
                        // Swipe left → next page
                        if (reader.nextPage()) {
                            readerRefresh.fastRefresh = !reader.didChapterChange();
                            if (reader.didChapterChange()) readerRefresh.chapterJump = true;
                            needsRedraw = true;
                        }
                        swipeHandled = true;
                    } else {
                        // Swipe right → prev page
                        if (reader.prevPage()) {
                            readerRefresh.fastRefresh = !reader.didChapterChange();
                            if (reader.didChapterChange()) readerRefresh.chapterJump = true;
                            needsRedraw = true;
                        }
                        swipeHandled = true;
                    }
                } else if (appState == STATE_LIBRARY && !filteredIndices.empty()) {
                    // Library swipe: compute items per page for current view mode
                    int numVis = (int)filteredIndices.size();
                    int itemsPerPage = ui_library_per_page(books, (int)libraryFilter);   // як малює бібліотека
                    if (dx < 0) {
                        if (libraryScroll + itemsPerPage < numVis) {
                            libraryScroll += itemsPerPage;
                            needsRedraw = true;
                        }
                        swipeHandled = true;
                    } else {
                        if (libraryScroll > 0) {
                            libraryScroll -= itemsPerPage;
                            if (libraryScroll < 0) libraryScroll = 0;
                            needsRedraw = true;
                        }
                        swipeHandled = true;
                    }
                }
            }

            // Fall back to tap handling if not a swipe
            if (!swipeHandled) {
                if (appState == STATE_READER) handleReaderTouch(tx, ty, isLongPress);
                else dispatchTap(tx, ty);
            }
        }
    }
    lastTouchState = currentTouch;

    if (appState == STATE_OTA_CHECK && otaState.phase == OTA_CHECKING && !needsRedraw) {
        ui_ota_tick(otaState);
        needsRedraw = true;
    }

    {   // крок «малювання» з назвою екрана — щоб зависання показувало, що саме малювали
        static const char* drawStage[] = {"draw:boot", "draw:library", "draw:reader", "draw:wifi", "draw:menu",
                                          "draw:goto", "draw:toc", "draw:bookmarks", "draw:settings", "draw:ota",
                                          "draw:opds", "draw:opds-dl", "draw:help", "draw:sd-format", "draw:search"};
        int st = (int)appState;
        wd_beat(st >= 0 && st < 15 ? drawStage[st] : "draw");
    }
    // Картка не змонтувалась — у бібліотеці пробувати знову кожні 3 с; вдалося — пересканувати
    if (!library_sd_mounted() && appState == STATE_LIBRARY && (long)(millis() - _sdHoldUntil) >= 0) {
        static unsigned long lastSdTry = 0;
        if (millis() - lastSdTry > 3000) {
            wd_beat("sd-remount");
            static SdStatus shown = SD_STATUS_NO_CARD;
            if (library_init(1)) {
                Serial.println("SD card: змонтована повторно, сканую бібліотеку");
                settings_init();             // на старті без картки були заводські/копія — справжні тепер на картці
                display_set_font(settings_get().fontSizeLevel, settings_get().serifFont);
                books = library_scan();
                updateFilteredIndices();
                libraryScroll = 0;
                needsRedraw = true;
            } else if (library_sd_status() != shown) {
                needsRedraw = true;          // інша причина — інший напис (наприклад, з'явилась кнопка «Форматувати…»)
            }
            shown = library_sd_status();
            lastSdTry = millis();
        }
    }
    if (appState == STATE_READER && reader.getFilepath() != _lastReaderBook)
        _lastReaderBook = reader.getFilepath();
    // Redraw if needed
    if (needsRedraw) {
        applyOrientation();
        focus_prepare((int)appState);            // екран назве свої елементи для кнопок (ui_focus)
        switch (appState) {
            case STATE_LIBRARY:   drawLibraryScreen();   break;
            case STATE_READER:    drawReaderScreen();    break;
            case STATE_MENU:      drawMenuOverlay();     break;
            case STATE_GOTO:      drawGotoScreen();      break;
            case STATE_TOC:       drawTocScreen();       break;
            case STATE_BOOKMARKS: drawBookmarksScreen(); break;
            case STATE_SETTINGS:  drawSettingsScreen();  break;
            case STATE_OTA_CHECK: drawOtaScreen();       break;
            case STATE_WIFI:      drawWifiScreen();      break;
            case STATE_HELP:      drawHelpScreen();      break;
            case STATE_SD_FORMAT: ui_sdformat_draw(); needsRedraw = false; break;
            case STATE_SEARCH:    ui_search_draw();   needsRedraw = false; break;
            case STATE_OPDS_BROWSE:
            case STATE_OPDS_DOWNLOAD:
                opds_store_draw();
                needsRedraw = false;
                break;
            default: break;
        }
    }

    // Годинник у куті: нова хвилина — оновити лише його (застиглий час — ознака, що читалка зависла)
    if (!needsRedraw) {
        clock_rtc_tick();
        if (appState == STATE_READER && !settings_get().fullscreen) ui_status_tick(ui_reader_header_right(), HEADER_HEIGHT - 18, false, 15, 2);
        else if (appState == STATE_LIBRARY) ui_status_tick(W - MARGIN_X, HEADER_HEIGHT - 18, true, 2, 1, true);
    }

    // Наступний розділ — у фоні, поки людина читає цей (1,5 с без дотиків після сторінки)
    if (appState == STATE_READER && !needsRedraw && millis() - lastTouchOrButtonTime > 1500) reader.prefetchTick();

    // Малюнки Кіри для старту й сну: раз на 6 годин (за годинником з сервера), коли людина не торкається
    {
        int f = 0, k = 0;
        if (sync_art_take(f, k) && clock_valid()) {
            Preferences ap;
            ap.begin("ereader", false);
            ap.putUInt("artT", (uint32_t)time(nullptr));
            ap.end();
        }
        static unsigned long lastArtCheck = 0;
        if ((appState == STATE_LIBRARY || appState == STATE_READER) && !needsRedraw && clock_valid() &&
            library_sd_mounted() && millis() - lastTouchOrButtonTime > 3000 && millis() - lastArtCheck > 60000) {
            lastArtCheck = millis();
            Preferences ap;
            ap.begin("ereader", true);
            uint32_t artT = ap.getUInt("artT", 0);
            ap.end();
            if ((uint32_t)time(nullptr) - artT > 6u * 3600u) sync_art_async(8);
        }
    }

    // Перелік Calibre: оновлювати у фоні, поки людина в бібліотеці чи пошуку (не частіше ніж раз на 10 хв)
    if ((appState == STATE_LIBRARY || appState == STATE_SEARCH) && !needsRedraw && library_sd_mounted())
        calibre_index_refresh();
    if (calibre_index_poll(books)) {
        updateFilteredIndices();
        if (libraryScroll >= (int)filteredIndices.size()) libraryScroll = 0;
        if (appState == STATE_SEARCH) ui_search_rebuild(filteredIndices);
        if (appState == STATE_LIBRARY || appState == STATE_SEARCH) needsRedraw = true;
    }

    // Де ми: книжка чи бібліотека — у NVS при кожному переході (лише тоді), щоб холодний старт
    // (RST, увімкнення) відкрив ту саму книжку, як після сну
    {
        bool inBook = reader.getFilepath().length() > 0 &&
                      (appState == STATE_READER || appState == STATE_MENU || appState == STATE_GOTO ||
                       appState == STATE_TOC || appState == STATE_BOOKMARKS ||
                       (appState == STATE_HELP && ui_help_return_state() != STATE_LIBRARY));
        bool inLib = appState == STATE_LIBRARY;
        static int savedKind = -1;          // 1 — книжка, 0 — бібліотека
        static String savedBook;
        int kind = inBook ? 1 : (inLib ? 0 : savedKind);
        if (kind >= 0 && (kind != savedKind || (kind == 1 && savedBook != reader.getFilepath()))) {
            Preferences rp;
            rp.begin("ereader", false);
            rp.putInt("sleepState", kind == 1 ? (int)STATE_READER : (int)STATE_LIBRARY);
            if (kind == 1) rp.putString("sleepBook", reader.getFilepath());
            rp.end();
            savedKind = kind;
            savedBook = kind == 1 ? reader.getFilepath() : String("");
        }
    }

    // Позиція з сервера — у фоні, коли сторінка вже на екрані
    if (!needsRedraw && appState == STATE_READER && reader.getFilepath().length() && sync_idle() &&
        reader.takeSyncPending())
        sync_pull_async(sync_book_id(reader.getFilepath()));
    {
        int id = -1;
        RemotePos rp;
        if (sync_pull_take(id, rp) && reader.getFilepath().length() && sync_book_id(reader.getFilepath()) == id) {
            if (reader.userMoved()) Serial.println("SYNC: поки чекали сервер, гортали — лишаю як є");
            else if (reader.applyRemotePos(rp)) {
                readerRefresh.fastRefresh = false;
                readerRefresh.forceFullRefresh = true;
                needsRedraw = true;
            }
        }
    }

    // Pre-caching removed — lines are stored on SD card now

    {   // облік розряду наяву: раз на хвилину — режим (зарядку зняли/поставили) видно швидко; журнал /books/.battery.csv — раз на 10 хв
        static unsigned long lastBat = 0;
        if (millis() - lastBat > 60000UL) {
            lastBat = millis();
            wd_beat("battery");
            battery_track(usb_host_active(), 'a', library_sd_mounted());
        }
    }

    wd_beat("sleep-check");
    // Deep sleep check
    unsigned long sleepMs = (unsigned long)settings_get().sleepTimeoutMin * 60UL * 1000UL;
    if (millis() - lastActivity > sleepMs && !usb_host_active()) {
        enterDeepSleep();
    }

    // Light sleep instead of busy-wait delay when idle
    if (canEnterLightSleep()) {
        esp_light_sleep_start();
        // Woke up from light sleep — immediately continue to poll touch/button
    } else {
        delay(TOUCH_POLL_MS);
    }
}
