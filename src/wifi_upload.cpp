#include "wifi_upload.h"
#include "sync.h"
#include "config.h"
#include "settings.h"
#include "reader.h"
#include <WiFi.h>
#include <WebServer.h>
#include <SD.h>
#include <ArduinoJson.h>

static WebServer _server(80);
static bool _running = false;
static File _uploadFile;
static BookReader* _reader = nullptr;

// Connection state tracking
static bool _connecting = false;
static bool _error = false;
static String _errorMsg;
static unsigned long _connectStart = 0;
static const unsigned long CONNECT_TIMEOUT_MS = 15000;

void wifi_upload_set_reader(BookReader* reader) { _reader = reader; }

static const char UPLOAD_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="uk">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Читалка T5 — завантаження</title>
<style>
  body { font-family: sans-serif; max-width: 600px; margin: 40px auto; padding: 0 20px; background: #f5f5f5; }
  h1 { color: #333; }
  .upload-form { background: #fff; padding: 30px; border-radius: 8px; box-shadow: 0 2px 4px rgba(0,0,0,0.1); }
  input[type="file"] { margin: 15px 0; }
  button { background: #333; color: #fff; border: none; padding: 12px 24px; border-radius: 4px; cursor: pointer; font-size: 16px; }
  button:hover { background: #555; }
  .status { margin-top: 20px; padding: 10px; border-radius: 4px; }
  .success { background: #d4edda; color: #155724; }
  .error { background: #f8d7da; color: #721c24; }
  .books { margin-top: 20px; }
  .books li { padding: 4px 0; display: flex; justify-content: space-between; align-items: center; }
  .del-btn { background: #c00; color: #fff; border: none; padding: 4px 10px; border-radius: 4px; cursor: pointer; font-size: 12px; }
  .del-btn:hover { background: #e00; }
  .settings-form { background: #fff; padding: 30px; border-radius: 8px; box-shadow: 0 2px 4px rgba(0,0,0,0.1); margin-top: 20px; }
  .settings-form label { display: block; margin-top: 10px; font-weight: bold; }
  .settings-form input[type="text"], .settings-form input[type="password"] { width: 100%; padding: 8px; margin-top: 4px; box-sizing: border-box; border: 1px solid #ccc; border-radius: 4px; }
</style>
</head>
<body>
<h1>Читалка T5</h1>
<div class="upload-form">
  <p>Книжки EPUB потраплять у <code>/books</code>, картинки PNG/JPG для екрана сну — у <code>/sleep</code>.</p>
  <form method="POST" action="/upload" enctype="multipart/form-data">
    <input type="file" name="file" accept=".epub,.png,.jpg,.jpeg"><br>
    <button type="submit">Завантажити</button>
  </form>
</div>
<div class="books">
  <h2>Книжки на пристрої</h2>
  <ul id="booklist"></ul>
</div>
<div class="books">
  <h2>Картинки для сну</h2>
  <ul id="imagelist"></ul>
</div>
<div class="settings-form">
  <h2>Налаштування Wi-Fi</h2>
  <label>Мережа (SSID)</label>
  <input type="text" id="wifiSSID">
  <label>Пароль</label>
  <input type="password" id="wifiPass">
  <br><br>
  <button onclick="saveSettings()">Зберегти</button>
  <div id="settingsStatus" class="status" style="display:none"></div>
</div>
<script>
fetch('/list').then(r=>r.json()).then(d=>{
  const ul=document.getElementById('booklist');
  d.books.forEach(f=>{
    const li=document.createElement('li');
    const span=document.createElement('span');span.textContent=f;
    const btn=document.createElement('button');btn.textContent='Видалити';btn.className='del-btn';
    btn.onclick=function(){if(confirm('Видалити «'+f+'»?')){
      fetch('/delete',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({filename:f})})
      .then(r=>r.json()).then(r=>{if(r.ok){li.remove();}else{alert(r.error||'Не вдалося видалити');}});
    }};
    li.appendChild(span);li.appendChild(btn);ul.appendChild(li);
  });
  const il=document.getElementById('imagelist');
  d.images.forEach(f=>{const li=document.createElement('li');li.textContent=f;il.appendChild(li);});
  if(d.wifiSSID) document.getElementById('wifiSSID').value=d.wifiSSID;
});
function saveSettings(){
  const s={wifiSSID:document.getElementById('wifiSSID').value,wifiPass:document.getElementById('wifiPass').value};
  fetch('/settings',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(s)})
  .then(r=>r.json()).then(r=>{
    const el=document.getElementById('settingsStatus');el.style.display='block';
    if(r.ok){el.className='status success';el.textContent='Збережено. Нова мережа — з наступного підключення.';}
    else{el.className='status error';el.textContent=r.error||'Не вдалося зберегти';}
  });
}
function doSearch(){
  const q=document.getElementById('searchQ').value;
  if(!q)return;
  document.getElementById('searchResults').innerHTML='Шукаю…';
  fetch('/search?q='+encodeURIComponent(q)).then(r=>r.json()).then(d=>{
    const el=document.getElementById('searchResults');
    if(!d.results||d.results.length===0){el.innerHTML='Нічого не знайдено.';return;}
    let html='<p>Знайдено '+d.results.length+(d.results.length>=20?' (перші 20)':'')+' у «'+d.book.replace(/</g,'&lt;')+'»:</p><ul>';
    d.results.forEach(r=>{
      html+='<li>Розд. '+(r.ch+1)+': …'+r.ctx.replace(/</g,'&lt;')+'…</li>';
    });
    el.innerHTML=html+'</ul>';
  }).catch(e=>{document.getElementById('searchResults').innerHTML='Помилка: '+e;});
}
</script>
<div class="books">
  <h2>Пошук у книжці</h2>
  <p style="color:#666">Шукає в книжці, відкритій на пристрої (спершу відкрийте її)</p>
  <input type="text" id="searchQ" placeholder="Слово чи фраза…" style="width:70%">
  <button onclick="doSearch()">Знайти</button>
  <div id="searchResults" style="margin-top:10px"></div>
</div>
</body>
</html>
)rawliteral";

static bool isEpubFile(const String& filename) {
    String name = filename;
    name.toLowerCase();
    return name.endsWith(".epub");
}

static bool isSleepImageFile(const String& filename) {
    String name = filename;
    name.toLowerCase();
    return name.endsWith(".png") || name.endsWith(".jpg") || name.endsWith(".jpeg");
}

static void handleRoot() {
    _server.send(200, "text/html", UPLOAD_HTML);
}

static void handleUploadComplete() {
    if (_uploadFile) {
        _uploadFile.close();
    }
    _server.send(200, "text/html",
        "<!DOCTYPE html><html lang='uk'><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width, initial-scale=1'></head>"
        "<body style='font-family:sans-serif;max-width:600px;margin:40px auto;padding:0 20px'>"
        "<h2>Завантажено!</h2><p><a href='/'>Назад до сторінки завантаження</a></p></body></html>");
}

static void handleUploadData() {
    HTTPUpload& upload = _server.upload();

    if (upload.status == UPLOAD_FILE_START) {
        String filename = upload.filename;
        if (!filename.startsWith("/")) filename = "/" + filename;
        String baseDir;
        if (isEpubFile(filename)) {
            baseDir = BOOKS_DIR;
        } else if (isSleepImageFile(filename)) {
            baseDir = SLEEP_IMAGES_DIR;
        } else {
            Serial.printf("Unsupported upload type: %s\n", filename.c_str());
            return;
        }
        String path = baseDir + filename;
        Serial.printf("Upload start: %s\n", path.c_str());
        _uploadFile = SD.open(path, FILE_WRITE);
        if (!_uploadFile) {
            Serial.println("Failed to open file for writing");
        }
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (_uploadFile) {
            _uploadFile.write(upload.buf, upload.currentSize);
        }
    } else if (upload.status == UPLOAD_FILE_END) {
        if (_uploadFile) {
            Serial.printf("Upload complete: %u bytes\n", upload.totalSize);
            _uploadFile.close();
        }
    }
}

static void handleList() {
    String json = "{\"books\":[";
    File dir = SD.open(BOOKS_DIR);
    bool first = true;
    if (dir) {
        File entry;
        while ((entry = dir.openNextFile())) {
            if (!entry.isDirectory()) {
                String name = String(entry.name());
                if (isEpubFile(name)) {
                    if (!first) json += ",";
                    json += "\"" + String(entry.name()) + "\"";
                    first = false;
                }
            }
            entry.close();
        }
        dir.close();
    }
    json += "],\"images\":[";
    dir = SD.open(SLEEP_IMAGES_DIR);
    first = true;
    if (dir) {
        File entry;
        while ((entry = dir.openNextFile())) {
            if (!entry.isDirectory()) {
                String name = String(entry.name());
                if (isSleepImageFile(name)) {
                    if (!first) json += ",";
                    json += "\"" + String(entry.name()) + "\"";
                    first = false;
                }
            }
            entry.close();
        }
        dir.close();
    }
    json += "],\"wifiSSID\":\"";
    json += settings_get().wifiSSID;
    json += "\"}";
    _server.send(200, "application/json", json);
}

static void handleSettings() {
    String body = _server.arg("plain");
    StaticJsonDocument<256> doc;
    DeserializationError err = deserializeJson(doc, body);
    if (err) {
        _server.send(400, "application/json", "{\"ok\":false,\"error\":\"Неправильний JSON\"}");
        return;
    }
    Settings& s = settings_get();
    if (doc.containsKey("wifiSSID")) s.wifiSSID = doc["wifiSSID"].as<String>();
    if (doc.containsKey("wifiPass")) s.wifiPass = doc["wifiPass"].as<String>();
    settings_save();
    Serial.printf("WiFi settings updated: SSID=%s\n", s.wifiSSID.c_str());
    _server.send(200, "application/json", "{\"ok\":true}");
}

static void handleDelete() {
    String body = _server.arg("plain");
    StaticJsonDocument<256> doc;
    DeserializationError err = deserializeJson(doc, body);
    if (err || !doc.containsKey("filename")) {
        _server.send(400, "application/json", "{\"ok\":false,\"error\":\"Неправильний запит\"}");
        return;
    }
    String filename = doc["filename"].as<String>();
    if (!filename.startsWith("/")) filename = "/" + filename;

    // Delete the book file
    String bookPath = String(BOOKS_DIR) + filename;
    if (!SD.exists(bookPath.c_str())) {
        _server.send(404, "application/json", "{\"ok\":false,\"error\":\"Файл не знайдено\"}");
        return;
    }
    SD.remove(bookPath.c_str());
    Serial.printf("Deleted book: %s\n", bookPath.c_str());

    // Delete progress file if it exists
    String progressPath = String(PROGRESS_DIR) + filename + ".json";
    if (SD.exists(progressPath.c_str())) {
        SD.remove(progressPath.c_str());
        Serial.printf("Deleted progress: %s\n", progressPath.c_str());
    }

    // Delete library cache so it rebuilds on next scan
    const char* cachePath = "/books/.library_cache.json";
    if (SD.exists(cachePath)) {
        SD.remove(cachePath);
        Serial.println("Removed library cache");
    }

    _server.send(200, "application/json", "{\"ok\":true}");
}

// Нижній регістр і для кирилиці (Arduino toLowerCase знає лише ASCII); довжина в байтах не змінюється
static String utf8Lower(const String& in) {
    String s = in;
    for (int i = 0; i < (int)s.length(); i++) {
        uint8_t c = s[i];
        if (c >= 'A' && c <= 'Z') { s.setCharAt(i, c + 32); continue; }
        if (i + 1 >= (int)s.length()) break;
        uint8_t d = s[i + 1];
        if (c == 0xD0 && d >= 0x90 && d <= 0x9F) { s.setCharAt(i + 1, d + 0x20); i++; }                  // А–П
        else if (c == 0xD0 && d >= 0xA0 && d <= 0xAF) { s.setCharAt(i, 0xD1); s.setCharAt(i + 1, d - 0x20); i++; }   // Р–Я
        else if (c == 0xD0 && d >= 0x80 && d <= 0x8F) { s.setCharAt(i, 0xD1); s.setCharAt(i + 1, d + 0x10); i++; }   // Ѐ–Џ: Є І Ї Ё
        else if (c == 0xD2 && d == 0x90) { s.setCharAt(i + 1, 0x91); i++; }                              // Ґ
        else if (c >= 0xC0) i++;
    }
    return s;
}

// Рядок для JSON: лапки й \ екрановані, керівні символи (\n, мітки картинок \x01) — пробіл
static String jsonEsc(const String& in) {
    String out;
    out.reserve(in.length() + 8);
    for (int i = 0; i < (int)in.length(); i++) {
        char c = in[i];
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if ((uint8_t)c < 0x20) out += ' ';
        else out += c;
    }
    return out;
}

static void handleSearch() {
    if (!_reader || _reader->getTitle().length() == 0) {
        _server.send(400, "application/json", "{\"ok\":false,\"error\":\"На пристрої не відкрито книжку\"}");
        return;
    }
    String query = _server.arg("q");
    if (query.length() == 0) {
        _server.send(400, "application/json", "{\"ok\":false,\"error\":\"Порожній запит\"}");
        return;
    }
    query = utf8Lower(query);

    String json = "{\"book\":\"" + jsonEsc(_reader->getTitle()) + "\",\"results\":[";
    int totalChapters = _reader->getTotalChapters();
    int found = 0;
    const int MAX_RESULTS = 20;

    for (int ch = 0; ch < totalChapters && found < MAX_RESULTS; ch++) {
        yield();
        String text = _reader->getParser().getChapterText(ch);
        String lower = utf8Lower(text);   // та сама довжина в байтах — позиції збігаються з text
        int pos = 0;
        while (pos >= 0 && found < MAX_RESULTS) {
            pos = lower.indexOf(query, pos);
            if (pos < 0) break;
            // Extract context: 40 chars around match
            int ctxStart = max(0, pos - 60);
            int ctxEnd = min((int)text.length(), pos + (int)query.length() + 60);
            while (ctxStart > 0 && ((uint8_t)text[ctxStart] & 0xC0) == 0x80) ctxStart--;   // не посеред літери
            while (ctxEnd < (int)text.length() && ((uint8_t)text[ctxEnd] & 0xC0) == 0x80) ctxEnd++;
            String context = jsonEsc(text.substring(ctxStart, ctxEnd));
            if (found > 0) json += ",";
            json += "{\"ch\":" + String(ch) + ",\"pos\":" + String(pos) +
                    ",\"ctx\":\"" + context + "\"}";
            found++;
            pos += query.length();
        }
        text = String();  // free
    }
    json += "]}";
    _server.send(200, "application/json", json);
    Serial.printf("Search '%s': %d results\n", query.c_str(), found);
}

void wifi_upload_init() {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    _connecting = false;
    _error = false;
    _errorMsg = "";
}

void wifi_upload_start() {
    if (_running || _connecting) return;

    const Settings& s = settings_get();
    if (s.wifiSSID.length() == 0) {
        _error = true;
        _errorMsg = "Wi-Fi не налаштовано";
        Serial.println("WiFi: No SSID configured");
        return;
    }

    Serial.printf("WiFi: Starting connection to %s\n", s.wifiSSID.c_str());

    _connecting = true;
    _error = false;
    _errorMsg = "";
    _connectStart = millis();

    sync_wait_idle();
    WiFi.mode(WIFI_STA);
    WiFi.begin(s.wifiSSID.c_str(), s.wifiPass.c_str());
}

void wifi_upload_stop() {
    if (!_running && !_connecting) return;
    _server.stop();
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    _running = false;
    _connecting = false;
    _error = false;
    _errorMsg = "";
}

void wifi_upload_handle() {
    if (_running) {
        _server.handleClient();
        return;
    }

    // Handle connection attempt without blocking the UI draw loop.
    if (_connecting) {
        wl_status_t status = WiFi.status();

        if (status == WL_CONNECTED) {
            Serial.printf("WiFi connected: %s\n", WiFi.localIP().toString().c_str());

            _server.on("/", HTTP_GET, handleRoot);
            _server.on("/upload", HTTP_POST, handleUploadComplete, handleUploadData);
            _server.on("/list", HTTP_GET, handleList);
            _server.on("/settings", HTTP_POST, handleSettings);
            _server.on("/delete", HTTP_POST, handleDelete);
            _server.on("/search", HTTP_GET, handleSearch);
            _server.begin();

            _running = true;
            _connecting = false;
            _error = false;
            _errorMsg = "";
        } else if (millis() - _connectStart >= CONNECT_TIMEOUT_MS) {
            Serial.println("WiFi connection failed: timeout");
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);

            _error = true;
            _errorMsg = "Не вдалося під'єднатися";
            _connecting = false;
        }
    }
}

bool wifi_upload_running() {
    return _running;
}

bool wifi_upload_connecting() {
    return _connecting;
}

bool wifi_upload_has_error() {
    return _error;
}

const char* wifi_upload_get_error() {
    return _errorMsg.c_str();
}

String wifi_upload_ip() {
    if (_running && WiFi.status() == WL_CONNECTED) {
        return WiFi.localIP().toString();
    }
    return "Not connected";
}
