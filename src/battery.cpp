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
//  • заряджається — підключений комп'ютер (видно напряму), 4,23+ В, стрибок напруги вгору між сусідніми вимірами,
//    ріст за 5+ хв або напруга у спокої на 35+ мВ вища за найнижчу від бази;
//  • заряджено — лише після «заряджається»: напруга ≥ 4,17 В трималась 45 хв (кінець зарядки) або 4 год зарядки;
//  • розряджається — від'єднали комп'ютер, стрибок униз, спад, або напруга не росте 40 хв і далеко до 4,2 В.
// Виміри двох станів не порівнюються між собою: «спокій» (початок пробудження: старт 'b', годинник у сні 'k')
// і «наяву» ('a' раз на хвилину, 's' перед сном). Під навантаженням (екран, Wi-Fi, картка) напруга просідає
// на 10–40 мВ і за хвилини сну відновлюється — раніше це читалось як «зняли зарядку» / «заряджається», режим
// стрибав, база розряду щоразу ставилась заново, і прогнозу в днях не було ніколи (журнал 22–23.12: 17 год
// розряду 83 → 76 %, жодної оцінки). Те саме робила кнопка RST: для ESP32 це «увімкнення» — облік починався з нуля.
// База розряду (коли й з яким зарядом почали розряджатись; NVS «bat») і заряд для прогнозу — лише з вимірів
// у спокої. Базу скидає тільки підтверджена зарядка або заміна акумулятора (годинник плати зупинявся).
// Днів лишилось = заряд / темп; темп — попередні розряди разом із цим (blendRate), тож число є одразу після зарядки.
static uint32_t _t0 = 0, _lastT = 0, _refT = 0, _chT = 0, _cvT = 0, _settleT = 0, _pkT = 0;
static int _p0 = -1, _lastP = -1, _refMv = -1, _restP = -1, _minMv = -1, _pkMv = -1;
static int _rate = 104;          // темп розряду, десяті відсотка на добу: з останнього виміряного розряду
                                 // (початкове 10,4 %/добу — журнал 22–23.12.2026: 83,2 → 76,0 % за 16,6 год)
static uint8_t _mode = BAT_DISCHARGING;
static bool _chConf = false;     // зарядка підтверджена (комп'ютер, 4,23+ В чи заряд справді виріс), а не шум напруги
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
        _minMv = p.getInt("mn", -1);
        _pkMv = p.getInt("pk", -1);
        _pkT = p.getUInt("pt", 0);
        _rate = p.getInt("rate", _rate);
        _chConf = p.getBool("cc", false);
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
    p.putInt("mn", _minMv);
    p.putInt("pk", _pkMv);
    p.putUInt("pt", _pkT);
    p.putInt("rate", _rate);
    p.putBool("cc", _chConf);
    p.end();
}

static bool timeValid(uint32_t t) { return t > 1700000000UL; }

int battery_percent() {
    load();
    if (_mode == BAT_FULL) return 100;
    if (_mode == BAT_CHARGING && _restP >= 0) return (_restP + 5) / 10;   // під зарядкою напруга завищена
    return (pctX10(battery_mv()) + 5) / 10;
}

// Попередні виміри — у RTC-пам'яті (переживає глибокий сон), окремо для «спокою» [0] і «наяву» [1]
static RTC_DATA_ATTR int _prevMv[2] = {-1, -1};
static RTC_DATA_ATTR uint32_t _prevT[2] = {0, 0};
static RTC_DATA_ATTR bool _prevWifi[2] = {false, false};
static RTC_DATA_ATTR int8_t _refCls = -1;           // у якому стані знято опорний вимір тренду (_refMv)
static RTC_DATA_ATTR bool _refWifi = false;
static RTC_DATA_ATTR bool _byHost = false;          // «заряджається», бо підключений комп'ютер (видно напряму)
static uint32_t _lastCsvT = 0;
static int _bootMv = -1;

// На самому початку старту, до екрана й картки: напруга «у спокої», як і в оновленнях годинника в сні
void battery_boot_sample() { _bootMv = battery_mv(); }

// Темп розряду, десяті відсотка на добу: попередні розряди (_rate — з вагою однієї доби) разом із цим
// (скільки сіло від бази й за який час). Перші години після зарядки число майже дорівнює попередньому темпу,
// далі дедалі більше важить цей розряд — без стрибків «2 дні / 7 днів» після години читання (шум виміру ±1 %).
static int blendRate(uint32_t now) {
    if (_p0 < 0 || _lastP < 0 || !timeValid(_t0) || !timeValid(now) || now <= _t0) return _rate;
    int used = _p0 - _lastP;
    if (used < 0) used = 0;
    uint64_t r = ((uint64_t)_rate + used) * 86400ULL / (86400ULL + (now - _t0));
    return r < 5 ? 5 : r > 5000 ? 5000 : (int)r;
}

static int _fakeHost = -1;                           // консоль bathost: підставний «комп'ютер на USB» (перевірка без висмикування кабелю)
void battery_debug_host(int v) { _fakeHost = v; }

void battery_track(bool usbPowered, char event, bool sdOk) {
    load();
    if (_fakeHost >= 0) usbPowered = _fakeHost != 0;
    uint32_t now = (uint32_t)time(nullptr);
    static int8_t clockAtBoot = -1;                  // чи йшов годинник плати на першому виклику після старту
    if (clockAtBoot < 0) clockAtBoot = timeValid(now) ? 1 : 0;
    int bootMv = _bootMv;
    _bootMv = -1;
    if (!timeValid(now)) return;                     // годинник ще не встановлено — без часу темп не порахувати
    bool rest = event == 'b' || event == 'k';
    int cls = rest ? 0 : 1;
    int mv = (event == 'b' && bootMv > 0) ? bootMv : battery_mv();
    int p = pctX10(mv);
    uint8_t was = _mode, mode = _mode;
    bool resetRef = false, changed = false, dropBase = false, confirmed = false;
    bool wifiOn = WiFi.getMode() != WIFI_OFF;        // Wi-Fi сам просаджує напругу — такі виміри не порівнюємо
    bool refOk = _refCls == cls && !_refWifi && !wifiOn && _refMv > 0 && timeValid(_refT) && now >= _refT && now - _refT <= 3 * 3600;
    // Живлення справді зникало (замінили акумулятор): годинник плати (PCF8563) теж зупинився. Кнопка RST для ESP32 —
    // той самий «POWERON», але годинник іде далі: тоді це той самий акумулятор, облік не чіпаємо.
    static bool coldChecked = false;
    if (!coldChecked) {
        coldChecked = true;
        esp_reset_reason_t rr = esp_reset_reason();
        if ((rr == ESP_RST_POWERON || rr == ESP_RST_BROWNOUT) && !clockAtBoot) {
            mode = usbPowered ? BAT_CHARGING : BAT_DISCHARGING;
            _byHost = false;
            _prevMv[0] = _prevMv[1] = -1;
            _refMv = -1;
            _restP = -1;
            _lastP = -1;
            _pkMv = -1;
            _chT = now;
            _cvT = 0;
            _settleT = 0;
            _chConf = false;
            dropBase = true;                          // база розряду — заново, з цього заряду
            refOk = false;
        }
    }
    // Стрибок між сусідніми вимірами одного стану (до 15 хв): зарядку зняли — напруга одразу падає на 50–100 мВ, поставили — росте
    bool prevOk = _prevMv[cls] > 0 && timeValid(_prevT[cls]) && now >= _prevT[cls] && now - _prevT[cls] <= 900 && !wifiOn && !_prevWifi[cls];
    int jump = prevOk ? mv - _prevMv[cls] : 0;
    int trend = refOk ? mv - _refMv : 0;
    bool trendDue = refOk && now - _refT >= 300;     // тренд — щонайменше за 5 хв (між сусідніми вимірами — шум)
    bool hostKnown = event != 'k';                   // в оновленнях годинника USB не перевіряється
    bool unplugged = false;
    if (hostKnown && usbPowered) {
        if (mode == BAT_DISCHARGING) mode = BAT_CHARGING;
        _byHost = true;
        confirmed = true;
    } else if (hostKnown && _byHost) {               // від'єднали від комп'ютера — уже не заряджається
        _byHost = false;
        mode = BAT_DISCHARGING;
        unplugged = true;
        resetRef = true;
    } else if (jump <= -40 && mode != BAT_DISCHARGING) {
        mode = BAT_DISCHARGING;                      // зарядку зняли
        resetRef = true;
    } else if (jump <= -40 && rest && mode == BAT_DISCHARGING && _p0 >= 0) {
        dropBase = true;                             // у спокої стільки не падає: зняли зарядку, якої не помітили
        _settleT = now + 30 * 60;
        resetRef = true;
    } else if (jump >= 40 && mode == BAT_DISCHARGING) {
        mode = BAT_CHARGING;                         // зарядку поставили
        resetRef = true;
    } else if (trendDue) {
        if (trend >= 30 && mode == BAT_DISCHARGING) mode = BAT_CHARGING;
        else if (mode != BAT_DISCHARGING && trend <= -8 && mv < 4215) mode = BAT_DISCHARGING;   // знятий повний сідає повільно
        resetRef = true;
    } else if (!refOk) {
        resetRef = true;
    }
    // Напевно заряджається: 4,23+ В без зарядки не буває; напруга у спокої на 35+ мВ вища за найнижчу від бази
    // (після навантаження вона відновлюється щонайбільше на ~20 мВ)
    if (!(hostKnown && usbPowered) && !unplugged && (mv >= 4230 || (rest && _minMv > 0 && mv >= _minMv + 35))) {
        if (mode == BAT_DISCHARGING) { mode = BAT_CHARGING; resetRef = true; }
        confirmed = true;
    }
    if (mode == BAT_CHARGING && was == BAT_DISCHARGING) {   // почали заряджати: запам'ятати заряд до зарядки
        int before = _prevMv[cls] > 0 && jump >= 40 ? pctX10(_prevMv[cls]) : (_lastP >= 0 ? _lastP : -1);
        _restP = before;
        _chT = now;
        _cvT = 0;
        _chConf = false;
        _pkMv = rest ? mv : -1;
        _pkT = now;
    }
    if (confirmed && !_chConf) { _chConf = true; changed = true; }
    // Уже заряджалась (не від комп'ютера) — перевірка у спокої. «Зарядку» побачили наяву (стрибок під навантаженням),
    // а у спокої напруга не вища, ніж була до неї, — хибна тривога. Далі стежимо за найвищою напругою: під зарядкою
    // вона не падає; не росте 40 хв і далеко до 4,2 В — не заряджається.
    if (mode != BAT_DISCHARGING && was != BAT_DISCHARGING && rest && !(hostKnown && usbPowered) && !_byHost) {
        if (!_chConf && _minMv > 0 && mv < 4150) mode = BAT_DISCHARGING;
        else if (_pkMv < 0 || mv >= _pkMv + 10) { _pkMv = mv; _pkT = now; changed = true; }
        else if (mv <= _pkMv - 30) mode = BAT_DISCHARGING;
        else if (mv < 4150 && timeValid(_pkT) && now - _pkT >= 40 * 60) mode = BAT_DISCHARGING;
    }
    if (mode == BAT_CHARGING) {                      // кінець зарядки: 45 хв на 4,17+ В або 4 год загалом
        if (mv >= 4170) { if (!timeValid(_cvT)) _cvT = now; }
        else _cvT = 0;
        if ((timeValid(_cvT) && now - _cvT >= 45 * 60) || (timeValid(_chT) && now - _chT >= 4 * 3600)) mode = BAT_FULL;
    }
    if (_chConf && mode != BAT_DISCHARGING) dropBase = true;   // справді заряджається — попередній розряд закінчився
    if (mode == BAT_DISCHARGING && was != BAT_DISCHARGING) {
        // Щойно зняли з зарядки: перші 30 хв напруга сідає сама (поверхневий заряд) — базу розряду ставити після них.
        // Після хибної тривоги (зарядка не підтвердилась) база лишається, як була.
        if (_chConf) { _settleT = now + 30 * 60; dropBase = true; }
        _chConf = false;
        _pkMv = -1;
    }
    if (mode == BAT_DISCHARGING) { _restP = -1; _cvT = 0; }
    if (_p0 >= 0 && (!timeValid(_t0) || now < _t0)) dropBase = true;
    if (dropBase && _p0 >= 0) {
        // розряд закінчився: його темп (до попереднього виміру у спокої) — у пам'ять, для прогнозу одразу після зарядки;
        // коротший за годину — не рахуємо (шум виміру)
        uint32_t tEnd = timeValid(_prevT[0]) ? _prevT[0] : _lastT;
        if (timeValid(tEnd) && tEnd > _t0 && tEnd - _t0 >= 3600) _rate = blendRate(tEnd);
        _p0 = -1;
        _minMv = -1;
        changed = true;
    }
    if (rest && mode == BAT_DISCHARGING && !(timeValid(_settleT) && now < _settleT)) {
        if (_p0 < 0) {                               // нова база розряду
            _t0 = now; _p0 = p; _minMv = mv; _lastP = p; _lastT = now;
            changed = true;
        } else {
            if (_minMv < 0 || mv <= _minMv - 5) { _minMv = mv; changed = true; }
            if (_lastP < 0 || abs(p - _lastP) >= 5 || now - _lastT >= 6 * 3600) { _lastP = p; _lastT = now; changed = true; }
        }
    }
    if (resetRef) { _refMv = mv; _refT = now; _refCls = cls; _refWifi = wifiOn; changed = true; }
    _prevMv[cls] = mv;
    _prevT[cls] = now;
    _prevWifi[cls] = wifiOn;
    if (mode != was) changed = true;
    _mode = mode;
    if (changed) save();
    if (mode != was) Serial.printf("BATTERY: режим %d → %d (%d мВ, стрибок %d, подія %c)\n", was, mode, mv, jump, event);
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
    _minMv = -1; _pkMv = -1; _chConf = false;
    _prevMv[0] = _prevMv[1] = -1; _byHost = false;
    save();
}

static int _fakeD10 = -2;                            // консоль batfake: підставна оцінка для перевірки вигляду
void battery_debug_fake(int d10) { _fakeD10 = d10; }

int battery_mode() { load(); return _fakeD10 >= 0 ? BAT_DISCHARGING : _mode; }
bool battery_charging() { load(); return _mode != BAT_DISCHARGING; }

// Днів роботи лишилось, ×10; -1 — невідомо (заряджається). Заряд у спокої / темп (blendRate).
int battery_days_left_x10() {
    load();
    if (_fakeD10 >= 0) return _fakeD10;
    if (_mode != BAT_DISCHARGING) return -1;
    int rate = blendRate((uint32_t)time(nullptr));
    int p = (_p0 >= 0 && _lastP >= 0) ? _lastP : pctX10(battery_mv());   // бази ще немає (щойно з зарядки) — заряд зараз
    if (rate <= 0 || p < 0) return -1;
    uint32_t d10 = (uint32_t)p * 10 / (uint32_t)rate;
    return d10 > 9990 ? 9990 : (int)d10;
}

String battery_status_line() {
    int mode = battery_mode();
    if (mode == BAT_CHARGING) return String("Акумулятор заряджається");
    String s = String("Акумулятор ") + battery_percent() + " %";
    if (mode == BAT_FULL) return s + " · заряджено";
    int d = battery_days_left_x10();
    if (d < 0) return s + " · оцінюю витрату…";
    if (d < 20) return s + " · вистачить ~" + String(d / 10.0f, 1) + " дн.";
    return s + " · вистачить ~" + String((d + 5) / 10) + " дн.";
}

void battery_print_status() {
    load();
    uint32_t now = (uint32_t)time(nullptr);
    int mv = battery_mv();
    int raw = 0;
    for (int i = 0; i < 16; i++) raw += analogRead(BATT_PIN);
    Serial.printf("BATTERY mv=%d (стара формула %.0f) pct=%.1f база %.1f%% %lds тому, останній %.1f%% %lds тому, "
                  "режим=%s, днів×10=%d, темп %d (разом із цим розрядом %d) ×0,1 %%/добу, мін %d мВ, пік %d мВ, підтв=%d, спокій до %lds\n",
                  mv, raw / 16 / 4095.0f * 2.0f * 3.3f * 1.1f * 1000, pctX10(mv) / 10.0f, _p0 / 10.0f,
                  timeValid(_t0) ? (long)(now - _t0) : -1L, _lastP / 10.0f, timeValid(_lastT) ? (long)(now - _lastT) : -1L,
                  _mode == BAT_CHARGING ? "заряджається" : _mode == BAT_FULL ? "заряджено" : "розряджається",
                  battery_days_left_x10(), _rate, blendRate(now), _minMv, _pkMv, (int)_chConf,
                  timeValid(_settleT) && _settleT > now ? (long)(_settleT - now) : 0L);
}
