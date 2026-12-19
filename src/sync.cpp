#include "debug_console.h"
#include "sync.h"
#include "home_server.h"
#include "settings.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

static bool _weStarted = false;
static unsigned long _failedAt = 0;              // останній невдалий вхід у Wi-Fi
static const unsigned long RETRY_MS = 10UL * 60UL * 1000UL;

int sync_book_id(const String& filepath) {
    int slash = filepath.lastIndexOf('/');
    String name = filepath.substring(slash + 1);
    int i = 0;
    while (i < (int)name.length() && isdigit((unsigned char)name[i])) i++;
    if (i == 0 || i > 9 || i >= (int)name.length() || name[i] != ' ') return -1;
    return name.substring(0, i).toInt();
}

bool sync_wifi_on(unsigned long timeoutMs) {
    if (WiFi.status() == WL_CONNECTED) return true;
    if (_failedAt && millis() - _failedAt < RETRY_MS) return false;   // поза домом не гальмуємо кожне відкриття
    const Settings& s = settings_get();
    if (s.wifiSSID.length() == 0) return false;
    wd_beat("sync:wifi-begin");
    WiFi.mode(WIFI_STA);
    WiFi.begin(s.wifiSSID.c_str(), s.wifiPass.c_str());
    _weStarted = true;
    wd_beat("sync:wifi-wait");
    unsigned long t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeoutMs) delay(100);
    if (WiFi.status() != WL_CONNECTED) {
        Serial.printf("SYNC: Wi-Fi не під'єдналось за %lu мс\n", millis() - t0);
        _failedAt = millis();
        sync_wifi_off();
        return false;
    }
    _failedAt = 0;
    Serial.printf("SYNC: Wi-Fi за %lu мс, IP %s\n", millis() - t0, WiFi.localIP().toString().c_str());
    return true;
}

void sync_wifi_off() {
    if (!_weStarted) return;              // Wi-Fi увімкнув хтось інший (каталог, завантаження) — не чіпаємо
    wd_beat("sync:wifi-off");
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    wd_beat("sync:wifi-off-done");
    _weStarted = false;
}

RemotePos sync_pull(int bookId) {
    RemotePos r;
    if (bookId < 0 || !sync_wifi_on()) return r;
    HTTPClient http;
    http.setTimeout(5000);
    String url = String(HOME_SERVER) + "/t5/pos/" + bookId;
    if (!http.begin(url)) return r;
    wd_beat("sync:http-get");
    int code = http.GET();
    wd_beat("sync:http-get-done");
    if (code == 200) {
        DynamicJsonDocument doc(2048);
        if (!deserializeJson(doc, http.getString())) {
            r.ok = true;
            r.t = doc["t"] | 0.0;
            r.src = doc["src"] | "";
            r.quote = doc["quote"] | "";
            r.frac = doc["frac"] | 0.0f;
            r.spine = doc["spine"] | -1;
        }
    }
    http.end();
    Serial.printf("SYNC: GET %s → %d, src=%s spine=%d t=%.0f\n", url.c_str(), code, r.src.c_str(), r.spine, r.t);
    return r;
}

double sync_push(int bookId, const String& quote, float frac) {
    if (bookId < 0 || quote.length() == 0 || !sync_wifi_on()) return 0;
    HTTPClient http;
    http.setTimeout(5000);
    String url = String(HOME_SERVER) + "/t5/pos/" + bookId;
    if (!http.begin(url)) return 0;
    http.addHeader("Content-Type", "application/json");
    DynamicJsonDocument doc(1024);
    doc["quote"] = quote;
    doc["frac"] = frac;
    String body;
    serializeJson(doc, body);
    wd_beat("sync:http-put");
    int code = http.PUT(body);
    wd_beat("sync:http-put-done");
    double t = 0;
    if (code == 200) {
        DynamicJsonDocument resp(512);
        if (!deserializeJson(resp, http.getString())) t = resp["t"] | 0.0;
    }
    http.end();
    Serial.printf("SYNC: PUT %s → %d, t=%.0f\n", url.c_str(), code, t);
    return t;
}

// ─── Цитати ──────────────────────────────────────────────────────────

static uint32_t lowerCp(uint32_t c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0x410 && c <= 0x42F) return c + 0x20;     // А–Я
    if (c >= 0x400 && c <= 0x40F) return c + 0x50;     // Ѐ–Џ (Є, І, Ї, Ё…)
    if (c == 0x490) return 0x491;                      // Ґ
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if (c == 0x451) return 0x435;                      // ё → е
    return c;
}

static bool keepCp(uint32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c >= 0x430 && c <= 0x45F) || c == 0x491 ||
           (c >= 0xDF && c <= 0xFF && c != 0xF7);
}

String sync_squash(const String& s) {
    String out;
    out.reserve(s.length());
    sync_squash_append(out, s.c_str(), s.length());
    return out;
}

void sync_squash_append(String& out, const char* src, size_t len) {
    const uint8_t* p = (const uint8_t*)src;
    const uint8_t* e = p + len;
    while (p < e && *p) {
        uint32_t c; int n;
        if (*p < 0x80) { c = *p; n = 1; }
        else if ((*p & 0xE0) == 0xC0) { c = *p & 0x1F; n = 2; }
        else if ((*p & 0xF0) == 0xE0) { c = *p & 0x0F; n = 3; }
        else { c = *p & 0x07; n = 4; }
        if (p + n > e) break;
        for (int i = 1; i < n; i++) {
            if ((p[i] & 0xC0) != 0x80) { n = i; c = 0; break; }
            c = (c << 6) | (p[i] & 0x3F);
        }
        p += n;
        c = lowerCp(c);
        if (c == 0x451) c = 0x435;
        if (!keepCp(c)) continue;
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) { out += (char)(0xC0 | (c >> 6)); out += (char)(0x80 | (c & 0x3F)); }
        else { out += (char)(0xE0 | (c >> 12)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    }
}
