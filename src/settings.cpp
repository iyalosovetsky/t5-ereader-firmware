#include "settings.h"
#include "config.h"
#include "storage_utils.h"
#include <SD.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include "library.h"

static Settings _settings;
static const char* SETTINGS_PATH = "/books/.settings.json";
static const char* SETTINGS_TMP  = "/books/.settings.tmp";

// Мережа Wi-Fi — у пам'яті плати (NVS «net»), не на картці: переживає форматування й заміну картки,
// і пароль не лежить на знімному носії. На картці (.settings.json) лишається тільки вигляд і читання.
static bool wifiLoadNvs() {
    Preferences p;
    if (!p.begin("net", true)) return false;
    bool has = p.isKey("ssid");
    if (has) {
        _settings.wifiSSID = p.getString("ssid", WIFI_SSID);
        _settings.wifiPass = p.getString("pass", WIFI_PASS);
        _settings.opdsActiveServer = p.getInt("opdsAct", 0);    // вибраний каталог мережевої бібліотеки
    }
    p.end();
    return has;
}

static void wifiSaveNvs() {
    Preferences p;
    if (!p.begin("net", false)) return;
    if (p.getString("ssid", "") != _settings.wifiSSID || !p.isKey("ssid")) p.putString("ssid", _settings.wifiSSID);
    if (p.getString("pass", "") != _settings.wifiPass || !p.isKey("pass")) p.putString("pass", _settings.wifiPass);
    if (p.getInt("opdsAct", -1) != _settings.opdsActiveServer) p.putInt("opdsAct", _settings.opdsActiveServer);
    p.end();
}

void settings_set_default() {
    _settings.fontSize        = 2;  // legacy: maps to fontSizeLevel 2 (M)
    _settings.fontSizeLevel   = 2;  // M (default)
    _settings.lineSpacingLevel = 2;
    _settings.serifFont       = false;
    _settings.sleepTimeoutMin = 5;
    _settings.refreshEveryPages = 4;
    _settings.wifiSSID        = WIFI_SSID;
    _settings.wifiPass        = WIFI_PASS;
    _settings.showPageNumbers = true;
    _settings.showBattery     = true;
    _settings.tapZoneLayout   = 0;
    _settings.libraryViewMode = 0;
    _settings.librarySortOrder = 0;
    _settings.posterShowCovers = false;
    _settings.opdsActiveServer = 0;
    _settings.readerOrientation = 0;
    _settings.lastLandscape = 1;
    _settings.fullscreen = false;
}

// Копія налаштувань (той самий JSON, що на картці) у пам'яті плати. Картка лишається головною,
// а копія рятує, коли файл на картці зник чи зіпсувався, після форматування або заміни картки.
static const char* NVS_NS = "set";
static String _nvsJson;   // що зараз лежить у NVS — щоб не писати однакове

// Файл на картці можна перезаписувати лише тоді, коли налаштування справді прочитані (з картки чи копії)
// або картка точно без файлу. Інакше в пам'яті заводські значення, і збереження затерло б файл користувача.
static bool _cardWriteOk = false;

enum ReadResult { READ_OK, READ_MISSING, READ_BAD };

static ReadResult readCardJson(const char* path, JsonDocument& doc) {
    File f = SD.open(path, FILE_READ);
    if (!f) return READ_MISSING;
    DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err) {
        Serial.printf("Settings: %s не розбирається (%s)\n", path, err.c_str());
        return READ_BAD;
    }
    return READ_OK;
}

static bool readNvsJson(JsonDocument& doc) {
    Preferences p;
    _nvsJson = "";
    if (p.begin(NVS_NS, true)) {
        _nvsJson = p.getString("json", "");
        p.end();
    }
    return _nvsJson.length() && !deserializeJson(doc, _nvsJson);
}

static void applyDoc(JsonDocument& doc, bool wifiInNvs, bool& wifiOnCard);

void settings_init() {
    settings_set_default();
    _cardWriteOk = false;
    bool wifiInNvs = wifiLoadNvs();       // працює й без картки
    bool sd = library_sd_mounted();

    StaticJsonDocument<512> doc;
    const char* from = nullptr;
    bool restoreCard = false;            // переписати файл на картці тим, що прочитали
    ReadResult main = sd ? readCardJson(SETTINGS_PATH, doc) : READ_MISSING;
    if (main == READ_OK) {
        from = "картки";
        _cardWriteOk = true;
    } else if (sd && readCardJson(SETTINGS_TMP, doc) == READ_OK) {
        from = ".settings.tmp";          // збій між видаленням старого файлу й перейменуванням нового
        _cardWriteOk = restoreCard = true;
    } else {
        doc.clear();
        if (readNvsJson(doc)) from = "копії в пам'яті плати";
        else { doc.clear(); settings_set_default(); }
        if (sd) {
            if (main == READ_BAD) {      // файл зіпсований: відкласти для розбору й записати чистий
                SD.remove("/books/.settings.bad");
                SD.rename(SETTINGS_PATH, "/books/.settings.bad");
                _cardWriteOk = restoreCard = true;
            } else if (!SD.exists(SETTINGS_PATH)) {
                _cardWriteOk = restoreCard = true;   // файлу немає (нова чи відформатована картка)
            } else {
                Serial.println("Settings: файл є, але не відкрився — не перезаписую");
            }
        }
    }

    if (!from) {
        Serial.printf("Settings: %s, заводські значення\n", sd ? "файлу й копії немає" : "картки немає, копії немає");
        if (restoreCard || !wifiInNvs) settings_save();
        return;
    }
    bool wifiOnCard = false;
    applyDoc(doc, wifiInNvs, wifiOnCard);
    if (restoreCard || wifiOnCard || !wifiInNvs) settings_save();   // відновити файл; Wi-Fi — у NVS, пароль з картки геть
    Serial.printf("Settings: з %s (fontLevel=%d, serif=%d, sleep=%dmin, refresh=%d, view=%d, sort=%d, wifi=%s)%s\n",
                  from, _settings.fontSizeLevel, _settings.serifFont,
                  _settings.sleepTimeoutMin, _settings.refreshEveryPages,
                  _settings.libraryViewMode, _settings.librarySortOrder,
                  _settings.wifiSSID.c_str(), sd ? "" : " — картки немає, перечитаю після монтування");
}

static void applyDoc(JsonDocument& doc, bool wifiInNvs, bool& wifiOnCard) {
    _settings.fontSize        = doc["fontSize"]        | 2;
    _settings.fontSizeLevel   = doc["fontSizeLevel"]   | -1;
    _settings.lineSpacingLevel = doc["lineSpacingLevel"] | 2;
    _settings.serifFont       = doc["serifFont"]       | false;
    _settings.sleepTimeoutMin = doc["sleepTimeoutMin"]  | 5;
    _settings.refreshEveryPages = doc["refreshEveryPages"] | 4;
    wifiOnCard = doc.containsKey("wifiSSID") || doc.containsKey("wifiPass") || doc.containsKey("opdsActiveServer");
    if (!wifiInNvs && wifiOnCard) {        // перенесення зі старих версій: картка → пам'ять плати
        _settings.wifiSSID    = doc["wifiSSID"]         | WIFI_SSID;
        _settings.wifiPass    = doc["wifiPass"]         | WIFI_PASS;
        Serial.println("Settings: Wi-Fi перенесено з картки в пам'ять плати");
    }
    _settings.showPageNumbers = doc["showPageNumbers"]  | true;
    _settings.showBattery     = doc["showBattery"]      | true;
    _settings.tapZoneLayout   = doc["tapZoneLayout"]    | 0;
    _settings.libraryViewMode = doc["libraryViewMode"]  | 0;
    _settings.librarySortOrder = doc["librarySortOrder"] | 0;
    _settings.posterShowCovers = doc["posterShowCovers"] | false;
    _settings.readerOrientation = doc["readerOrientation"] | 0;
    if (_settings.readerOrientation > 2) _settings.readerOrientation = 0;
    _settings.lastLandscape = doc["lastLandscape"] | 1;
    if (_settings.lastLandscape < 1 || _settings.lastLandscape > 2) _settings.lastLandscape = 1;
    _settings.fullscreen = doc["fullscreen"] | false;
    if (!wifiInNvs) _settings.opdsActiveServer = doc["opdsActiveServer"] | 0;   // далі — з пам'яті плати

    // Migrate old fontSize (0-2) → fontSizeLevel (0-6) if fontSizeLevel wasn't saved
    if (_settings.fontSizeLevel < 0) {
        // Map old 0=small→1(S), 1=medium→2(M), 2=large→4(L)
        const int migration[] = {1, 2, 4};
        int old = _settings.fontSize;
        if (old < 0 || old > 2) old = 1;
        _settings.fontSizeLevel = migration[old];
    }

    // Clamp values
    if (_settings.fontSizeLevel < 0 || _settings.fontSizeLevel > 6) _settings.fontSizeLevel = 2;
    if (_settings.lineSpacingLevel >= LINE_SPACING_LEVEL_COUNT) _settings.lineSpacingLevel = 2;
    if (_settings.sleepTimeoutMin < 1) _settings.sleepTimeoutMin = 5;
    if (_settings.refreshEveryPages < 1) _settings.refreshEveryPages = 4;
    if (_settings.libraryViewMode < 0 || _settings.libraryViewMode > 1) _settings.libraryViewMode = 0;
    if (_settings.librarySortOrder > 3) _settings.librarySortOrder = 0;
}

void settings_save() {
    StaticJsonDocument<512> doc;
    doc["fontSize"]        = _settings.fontSizeLevel; // write new level as fontSize too for compat
    doc["fontSizeLevel"]   = _settings.fontSizeLevel;
    doc["lineSpacingLevel"] = _settings.lineSpacingLevel;
    doc["serifFont"]       = _settings.serifFont;
    doc["sleepTimeoutMin"] = _settings.sleepTimeoutMin;
    doc["refreshEveryPages"] = _settings.refreshEveryPages;
    doc["showPageNumbers"] = _settings.showPageNumbers;
    doc["showBattery"]     = _settings.showBattery;
    doc["tapZoneLayout"]   = _settings.tapZoneLayout;
    doc["libraryViewMode"] = _settings.libraryViewMode;
    doc["librarySortOrder"] = _settings.librarySortOrder;
    doc["posterShowCovers"] = _settings.posterShowCovers;
    doc["readerOrientation"] = _settings.readerOrientation;
    doc["lastLandscape"] = _settings.lastLandscape;
    doc["fullscreen"] = _settings.fullscreen;

    wifiSaveNvs();

    String json;
    serializeJson(doc, json);
    if (json != _nvsJson) {
        Preferences p;
        if (p.begin(NVS_NS, false)) {
            if (p.putString("json", json)) _nvsJson = json;
            p.end();
        }
    }
    if (!library_sd_mounted()) {
        Serial.println("Settings: картки немає — збережено лише в пам'яті плати");
    } else if (!_cardWriteOk) {
        Serial.println("Settings: файл на картці не прочитано — не перезаписую");
    } else if (storage_write_text_atomic(SETTINGS_PATH, SETTINGS_TMP, json)) {
        Serial.println("Settings: saved atomically");
    } else {
        Serial.println("Settings: atomic save failed");
    }
}

Settings& settings_get() {
    return _settings;
}
