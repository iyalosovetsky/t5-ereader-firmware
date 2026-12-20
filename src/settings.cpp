#include "settings.h"
#include "config.h"
#include "storage_utils.h"
#include <SD.h>
#include <ArduinoJson.h>
#include <Preferences.h>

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

void settings_init() {
    settings_set_default();
    bool wifiInNvs = wifiLoadNvs();       // працює й без картки

    File f = SD.open(SETTINGS_PATH, FILE_READ);
    if (!f) {
        Serial.println("Settings: no file found, using defaults");
        settings_save();
        return;
    }

    StaticJsonDocument<512> doc;
    DeserializationError err = deserializeJson(doc, f);
    f.close();

    if (err) {
        Serial.printf("Settings: parse error (%s), using defaults\n", err.c_str());
        settings_save();
        return;
    }

    _settings.fontSize        = doc["fontSize"]        | 2;
    _settings.fontSizeLevel   = doc["fontSizeLevel"]   | -1;
    _settings.lineSpacingLevel = doc["lineSpacingLevel"] | 2;
    _settings.serifFont       = doc["serifFont"]       | false;
    _settings.sleepTimeoutMin = doc["sleepTimeoutMin"]  | 5;
    _settings.refreshEveryPages = doc["refreshEveryPages"] | 4;
    bool wifiOnCard = doc.containsKey("wifiSSID") || doc.containsKey("wifiPass") || doc.containsKey("opdsActiveServer");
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

    if (wifiOnCard || !wifiInNvs) settings_save();   // записати в NVS і прибрати пароль з картки

    Serial.printf("Settings: loaded (fontLevel=%d, serif=%d, sleep=%dmin, refresh=%d, wifi=%s)\n",
                  _settings.fontSizeLevel, _settings.serifFont,
                  _settings.sleepTimeoutMin,
                  _settings.refreshEveryPages,
                  _settings.wifiSSID.c_str());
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
    if (storage_write_text_atomic(SETTINGS_PATH, SETTINGS_TMP, json)) {
        Serial.println("Settings: saved atomically");
    } else {
        Serial.println("Settings: atomic save failed");
    }
}

Settings& settings_get() {
    return _settings;
}
