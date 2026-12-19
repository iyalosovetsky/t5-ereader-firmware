#include "ui_status.h"
#include "../display.h"
#include "../battery.h"
#include "../settings.h"
#include "config.h"
#include <sys/time.h>
#include <time.h>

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
    // дні від 1970-01-01 (UTC) без timegm
    int yy = y - (month < 2), era = yy / 400, yoe = yy - era * 400;
    int mp = (month + 10) % 12, doy = (153 * mp + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long days = (long)era * 146097 + doe - 719468;
    struct timeval tv = {(time_t)(days * 86400L + hh * 3600 + mm * 60 + ss), 0};
    bool was = clock_valid();
    long drift = was ? (long)(tv.tv_sec - time(nullptr)) : 0;
    settimeofday(&tv, nullptr);
    ensureTz();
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
