#include "ui_status.h"
#include "../display.h"
#include "../battery.h"
#include "../settings.h"
#include "config.h"
#include <sys/time.h>
#include <time.h>
#include <Wire.h>
#include <Preferences.h>

static bool _tzSet = false;
static void ensureTz() {
    if (_tzSet) return;
    setenv("TZ", "EET-2EEST,M3.5.0/3,M10.5.0/4", 1);   // Київ
    tzset();
    _tzSet = true;
}

bool clock_valid() {
    return time(nullptr) > 1700000000;
}

// секунди від 1970-01-01 (UTC) без timegm; month — 0..11
static time_t epochOf(int y, int month, int d, int hh, int mm, int ss) {
    int yy = y - (month < 2), era = yy / 400, yoe = yy - era * 400;
    int mp = (month + 10) % 12, doy = (153 * mp + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long days = (long)era * 146097 + doe - 719468;
    return (time_t)(days * 86400L + hh * 3600 + mm * 60 + ss);
}

// ── Апаратний годинник PCF8563 (I2C 0x51, та сама шина, що й сенсор; батарейка MS412FE) ──
// Пишемо в нього UTC з головного циклу (clock_rtc_tick), бо Date приходить у фоновій задачі.
static const uint8_t RTC_ADDR = 0x51;
static volatile bool _rtcDirty = false;
static uint8_t bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }
static int unbcd(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }

bool clock_from_rtc() {
    Preferences pr;
    pr.begin("clock", true);
    bool ours = pr.getBool("rtcSet", false);           // у годинник писали ми (заводський час — випадковий)
    pr.end();
    Wire.beginTransmission(RTC_ADDR);
    Wire.write(0x02);
    if (Wire.endTransmission(false) != 0) { Serial.println("RTC: немає"); return false; }
    uint8_t r[7] = {0};
    if (Wire.requestFrom((int)RTC_ADDR, 7) != 7) { Serial.println("RTC: не читається"); return false; }
    for (int i = 0; i < 7; i++) r[i] = Wire.read();
    bool vl = r[0] & 0x80;                             // напруга падала — час недостовірний
    int y = 2000 + unbcd(r[6]), mo = unbcd(r[5] & 0x1F), d = unbcd(r[3] & 0x3F);
    int hh = unbcd(r[2] & 0x3F), mm = unbcd(r[1] & 0x7F), ss = unbcd(r[0] & 0x7F);
    Serial.printf("RTC: %04d-%02d-%02d %02d:%02d:%02d UTC VL=%d наш=%d\n", y, mo, d, hh, mm, ss, vl, ours);
    if (vl || !ours || y < 2026 || mo < 1 || mo > 12 || d < 1 || d > 31 || hh > 23 || mm > 59 || ss > 59) return false;
    if (clock_valid()) return true;                    // після сну системний час іде сам
    struct timeval tv = {epochOf(y, mo - 1, d, hh, mm, ss), 0};
    settimeofday(&tv, nullptr);
    ensureTz();
    return true;
}

void clock_rtc_tick() {
    if (!_rtcDirty || !clock_valid()) return;
    _rtcDirty = false;
    // чекати межі секунди, щоб не загубити до 1 с
    struct timeval now; gettimeofday(&now, nullptr);
    if (now.tv_usec > 0) { delay((1000000 - now.tv_usec) / 1000 + 1); }
    time_t t = time(nullptr);
    struct tm g; gmtime_r(&t, &g);
    Wire.beginTransmission(RTC_ADDR);
    Wire.write(0x00);
    Wire.write(0x00);                                  // control1: годинник іде, TESTC вимкнено
    Wire.write(0x00);                                  // control2: без переривань
    Wire.write(bcd(g.tm_sec));                         // VL скидається
    Wire.write(bcd(g.tm_min));
    Wire.write(bcd(g.tm_hour));
    Wire.write(bcd(g.tm_mday));
    Wire.write(bcd(g.tm_wday));
    Wire.write(bcd(g.tm_mon + 1));                     // століття 0 = 20xx
    Wire.write(bcd(g.tm_year % 100));
    bool ok = Wire.endTransmission() == 0;
    Serial.printf("RTC: записано %04d-%02d-%02d %02d:%02d:%02d UTC %s\n", g.tm_year + 1900, g.tm_mon + 1,
                  g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec, ok ? "OK" : "ПОМИЛКА");
    if (ok) {
        Preferences pr;
        pr.begin("clock", false);
        if (!pr.getBool("rtcSet", false)) pr.putBool("rtcSet", true);
        pr.end();
    }
}

void clock_set_from_http_date(const String& date) {
    // «Sat, 19 Dec 2026 20:53:14 GMT»
    static const char* MON = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[4] = {0};
    int d = 0, y = 0, hh = 0, mm = 0, ss = 0;
    const char* p = strchr(date.c_str(), ',');
    if (!p || sscanf(p + 1, " %d %3s %d %d:%d:%d", &d, mon, &y, &hh, &mm, &ss) != 6) return;
    const char* m = strstr(MON, mon);
    if (!m || y < 2024) return;
    int month = (m - MON) / 3;                          // 0..11
    struct timeval tv = {epochOf(y, month, d, hh, mm, ss), 0};
    bool was = clock_valid();
    long drift = was ? (long)(tv.tv_sec - time(nullptr)) : 0;
    settimeofday(&tv, nullptr);
    ensureTz();
    static bool rtcSynced = false;                      // раз за запуск і коли розійшлись
    if (!rtcSynced || labs(drift) > 2) { rtcSynced = true; _rtcDirty = true; }
    if (!was || labs(drift) > 2) Serial.printf("CLOCK: %s (було %s, зсув %ld с)\n", date.c_str(), was ? "так" : "ні", drift);
}

static const int BAT_W = 30, BAT_H = 15;

int ui_status_width(int size) {
    display_push_font();
    display_set_font_size(size);
    int w = 0;
    if (clock_valid()) w += display_text_width("00:00") + 16;
    if (settings_get().showBattery) w += BAT_W + 4 + 8 + display_text_width("100%");
    display_pop_font();
    return w;
}

void ui_status_draw(int rightX, int baselineY, bool onDark, int size) {
    display_push_font();
    display_set_font_size(size);
    uint8_t fg = onDark ? 15 : 4;
    int x = rightX;
    if (settings_get().showBattery) {
        int pct = battery_percent();
        char ps[8];
        snprintf(ps, sizeof ps, "%d%%", pct);
        int pw = display_text_width(ps);
        x -= pw;
        display_draw_text(x, baselineY, ps, fg);
        x -= 8 + BAT_W + 4;
        int by = baselineY - BAT_H + 1;                 // значок: корпус, «носик», заповнення за зарядом
        display_draw_rect(x, by, BAT_W, BAT_H, fg);
        display_draw_filled_rect(x + BAT_W, by + 4, 4, BAT_H - 8, fg);
        int fill = (BAT_W - 4) * constrain(pct, 0, 100) / 100;
        if (fill > 0) display_draw_filled_rect(x + 2, by + 2, fill, BAT_H - 4, fg);
    }
    if (clock_valid()) {
        ensureTz();
        time_t now = time(nullptr);
        struct tm t;
        localtime_r(&now, &t);
        char cs[8];
        snprintf(cs, sizeof cs, "%02d:%02d", t.tm_hour, t.tm_min);
        x -= 16 + display_text_width(cs);
        display_draw_text(x, baselineY, cs, fg);
    }
    display_pop_font();
}

bool ui_status_tick(int rightX, int baselineY, bool onDark, uint8_t bg, int size) {
    static int lastMin = -1;
    if (!clock_valid()) return false;
    time_t now = time(nullptr);
    int min = (int)(now / 60);
    if (min == lastMin) return false;                   // перший раз (час щойно став відомим) — теж малювати
    lastMin = min;
    int w = ui_status_width(size) + 8;
    int x = rightX - w, y = baselineY - 34, h = 42;
    display_draw_filled_rect(x, y, w, h, bg);
    ui_status_draw(rightX, baselineY, onDark, size);
    display_update_reader_body(x, y, w, h, false);
    return true;
}
