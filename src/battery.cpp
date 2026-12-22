#include "battery.h"
#include "config.h"
#include <Preferences.h>
#include <SD.h>
#include <time.h>
#include <WiFi.h>
#include <esp_system.h>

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

// ─── Облік розряду ─────────────────────────────────────────────────────
// Режим живлення — за поведінкою напруги (окремого виводу «заряджається» на платі немає: CHRG зарядної
// мікросхеми веде лише до світлодіода):
//  • заряджається — підключений комп'ютер (видно напряму), стрибок напруги вгору між вимірами чи ріст за 5 хв;
//  • заряджено — лише після «заряджається»: напруга ≥ 4,17 В трималась 45 хв (кінець зарядки) або 4 год зарядки.
//    Під зарядкою напруга ~4,2 В уже з половини заряду — за нею однією повний від неповного не відрізнити;
//  • розряджається — від'єднали комп'ютер, стрибок униз, спад за 5 хв, холодний старт без комп'ютера.
// Під час зарядки відсоток «заморожено» на тому, що був до неї (напруга під зарядкою завищена).
// База розряду (коли й з яким зарядом почали розряджатись, NVS «bat», переживає сон і перезапуск)
// переставляється на «зараз», поки не розряджається; днів лишилось = заряд / темп — за календарем, разом зі сном.
static uint32_t _t0 = 0, _lastT = 0, _refT = 0, _chT = 0, _cvT = 0, _settleT = 0;
static int _p0 = -1, _lastP = -1, _refMv = -1, _restP = -1;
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
        _restP = p.getInt("rp", -1);
        _chT = p.getUInt("ch", 0);
        _cvT = p.getUInt("cv", 0);
        _settleT = p.getUInt("st", 0);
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
    p.putInt("rp", _restP);
    p.putUInt("ch", _chT);
    p.putUInt("cv", _cvT);
    p.putUInt("st", _settleT);
    p.end();
}

static bool timeValid(uint32_t t) { return t > 1700000000UL; }

int battery_percent() {
    load();
    if (_mode == BAT_FULL) return 100;
    if (_mode == BAT_CHARGING && _restP >= 0) return (_restP + 5) / 10;   // під зарядкою напруга завищена
    return (pctX10(battery_mv()) + 5) / 10;
}

// Попередній вимір (для стрибків: зняли / поставили зарядку) — у RTC-пам'яті, переживає глибокий сон
static RTC_DATA_ATTR int _prevMv = -1;
static RTC_DATA_ATTR uint32_t _prevT = 0;
static RTC_DATA_ATTR bool _byHost = false;          // «заряджається», бо підключений комп'ютер (видно напряму)
static uint32_t _lastCsvT = 0;

void battery_track(bool usbPowered, char event, bool sdOk) {
    load();
    uint32_t now = (uint32_t)time(nullptr);
    if (!timeValid(now)) return;                     // годинник ще не встановлено — без часу темп не порахувати
    int mv = battery_mv();
    int p = pctX10(mv);
    uint8_t was = _mode, mode = _mode;
    bool resetRef = false;
    bool refOk = _refMv > 0 && timeValid(_refT) && now >= _refT && now - _refT <= 3 * 3600;
    // Холодний старт (увімкнули, замінили акумулятор): збережений режим і база — від попереднього живлення.
    // Без комп'ютера на USB — працюємо від акумулятора; зарядку, якщо вона є, покаже ріст напруги.
    static bool coldChecked = false;
    if (!coldChecked) {
        coldChecked = true;
        esp_reset_reason_t rr = esp_reset_reason();
        if (rr == ESP_RST_POWERON || rr == ESP_RST_BROWNOUT) {
            mode = usbPowered ? BAT_CHARGING : BAT_DISCHARGING;
            _byHost = false;
            _prevMv = -1;
            _refMv = -1;
            _p0 = -1;                                 // база розряду — заново, з цього заряду
            _restP = -1;
            _chT = now;
            _cvT = 0;
            refOk = false;
        }
    }
    // Стрибок між сусідніми вимірами (до 15 хв): зарядку зняли — напруга одразу падає на 50–100 мВ, поставили — росте.
    // Поки працює Wi-Fi, він сам просаджує напругу — стрибків тоді не рахуємо.
    bool wifiOn = WiFi.getMode() != WIFI_OFF;
    int jump = (_prevMv > 0 && timeValid(_prevT) && now >= _prevT && now - _prevT <= 900 && !wifiOn) ? mv - _prevMv : 0;
    int trend = refOk ? mv - _refMv : 0;
    bool trendDue = refOk && now - _refT >= 300;     // тренд — щонайменше за 5 хв (між сусідніми вимірами — шум)
    if (usbPowered) {
        if (mode == BAT_DISCHARGING) mode = BAT_CHARGING;
        _byHost = true;
    } else if (_byHost) {                            // від'єднали від комп'ютера — уже не заряджається
        _byHost = false;
        mode = BAT_DISCHARGING;
        resetRef = true;
    } else if (jump <= -40 && mode != BAT_DISCHARGING) {
        mode = BAT_DISCHARGING;                      // зарядку зняли
        resetRef = true;
    } else if (jump >= 40 && mode == BAT_DISCHARGING) {
        mode = BAT_CHARGING;                         // зарядку поставили
        resetRef = true;
    } else if (trendDue) {
        if (trend >= 15 && mode == BAT_DISCHARGING) mode = BAT_CHARGING;
        else if (mode != BAT_DISCHARGING && trend <= -8) mode = BAT_DISCHARGING;   // знятий повний сідає повільно
        resetRef = true;
    } else if (!refOk) {
        resetRef = true;
    }
    if (mode == BAT_CHARGING && was == BAT_DISCHARGING) {   // почали заряджати: запам'ятати заряд до зарядки
        int before = _prevMv > 0 && jump >= 40 ? pctX10(_prevMv) : (_lastP >= 0 ? _lastP : -1);
        _restP = before;
        _chT = now;
        _cvT = 0;
    }
    if (mode == BAT_CHARGING) {                      // кінець зарядки: 45 хв на 4,17+ В або 4 год загалом
        if (mv >= 4170) { if (!timeValid(_cvT)) _cvT = now; }
        else _cvT = 0;
        if ((timeValid(_cvT) && now - _cvT >= 45 * 60) || (timeValid(_chT) && now - _chT >= 4 * 3600)) mode = BAT_FULL;
    }
    if (mode == BAT_DISCHARGING) { _restP = -1; _cvT = 0; }
    // Щойно зняли з зарядки: перші 30 хв напруга сідає сама (поверхневий заряд) — базу розряду ставити після них
    if (mode == BAT_DISCHARGING && was != BAT_DISCHARGING) _settleT = now + 30 * 60;
    if (resetRef) { _refMv = mv; _refT = now; }
    _prevMv = mv;
    _prevT = now;
    bool changed = resetRef || mode != was;
    _mode = mode;
    if (_mode != BAT_DISCHARGING || _p0 < 0 || !timeValid(_t0) || now < _t0 || (timeValid(_settleT) && now < _settleT)) {
        if (_t0 != now || _p0 != p) { _t0 = now; _p0 = p; changed = true; }
    }
    if (_lastP < 0 || abs(p - _lastP) >= 5 || now - _lastT >= 6 * 3600) {
        _lastP = p;
        _lastT = now;
        changed = true;
    }
    if (changed) save();
    if (mode != was) Serial.printf("BATTERY: режим %d → %d (%d мВ, стрибок %d)\n", was, mode, mv, jump);
    // Журнал на картці (для розбору споживання): раз на 10 хв наяву, на старті, перед сном і коли змінився режим;
    // не в оновленнях годинника в сні — там картка не вмикається
    bool logIt = event != 'a' || mode != was || !timeValid(_lastCsvT) || now - _lastCsvT >= 600;
    if (sdOk && event != 'k' && logIt) {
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
            _lastCsvT = now;
        }
    }
}

// Заряд для показу: -1 — заряджається (струму плата не міряє, а напруга під зарядкою завищена: чесного
// відсотка немає; «застиглий» заряд до зарядки читався як «зарядка стоїть»)
int battery_shown_percent() {
    load();
    if (battery_mode() == BAT_CHARGING) return -1;
    return battery_percent();
}

// Консоль batreset: забути режим, базу й заряд до зарядки (наступний вимір визначить усе наново)
void battery_debug_reset() {
    load();
    _mode = BAT_DISCHARGING; _p0 = -1; _restP = -1; _refMv = -1; _cvT = 0; _chT = 0; _lastP = -1; _settleT = 0;
    _prevMv = -1; _byHost = false;
    save();
}

static int _fakeD10 = -2;                            // консоль batfake: підставна оцінка для перевірки вигляду
void battery_debug_fake(int d10) { _fakeD10 = d10; }

int battery_mode() { load(); return _fakeD10 >= 0 ? BAT_DISCHARGING : _mode; }
bool battery_charging() { load(); return _mode != BAT_DISCHARGING; }

// Днів роботи лишилось, ×10; -1 — ще рано оцінювати (мало часу чи мало розрядилась від останньої зарядки)
int battery_days_left_x10() {
    load();
    if (_fakeD10 >= 0) return _fakeD10;
    uint32_t now = (uint32_t)time(nullptr);
    if (_mode != BAT_DISCHARGING || _p0 < 0 || !timeValid(_t0) || !timeValid(now) || now <= _t0) return -1;
    int p = _lastP >= 0 ? _lastP : pctX10(battery_mv());
    int used = _p0 - p;                              // десяті відсотка
    uint32_t dt = now - _t0;
    // Досить даних: 3 % розряду (і хоч година) або 6 годин (і хоч 1 %) — менше тонуть у шумі виміру (±0,3–0,5 %).
    // Поверхневий заряд одразу після зарядки сюди не потрапляє: база ставиться через 30 хв після неї.
    if (!((used >= 30 && dt >= 3600) || (dt >= 6 * 3600 && used >= 10))) return -1;
    uint64_t d10 = (uint64_t)p * dt * 10 / ((uint64_t)used * 86400);   // заряд / темп
    return d10 > 9990 ? 9990 : (int)d10;
}

String battery_status_line() {
    int mode = battery_mode();
    if (mode == BAT_CHARGING) return String("Акумулятор заряджається");
    String s = String("Акумулятор ") + battery_percent() + " %";
    if (mode == BAT_FULL) return s + " · заряджено";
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
