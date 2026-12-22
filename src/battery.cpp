#include "battery.h"
#include "config.h"
#include <Preferences.h>
#include <SD.h>
#include <time.h>

void battery_init() {
    analogReadResolution(12);
    analogSetAttenuation(ADC_11db);
    pinMode(BATT_PIN, INPUT);
}

// Напруга акумулятора, мВ: середнє з 16 вимірів (одиничний вимір АЦП стрибає на десятки мВ),
// калібрування АЦП з eFuse; дільник на платі 1:2.
int battery_mv() {
    uint32_t sum = 0;
    for (int i = 0; i < 16; i++) sum += analogReadMilliVolts(BATT_PIN);
    return (int)(sum / 16) * 2;
}

float battery_voltage() {
    return battery_mv() / 1000.0f;
}

// Заряд за напругою LiPo (крива розряду; 3,0 В — порожній, 4,2 В — повний), десяті частки відсотка
static int pctX10(int mv) {
    static const int16_t V[] = {3000, 3300, 3500, 3600, 3700, 3750, 3800, 3850, 3900, 4000, 4100, 4200};
    static const int16_t P[] = {   0,   20,   60,  120,  300,  420,  530,  620,  700,  820,  920, 1000};
    if (mv <= V[0]) return 0;
    for (int i = 1; i < (int)(sizeof V / sizeof V[0]); i++)
        if (mv <= V[i]) return P[i - 1] + (P[i] - P[i - 1]) * (mv - V[i - 1]) / (V[i] - V[i - 1]);
    return 1000;
}

int battery_percent() {
    return (pctX10(battery_mv()) + 5) / 10;
}

// ─── Облік розряду ─────────────────────────────────────────────────────
// Режим живлення — за поведінкою напруги (окремого виводу «заряджається» на платі немає: CHRG зарядної
// мікросхеми веде лише до світлодіода): комп'ютер на USB або напруга росте — заряджається; ≥ 4,17 В і не
// падає — заряджено (на зарядці чи щойно знятий); інакше — розряджається. Порівнюємо з виміром щонайменше
// 5 хв тому (між сусідніми — шум). Базу розряду (коли й з яким зарядом почали розряджатись, NVS «bat»,
// переживає сон і перезапуск) переставляємо на «зараз», поки не розряджається; темп = (база − зараз) / час,
// днів лишилось = заряд / темп — за реальним календарем, разом зі сном.
static uint32_t _t0 = 0, _lastT = 0, _refT = 0;
static int _p0 = -1, _lastP = -1, _refMv = -1;
static uint8_t _mode = BAT_DISCHARGING;
static bool _loaded = false;

static void load() {
    if (_loaded) return;
    Preferences p;
    if (p.begin("bat", true)) {
        _t0 = p.getUInt("t0", 0);
        _p0 = p.getInt("p0", -1);
        _lastT = p.getUInt("lt", 0);
        _lastP = p.getInt("lp", -1);
        _refT = p.getUInt("rt", 0);
        _refMv = p.getInt("rv", -1);
        _mode = p.getUChar("md", BAT_DISCHARGING);
        p.end();
    }
    _loaded = true;
}

static void save() {
    Preferences p;
    if (!p.begin("bat", false)) return;
    p.putUInt("t0", _t0);
    p.putInt("p0", _p0);
    p.putUInt("lt", _lastT);
    p.putInt("lp", _lastP);
    p.putUInt("rt", _refT);
    p.putInt("rv", _refMv);
    p.putUChar("md", _mode);
    p.end();
}

static bool timeValid(uint32_t t) { return t > 1700000000UL; }

void battery_track(bool usbPowered, char event, bool sdOk) {
    load();
    uint32_t now = (uint32_t)time(nullptr);
    if (!timeValid(now)) return;                     // годинник ще не встановлено — без часу темп не порахувати
    int mv = battery_mv();
    int p = pctX10(mv);
    bool changed = false;
    bool refOk = _refMv > 0 && timeValid(_refT) && now >= _refT && now - _refT <= 3 * 3600;
    if (!refOk || now - _refT >= 300) {              // режим — за зміною напруги щонайменше за 5 хв
        uint8_t mode;
        int trend = refOk ? mv - _refMv : 0;
        if (usbPowered) mode = mv >= 4170 ? BAT_FULL : BAT_CHARGING;
        else if (refOk && trend >= 15) mode = BAT_CHARGING;
        else if (mv >= 4170 && trend > -10) mode = BAT_FULL;
        else if (!refOk && _mode != BAT_DISCHARGING && mv >= 4100) mode = _mode;   // нема з чим порівняти — як було
        else mode = BAT_DISCHARGING;
        if (mode != _mode) { _mode = mode; changed = true; }
        _refMv = mv;
        _refT = now;
        changed = true;
    } else if (usbPowered && _mode == BAT_DISCHARGING) {
        _mode = BAT_CHARGING;                        // комп'ютер підключили — видно одразу
        changed = true;
    }
    if (_mode != BAT_DISCHARGING || _p0 < 0 || !timeValid(_t0) || now < _t0) {
        if (_t0 != now || _p0 != p) { _t0 = now; _p0 = p; changed = true; }
    }
    if (_lastP < 0 || abs(p - _lastP) >= 5 || now - _lastT >= 6 * 3600 || changed) {
        _lastP = p;
        _lastT = now;
        changed = true;
    }
    if (changed) save();
    // Журнал на картці (для розбору споживання): усе, крім оновлень годинника в сні — там картка не вмикається
    if (sdOk && event != 'k') {
        bool fresh = !SD.exists("/books/.battery.csv");
        File f = SD.open("/books/.battery.csv", FILE_APPEND);
        if (f) {
            if (fresh) f.println("time,epoch,mV,pct,usb,mode,event,days_left");
            struct tm tmv;
            time_t tt = now;
            localtime_r(&tt, &tmv);
            char line[112];
            int d10 = battery_days_left_x10();
            static const char* MODE[] = {"discharging", "charging", "full"};
            snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d,%lu,%d,%.1f,%d,%s,%c,%.1f",
                     tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec,
                     (unsigned long)now, mv, p / 10.0f, usbPowered ? 1 : 0, MODE[_mode % 3], event,
                     d10 < 0 ? -1.0f : d10 / 10.0f);
            f.println(line);
            f.close();
        }
    }
}

int battery_mode() { load(); return _mode; }
bool battery_charging() { load(); return _mode != BAT_DISCHARGING; }

// Днів роботи лишилось, ×10; -1 — ще рано оцінювати (мало часу чи мало розрядилась від останньої зарядки)
int battery_days_left_x10() {
    load();
    uint32_t now = (uint32_t)time(nullptr);
    if (_mode != BAT_DISCHARGING || _p0 < 0 || !timeValid(_t0) || !timeValid(now) || now <= _t0) return -1;
    int p = _lastP >= 0 ? _lastP : pctX10(battery_mv());
    int used = _p0 - p;                              // десяті відсотка
    uint32_t dt = now - _t0;
    if (used < 30 || dt < 6 * 3600) return -1;       // щонайменше 3 % і 6 годин — інакше шум і «поверхневий» заряд
    uint64_t d10 = (uint64_t)p * dt * 10 / ((uint64_t)used * 86400);   // заряд / темп
    return d10 > 9990 ? 9990 : (int)d10;
}

String battery_status_line() {
    String s = String("Акумулятор ") + battery_percent() + " %";
    load();
    if (_mode == BAT_CHARGING) return s + " · заряджається";
    if (_mode == BAT_FULL) return s + " · заряджено";
    int d = battery_days_left_x10();
    if (d < 0) return s + " · оцінюю витрату…";
    if (d < 20) return s + " · вистачить ≈ " + String(d / 10.0f, 1) + " дн.";
    return s + " · вистачить ≈ " + String((d + 5) / 10) + " дн.";
}

void battery_print_status() {
    load();
    uint32_t now = (uint32_t)time(nullptr);
    int mv = battery_mv();
    int raw = 0;
    for (int i = 0; i < 16; i++) raw += analogRead(BATT_PIN);
    Serial.printf("BATTERY mv=%d (стара формула %.0f) pct=%.1f база %.1f%% %lds тому, останній %.1f%% %lds тому, "
                  "режим=%s, днів×10=%d\n",
                  mv, raw / 16 / 4095.0f * 2.0f * 3.3f * 1.1f * 1000, pctX10(mv) / 10.0f, _p0 / 10.0f,
                  timeValid(_t0) ? (long)(now - _t0) : -1L, _lastP / 10.0f, timeValid(_lastT) ? (long)(now - _lastT) : -1L,
                  _mode == BAT_CHARGING ? "заряджається" : _mode == BAT_FULL ? "заряджено" : "розряджається",
                  battery_days_left_x10());
}
