#include "debug_console.h"
#include "sync.h"
#include "home_server.h"
#include "settings.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <SD.h>
#include "config.h"
#include "ui/ui_status.h"

static const char* DATE_HDR[] = {"Date"};   // годинник плати — з часу сервера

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
    http.collectHeaders(DATE_HDR, 1);
    wd_beat("sync:http-get");
    int code = http.GET();
    wd_beat("sync:http-get-done");
    if (code > 0) clock_set_from_http_date(http.header("Date"));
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
    if (bookId < 0 || quote.length() == 0) return 0;
    sync_wait_idle();
    if (!sync_wifi_on()) return 0;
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
    http.collectHeaders(DATE_HDR, 1);
    wd_beat("sync:http-put");
    int code = http.PUT(body);
    wd_beat("sync:http-put-done");
    if (code > 0) clock_set_from_http_date(http.header("Date"));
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

// ─── Фонова позиція ─────────────────────────────────────────────────────
static volatile int _asyncState = 0;        // 0 — нічого, 1 — працює, 2 — готово
static int _asyncKind = 0;                  // 1 — позиція книжки, 2 — перелік Calibre
static int _asyncId = -1;
static RemotePos _asyncRes;
static uint8_t* _idxBuf = nullptr;
static size_t _idxLen = 0;

static void pullTask(void*) {
    RemotePos r = sync_pull(_asyncId);
    sync_wifi_off();
    _asyncRes = r;
    _asyncState = 2;
    vTaskDelete(nullptr);
}

bool sync_pull_async(int bookId) {
    if (bookId < 0 || _asyncState != 0) return false;
    _asyncKind = 1;
    _asyncId = bookId;
    _asyncRes = RemotePos();
    _asyncState = 1;
    if (xTaskCreatePinnedToCore(pullTask, "syncpull", 12288, nullptr, tskIDLE_PRIORITY, nullptr, 0) != pdPASS) {
        _asyncState = 0;
        return false;
    }
    return true;
}

bool sync_pull_take(int& bookId, RemotePos& out) {
    if (_asyncState != 2 || _asyncKind != 1) return false;
    bookId = _asyncId;
    out = _asyncRes;
    _asyncState = 0;
    return true;
}

bool sync_busy() { return _asyncState == 1; }
bool sync_idle() { return _asyncState == 0; }

void sync_wait_idle(unsigned long maxMs) {
    unsigned long t0 = millis();
    while (_asyncState == 1 && millis() - t0 < maxMs) delay(50);
}

static void indexTask(void*) {
    uint8_t* buf = nullptr;
    size_t len = 0;
    unsigned long t0 = millis();
    int code = -1;
    if (sync_wifi_on()) {
        HTTPClient http;
        http.setTimeout(8000);
        if (http.begin(String(HOME_SERVER) + "/t5/index")) {
            http.collectHeaders(DATE_HDR, 1);
            code = http.GET();
            if (code > 0) clock_set_from_http_date(http.header("Date"));
            int total = http.getSize();
            WiFiClient* st = code == 200 ? http.getStreamPtr() : nullptr;
            size_t cap = total > 0 ? (size_t)total + 1 : 128 * 1024;
            if (st && cap <= 2 * 1024 * 1024) buf = (uint8_t*)ps_malloc(cap);
            unsigned long last = millis();
            while (buf && (total < 0 || (int)len < total) && millis() - last < 8000) {
                size_t av = st->available();
                if (!av) {
                    if (!http.connected()) break;
                    delay(5);
                    continue;
                }
                if (len + av + 1 > cap) {                       // розмір невідомий (chunked) — розширити
                    size_t ncap = cap * 2;
                    uint8_t* nb = ncap <= 2 * 1024 * 1024 ? (uint8_t*)ps_realloc(buf, ncap) : nullptr;
                    if (!nb) { free(buf); buf = nullptr; break; }
                    buf = nb;
                    cap = ncap;
                }
                int n = st->readBytes(buf + len, av);
                if (n <= 0) break;
                len += n;
                last = millis();
            }
            if (buf && total > 0 && (int)len != total) { free(buf); buf = nullptr; }
            if (buf) buf[len] = 0;
        }
        http.end();
    }
    sync_wifi_off();
    Serial.printf("INDEX: GET /t5/index → %d, %u байт за %lu мс\n", code, (unsigned)len, millis() - t0);
    _idxBuf = buf;
    _idxLen = buf ? len : 0;
    _asyncState = 2;
    vTaskDelete(nullptr);
}

bool sync_index_async() {
    if (_asyncState != 0) return false;
    _asyncKind = 2;
    _idxBuf = nullptr;
    _idxLen = 0;
    _asyncState = 1;
    if (xTaskCreatePinnedToCore(indexTask, "calidx", 12288, nullptr, tskIDLE_PRIORITY, nullptr, 0) != pdPASS) {
        _asyncState = 0;
        return false;
    }
    return true;
}

bool sync_index_take(uint8_t*& buf, size_t& len) {
    if (_asyncState != 2 || _asyncKind != 2) return false;
    buf = _idxBuf;
    len = _idxLen;
    _idxBuf = nullptr;
    _asyncState = 0;
    return true;
}

// ─── Малюнки Кіри для старту й сну ──────────────────────────────────────
static int _artN = 8, _artFetched = 0, _artKept = 0;

static bool fetchToFile(const String& url, const String& path) {
    HTTPClient http;
    http.setTimeout(8000);
    if (!http.begin(url)) return false;
    int code = http.GET();
    bool ok = false;
    if (code == 200) {
        String tmp = path + ".part";
        File f = SD.open(tmp, FILE_WRITE);
        if (f) {
            int total = http.getSize();
            int n = http.writeToStream(&f);
            f.close();
            ok = n > 0 && (total < 0 || n == total);
            if (ok) { SD.remove(path); ok = SD.rename(tmp, path); }
            if (!ok) SD.remove(tmp);
        }
    }
    http.end();
    return ok;
}

static void artTask(void*) {
    unsigned long t0 = millis();
    std::vector<String> names;
    int code = -1;
    if (sync_wifi_on()) {
        HTTPClient http;
        http.setTimeout(8000);
        if (http.begin(String(HOME_SERVER) + "/t5/art?n=" + _artN)) {
            code = http.GET();
            if (code == 200) {
                DynamicJsonDocument doc(8192);
                if (!deserializeJson(doc, http.getString()))
                    for (JsonObject a : doc["art"].as<JsonArray>()) names.push_back(String((const char*)(a["name"] | "")));
            }
        }
        http.end();
        for (const String& n : names) {
            if (!n.length()) continue;
            String path = String(SLEEP_IMAGES_DIR) + "/kira_" + n + ".png";
            if (SD.exists(path)) { _artKept++; continue; }
            if (fetchToFile(String(HOME_SERVER) + "/t5/art/" + n + ".png", path)) _artFetched++;
        }
    }
    sync_wifi_off();
    if (!names.empty()) {                              // з попереднього набору, яких немає в новому, — прибрати
        File dir = SD.open(SLEEP_IMAGES_DIR);
        std::vector<String> drop;
        for (File e = dir ? dir.openNextFile() : File(); e; e = dir.openNextFile()) {
            String nm = e.name();
            int sl = nm.lastIndexOf('/');
            if (sl >= 0) nm = nm.substring(sl + 1);
            e.close();
            if (!nm.startsWith("kira_")) continue;
            bool keep = false;
            for (const String& n : names) if (nm == "kira_" + n + ".png") keep = true;
            if (!keep) drop.push_back(String(SLEEP_IMAGES_DIR) + "/" + nm);
        }
        if (dir) dir.close();
        for (const String& p : drop) SD.remove(p);
    }
    Serial.printf("ART: /t5/art → %d, нових %d, лишилось %d, за %lu мс\n", code, _artFetched, _artKept, millis() - t0);
    _asyncState = 2;
    vTaskDelete(nullptr);
}

bool sync_art_async(int n) {
    if (_asyncState != 0) return false;
    _asyncKind = 3;
    _artN = n;
    _artFetched = _artKept = 0;
    _asyncState = 1;
    if (xTaskCreatePinnedToCore(artTask, "kiraart", 12288, nullptr, tskIDLE_PRIORITY, nullptr, 0) != pdPASS) {
        _asyncState = 0;
        return false;
    }
    return true;
}

bool sync_art_take(int& fetched, int& kept) {
    if (_asyncState != 2 || _asyncKind != 3) return false;
    fetched = _artFetched;
    kept = _artKept;
    _asyncState = 0;
    return true;
}
