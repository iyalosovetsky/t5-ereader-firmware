#include "calibre_index.h"
#include "sync.h"
#include "settings.h"
#include "opds_client.h"
#include "home_server.h"
#include "debug_console.h"
#include "epub.h"
#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <SD.h>
#include <WiFi.h>
#include <algorithm>

static const char* INDEX_PATH = "/books/.calibre_index.json";
static const unsigned long REFRESH_MS = 10UL * 60UL * 1000UL;

struct RemoteBook {
    int id;
    String title, author, asort;
    uint32_t added;
    float frac;
};

static std::vector<RemoteBook> _idx;
static bool _loaded = false;
static uint32_t _now = 0;
static uint32_t _hash = 0;
static unsigned long _fetchedAt = 0;

// Сотні дрібних String (назва, автор) — у PSRAM: malloc бере зовнішню пам'ять лише від 4096 байт
// (CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL), і 418 книжок з'їдали ~120 КБ внутрішньої (лишалось 3,7 КБ).
// Тепер поріг 16 байт стоїть постійно (main.cpp, setup); тут — лише запобіжник, назад на 4096 не повертає
// (раніше повертав — і скасовував постійний поріг для всього іншого: розбору книжки, кешу рядків).
struct PsramStrings {
    PsramStrings() { heap_caps_malloc_extmem_enable(16); }
};

static uint32_t fnv(uint32_t h, const void* p, size_t n) {
    const uint8_t* b = (const uint8_t*)p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}

// JSON сервера: {"v":1,"n":418,"t":<час>,"books":[[id,"назва","автори","author_sort",додано,частка|null],…]}
static bool parse(const char* data, size_t len, uint32_t& hash) {
    PsramStrings ps;
    DynamicJsonDocument doc(len * 2 + 32768);
    if (deserializeJson(doc, data, len)) return false;
    JsonArray arr = doc["books"].as<JsonArray>();
    if (arr.isNull()) return false;
    std::vector<RemoteBook> v;
    v.reserve(arr.size());
    uint32_t h = 2166136261u;
    for (JsonArray e : arr) {
        RemoteBook r;
        r.id = e[0] | -1;
        if (r.id < 0) continue;
        r.title = e[1] | "";
        r.author = e[2] | "";
        r.asort = e[3] | "";
        r.added = e[4] | 0u;
        r.frac = e[5].isNull() ? -1.0f : (float)(e[5] | 0.0);
        h = fnv(h, &r.id, sizeof r.id);
        h = fnv(h, &r.frac, sizeof r.frac);
        h = fnv(h, r.title.c_str(), r.title.length());
        v.push_back(r);
    }
    _idx.swap(v);
    _now = doc["t"] | 0u;
    hash = h;
    return true;
}

void calibre_index_load() {
    _loaded = true;
    File f = SD.open(INDEX_PATH, FILE_READ);
    if (!f) return;
    size_t n = f.size();
    char* buf = n > 0 && n < 2 * 1024 * 1024 ? (char*)ps_malloc(n + 1) : nullptr;
    bool ok = buf && f.read((uint8_t*)buf, n) == n;
    f.close();
    if (ok) {
        unsigned long t0 = millis();
        ok = parse(buf, n, _hash);
        Serial.printf("INDEX: з картки %d книжок Calibre за %lu мс\n", (int)_idx.size(), millis() - t0);
    }
    free(buf);
}

int calibre_index_count() { return (int)_idx.size(); }
uint32_t calibre_index_now() { return _now; }

void calibre_index_merge(std::vector<BookInfo>& books) {
    if (!_loaded) calibre_index_load();
    PsramStrings ps;
    books.erase(std::remove_if(books.begin(), books.end(), [](const BookInfo& b) { return b.remote; }), books.end());
    if (_idx.empty()) return;
    size_t nLocal = books.size();
    std::vector<String> localKey(nLocal);
    for (size_t i = 0; i < nLocal; i++)
        localKey[i] = sync_squash(books[i].title) + "|" + sync_squash(books[i].author);
    books.reserve(nLocal + _idx.size());
    for (const RemoteBook& r : _idx) {
        int match = -1;
        for (size_t i = 0; i < nLocal && match < 0; i++)
            if (books[i].remoteId == r.id) match = (int)i;
        if (match < 0) {
            String k = sync_squash(r.title) + "|" + sync_squash(r.author);
            for (size_t i = 0; i < nLocal && match < 0; i++)
                if (books[i].remoteId < 0 && localKey[i] == k) match = (int)i;
        }
        if (match >= 0) {                       // уже на картці: доповнити тим, що знає сервер
            BookInfo& b = books[match];
            b.added = r.added;
            if (!b.hasProgress) b.remoteFrac = r.frac;
            if (r.asort.length()) b.authorSort = r.asort;
            continue;
        }
        BookInfo b;
        b.remote = true;
        b.remoteId = r.id;
        b.title = r.title;
        b.author = r.author;
        b.authorSort = r.asort;
        b.added = r.added;
        b.remoteFrac = r.frac;
        books.push_back(b);
    }
    Serial.printf("INDEX: злито — на картці %u, з Calibre ще %u\n", (unsigned)nLocal, (unsigned)(books.size() - nLocal));
}

bool calibre_index_refresh(bool force) {
    if (settings_get().wifiSSID.length() == 0) return false;
    if (!force && _fetchedAt && millis() - _fetchedAt < REFRESH_MS) return false;
    if (!sync_index_async()) return false;
    _fetchedAt = millis();
    return true;
}

bool calibre_index_poll(std::vector<BookInfo>& books) {
    uint8_t* buf = nullptr;
    size_t len = 0;
    if (!sync_index_take(buf, len)) return false;
    if (!buf) return false;
    uint32_t h = 0;
    bool changed = false;
    if (parse((const char*)buf, len, h)) {
        changed = h != _hash;
        _hash = h;
        if (changed) {
            File f = SD.open(String(INDEX_PATH) + ".tmp", FILE_WRITE);
            bool ok = f && f.write(buf, len) == len;
            if (f) f.close();
            SD.remove(INDEX_PATH);
            if (ok) SD.rename(String(INDEX_PATH) + ".tmp", INDEX_PATH);
            calibre_index_merge(books);
            library_sort(books);
        }
        Serial.printf("INDEX: оновлено, %d книжок, %s\n", (int)_idx.size(), changed ? "змінився" : "без змін");
    }
    free(buf);
    return changed;
}

static String safeName(const String& title) {
    String name = title;
    name.trim();
    for (int i = 0; i < (int)name.length(); i++) {
        char c = name[i];
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            name.setCharAt(i, '_');
    }
    if (name.length() > 80) {                    // цілими символами UTF-8
        int n = 80;
        while (n > 0 && ((uint8_t)name[n] & 0xC0) == 0x80) n--;
        name = name.substring(0, n);
        name.trim();
    }
    return name.length() ? name : String("book");
}

bool calibre_download(const BookInfo& b, String& outPath, String& err, std::function<void(int)> onProgress) {
    outPath = String("/books/") + b.remoteId + " " + safeName(b.title) + ".epub";
    if (SD.exists(outPath)) return true;
    sync_wait_idle();
    if (!sync_wifi_on(15000)) { err = "Немає Wi-Fi"; return false; }
    String tmp = outPath + ".part";
    bool ok = false;
    for (int attempt = 1; attempt <= 2 && !ok; attempt++) {
        OpdsClient c;
        SD.remove(tmp);
        ok = c.downloadEpub(String(HOME_SERVER) + "/t5/book/" + b.remoteId + ".epub", tmp, "", "", onProgress);
        if (!ok) { err = c.getLastError().length() ? c.getLastError() : String("не вдалося записати"); continue; }
        // Звірити кожен запис архіву з його CRC32: книжка, що ляже на картку, — ціла, а не «як вийшло»
        unsigned long t0 = millis();
        ZipReader z;
        String bad;
        ok = z.open(tmp.c_str()) && z.verifyAll(bad, [&](int pct) { if (onProgress) onProgress(-1 - pct); });
        z.close();
        Serial.printf("CALIBRE: перевірка %s за %lu мс%s%s\n", ok ? "ОК" : "НЕ ПРОЙШЛА", millis() - t0,
                      bad.length() ? " — " : "", bad.c_str());
        if (!ok) err = "файл пошкоджений (" + (bad.length() ? bad : String("не відкрився як EPUB")) + ")";
    }
    sync_wifi_off();
    if (ok && !SD.rename(tmp, outPath)) { ok = false; err = "не вдалося записати"; }
    if (!ok) {
        SD.remove(tmp);
        return false;
    }
    Serial.printf("CALIBRE: %d → %s\n", b.remoteId, outPath.c_str());
    return true;
}
