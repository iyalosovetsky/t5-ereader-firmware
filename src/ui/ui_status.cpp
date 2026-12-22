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
    // і після сну: системний час у сні йде від RC-генератора ESP32 (похибка — відсотки), а PCF8563 — від кварцу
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

// Підпис біля значка: відсотки, або (days) на скільки днів вистачить — коли розряджається й темп уже відомий
static void batteryLabel(char* out, size_t n, int pct, bool days) {
    int d10 = days && battery_mode() == BAT_DISCHARGING ? battery_days_left_x10() : -1;
    if (pct < 0) snprintf(out, n, "заряд.");          // заряджається, а з якого заряду — невідомо
    else if (d10 < 0) snprintf(out, n, "%d%%", pct);
    else if (d10 < 20) snprintf(out, n, "%d,%d дн.", d10 / 10, d10 % 10);
    else snprintf(out, n, "%d дн.", (d10 + 5) / 10);
}

int ui_status_width(int size, bool days) {
    display_push_font();
    display_set_font_size(size);
    int w = 0;
    if (clock_valid()) w += display_text_width("00:00") + 16;
    if (settings_get().showBattery)
        w += BAT_W + 4 + 8 + max(max(display_text_width("100%"), display_text_width("заряд.")), days ? display_text_width("99 дн.") : 0);
    display_pop_font();
    return w;
}

void ui_status_draw(int rightX, int baselineY, bool onDark, int size, bool days) {
    display_push_font();
    display_set_font_size(size);
    uint8_t fg = onDark ? 15 : 4;
    int x = rightX;
    if (settings_get().showBattery) {
        int pct = battery_shown_percent();
        char ps[16];
        batteryLabel(ps, sizeof ps, pct, days);
        if (pct < 0) pct = 50;                          // значок: заряд невідомий — наполовину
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

bool ui_status_tick(int rightX, int baselineY, bool onDark, uint8_t bg, int size, bool days) {
    static int lastMin = -1;
    if (!clock_valid()) return false;
    time_t now = time(nullptr);
    int min = (int)(now / 60);
    if (min == lastMin) return false;                   // перший раз (час щойно став відомим) — теж малювати
    lastMin = min;
    int w = ui_status_width(size, days) + 8;
    int x = rightX - w, y = baselineY - 34, h = 42;
    display_draw_filled_rect(x, y, w, h, bg);
    ui_status_draw(rightX, baselineY, onDark, size, days);
    display_update_reader_body(x, y, w, h, false);
    return true;
}

// ── Смуга сну: великий годинник, дата й батарея у верхніх SLEEP_BAR_H px ──
// Малюється поверх картинки сну; кожні 10 хв плата прокидається на мить і оновлює лише цю смугу.
static const int SLEEP_BAR_H = 112;
int ui_sleep_bar_height() { return SLEEP_BAR_H; }

static uint8_t fbGet(int x, int y) {
    const uint8_t* fb = display_portrait_fb();
    uint8_t b = fb[y * (display_width() / 2) + x / 2];
    return (x & 1) ? (b & 0x0F) : (b >> 4);
}

// Текст шрифтом L, збільшений удвічі (білінійно — краї лишаються згладженими); top — верх великих літер ×2
static int drawTextX2(int x, int top, const char* s, uint8_t fg) {
    display_set_font_size(4);
    int asc = display_font_ascender();
    int w = display_text_width(s) + 2, h = asc + 2;
    display_draw_text(x, top + asc, s, fg);
    uint8_t* src = (uint8_t*)malloc(w * h);
    if (!src) return w * 2;
    for (int y = 0; y < h; y++)
        for (int xx = 0; xx < w; xx++) src[y * w + xx] = fbGet(x + xx, top + y);
    display_draw_filled_rect(x, top, w, h, 15);
    for (int dy = 0; dy < 2 * h; dy++) {
        float sy = (dy + 0.5f) / 2 - 0.5f;
        int y0 = constrain((int)floorf(sy), 0, h - 1), y1 = min(y0 + 1, h - 1);
        float fy = constrain(sy - y0, 0.0f, 1.0f);
        for (int dx = 0; dx < 2 * w; dx++) {
            float sx = (dx + 0.5f) / 2 - 0.5f;
            int x0 = constrain((int)floorf(sx), 0, w - 1), x1 = min(x0 + 1, w - 1);
            float fx = constrain(sx - x0, 0.0f, 1.0f);
            float v = (src[y0 * w + x0] * (1 - fx) + src[y0 * w + x1] * fx) * (1 - fy) +
                      (src[y1 * w + x0] * (1 - fx) + src[y1 * w + x1] * fx) * fy;
            uint8_t g = (uint8_t)(v + 0.5f);
            if (g < 15) display_draw_pixel(x + dx, top + dy, g);
        }
    }
    free(src);
    return w * 2;
}

void ui_sleep_bar_draw() {
    static const char* WD[] = {"нд", "пн", "вт", "ср", "чт", "пт", "сб"};
    static const char* MO[] = {"січня", "лютого", "березня", "квітня", "травня", "червня",
                               "липня", "серпня", "вересня", "жовтня", "листопада", "грудня"};
    int W = display_width();
    display_push_font();
    display_draw_filled_rect(0, 0, W, SLEEP_BAR_H, 15);
    display_draw_hline(24, SLEEP_BAR_H - 2, W - 48, 9);
    bool haveClock = clock_valid();
    int timeRight = 22;
    struct tm t = {};
    if (haveClock) {
        ensureTz();
        time_t now = time(nullptr);
        localtime_r(&now, &t);
        char cs[8];
        snprintf(cs, sizeof cs, "%d:%02d", t.tm_hour, t.tm_min);
        timeRight = 22 + drawTextX2(22, 14, cs, 0);
    }
    // праворуч: батарея (значок і відсоток), під нею — день тижня й дата
    int pct = battery_shown_percent();               // під зарядкою — заряд до неї; невідомий — «заряд.»
    char ps[16];
    if (pct < 0) snprintf(ps, sizeof ps, "заряд.");
    else snprintf(ps, sizeof ps, "%d%%", pct);
    if (pct < 0) pct = 50;
    display_set_font_size(3);
    int right = W - 26, base1 = 50;
    int pw = display_text_width(ps);
    display_draw_text(right - pw, base1, ps, 0);
    const int BW = 52, BH = 26;
    int bx = right - pw - 14 - 6 - BW, by = base1 - BH + 1;
    display_draw_rect(bx, by, BW, BH, 0);
    display_draw_rect(bx + 1, by + 1, BW - 2, BH - 2, 0);
    display_draw_filled_rect(bx + BW, by + 7, 6, BH - 14, 0);
    int fill = (BW - 8) * constrain(pct, 0, 100) / 100;
    if (fill > 0) display_draw_filled_rect(bx + 4, by + 4, fill, BH - 8, 0);
    // місяць — «читалка спить» (увімкнена показує годинник дрібно в заголовку)
    {
        const int R = 15, r = 13;
        int cx = bx - 22 - R, cy = by + BH / 2;
        if (cx - R > timeRight + 8) {
            for (int y = -R; y <= R; y++)
                for (int x = -R; x <= R; x++) {
                    int dx = x - 8, dy = y + 5;
                    if (x * x + y * y <= R * R && dx * dx + dy * dy > r * r) display_draw_pixel(cx + x, cy + y, 0);
                }
        }
    }
    if (haveClock) {
        char ds[40];
        snprintf(ds, sizeof ds, "%s, %d %s", WD[t.tm_wday], t.tm_mday, MO[t.tm_mon]);
        display_set_font_size(2);
        display_draw_text(right - display_text_width(ds), 92, ds, 3);
    }
    display_pop_font();
}
