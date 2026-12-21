#include "epub.h"
#include "miniz.h"
#include "debug_console.h"
#include <esp_rom_crc.h>
#include <esp_heap_caps.h>
#include <Preferences.h>
#include <SD.h>
#define z_stream     mz_stream
#define Z_OK         MZ_OK
#define Z_STREAM_END MZ_STREAM_END
#define Z_FINISH     MZ_FINISH
#define MAX_WBITS    15
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <algorithm>
#include <SD.h>

// ═══════════════════════════════════════════════════════════════════
// ZipReader — lightweight ZIP reader using ESP-IDF zlib
// ═══════════════════════════════════════════════════════════════════

static uint16_t read16(const uint8_t* p) { return p[0] | (p[1] << 8); }
static uint32_t read32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24); }
static String decodeEntities(const String& input);
static String stripTagsAndTrim(const String& html);
static String urlDecodePathComponent(const String& input);
static bool extractImageAttr(const String& tagContent, String& outSrc);

bool ZipReader::open(const char* path) {
    close();

    // On ESP32 Arduino, SD card is mounted at /sd in VFS.
    // Arduino SD.open() handles this transparently, but POSIX fopen() needs
    // the full VFS path.  Prepend /sd if the caller passes a bare SD path.
    String vfsPath;
    if (strncmp(path, "/sd", 3) == 0) {
        vfsPath = path;
    } else {
        vfsPath = String("/sd") + path;
    }

    Serial.printf("ZIP: opening %s (vfs: %s)\n", path, vfsPath.c_str());
    _f = fopen(vfsPath.c_str(), "rb");
    _vfsPath = vfsPath;
    if (!_f) {
        Serial.printf("ZIP: cannot open %s (errno %d)\n", vfsPath.c_str(), errno);
        return false;
    }
    return parseCentralDirectory();
}

void ZipReader::close() {
    if (_f) { fclose(_f); _f = nullptr; }
    _entries.clear();
}

bool ZipReader::parseCentralDirectory() {
    // Find End of Central Directory record (search backwards)
    fseek(_f, 0, SEEK_END);
    long fileSize = ftell(_f);
    long searchStart = (fileSize > 65558) ? fileSize - 65558 : 0;
    long searchLen = fileSize - searchStart;

    uint8_t* buf = (uint8_t*)malloc(searchLen);
    if (!buf) return false;

    fseek(_f, searchStart, SEEK_SET);
    fread(buf, 1, searchLen, _f);

    long eocdOff = -1;
    for (long i = searchLen - 22; i >= 0; i--) {
        if (buf[i] == 0x50 && buf[i+1] == 0x4b &&
            buf[i+2] == 0x05 && buf[i+3] == 0x06) {
            eocdOff = i;
            break;
        }
    }
    if (eocdOff < 0) { free(buf); return false; }

    uint16_t numEntries = read16(buf + eocdOff + 10);
    uint32_t cdSize     = read32(buf + eocdOff + 12);
    uint32_t cdOffset   = read32(buf + eocdOff + 16);
    free(buf);

    // Read central directory
    uint8_t* cd = (uint8_t*)malloc(cdSize);
    if (!cd) return false;

    fseek(_f, cdOffset, SEEK_SET);
    fread(cd, 1, cdSize, _f);

    uint32_t pos = 0;
    for (int i = 0; i < numEntries && pos + 46 <= cdSize; i++) {
        if (read32(cd + pos) != 0x02014b50) break;

        ZipEntry entry;
        entry.compression_method = read16(cd + pos + 10);
        entry.crc_32             = read32(cd + pos + 16);
        entry.compressed_size    = read32(cd + pos + 20);
        entry.uncompressed_size  = read32(cd + pos + 24);
        entry.local_header_offset = read32(cd + pos + 42);

        uint16_t nameLen    = read16(cd + pos + 28);
        uint16_t extraLen   = read16(cd + pos + 30);
        uint16_t commentLen = read16(cd + pos + 32);

        if (pos + 46 + nameLen > cdSize) break;

        char* name = (char*)malloc(nameLen + 1);
        memcpy(name, cd + pos + 46, nameLen);
        name[nameLen] = 0;
        entry.name = String(name);
        free(name);

        _entries.push_back(entry);
        pos += 46 + nameLen + extraLen + commentLen;
    }
    free(cd);

    Serial.printf("ZIP: found %d entries\n", _entries.size());
    return _entries.size() > 0;
}

bool ZipReader::fileExists(const char* name) {
    for (const auto& e : _entries) {
        if (e.name == name) return true;
    }
    return false;
}

bool ZipReader::getFileSignature(const char* name, uint32_t& outCrc32, uint32_t& compressedSize,
                                 uint32_t& uncompressedSize, uint16_t& compressionMethod) {
    for (const auto& e : _entries) {
        if (e.name != name) continue;
        outCrc32 = e.crc_32;
        compressedSize = e.compressed_size;
        uncompressedSize = e.uncompressed_size;
        compressionMethod = e.compression_method;
        return true;
    }
    return false;
}

static bool zipSeekToData(FILE* f, const ZipEntry& entry) {
    fseek(f, entry.local_header_offset, SEEK_SET);
    uint8_t lfh[30];
    if (fread(lfh, 1, 30, f) != 30) return false;
    if (read32(lfh) != 0x04034b50) return false;

    uint16_t nameLen  = read16(lfh + 26);
    uint16_t extraLen = read16(lfh + 28);
    long dataOffset = entry.local_header_offset + 30 + nameLen + extraLen;
    return fseek(f, dataOffset, SEEK_SET) == 0;
}

// Один запис архіву в пам'ять (PSRAM). why — причина невдачі, для журналу.
uint8_t* ZipReader::readEntry(const ZipEntry& entry, size_t* outSize, const char** why) {
    *outSize = 0;
    if (!zipSeekToData(_f, entry)) { *why = "seek/local header"; return nullptr; }

    if (entry.compression_method == 0) {
        // STORED — just read directly
        uint8_t* data = (uint8_t*)ps_malloc(entry.uncompressed_size + 1);
        if (!data) { *why = "no memory"; return nullptr; }
        if (fread(data, 1, entry.uncompressed_size, _f) != entry.uncompressed_size) {
            free(data); *why = "short read"; return nullptr;
        }
        if (esp_rom_crc32_le(0, data, entry.uncompressed_size) != entry.crc_32) {
            free(data); *why = "crc"; return nullptr;
        }
        data[entry.uncompressed_size] = 0;
        *outSize = entry.uncompressed_size;
        return data;
    }
    if (entry.compression_method != 8) { *why = "unsupported compression"; return nullptr; }

    // DEFLATE — inflate using zlib
    uint8_t* compressed = (uint8_t*)ps_malloc(entry.compressed_size + 1);
    if (!compressed) { *why = "no memory"; return nullptr; }
    if (fread(compressed, 1, entry.compressed_size, _f) != entry.compressed_size) {
        free(compressed); *why = "short read"; return nullptr;
    }

    uint8_t* data = (uint8_t*)ps_malloc(entry.uncompressed_size + 1);
    if (!data) { free(compressed); *why = "no memory"; return nullptr; }

    z_stream strm;
    memset(&strm, 0, sizeof(strm));
    strm.next_in   = compressed;
    strm.avail_in  = entry.compressed_size;
    strm.next_out  = data;
    strm.avail_out = entry.uncompressed_size;

    if (inflateInit2(&strm, -MAX_WBITS) != Z_OK) {
        free(compressed); free(data); *why = "inflateInit"; return nullptr;
    }
    int ret = inflate(&strm, Z_FINISH);
    inflateEnd(&strm);
    free(compressed);

    if (ret != Z_STREAM_END && ret != Z_OK) {
        free(data);
        *why = "inflate";
        Serial.printf("ZIP: inflate ret=%d\n", ret);
        return nullptr;
    }
    // Контрольна сума з архіву: розпакувалось без помилки, але не те — читання з картки підвело
    if (strm.total_out != entry.uncompressed_size || esp_rom_crc32_le(0, data, entry.uncompressed_size) != entry.crc_32) {
        free(data);
        *why = "crc";
        return nullptr;
    }

    data[entry.uncompressed_size] = 0;
    *outSize = entry.uncompressed_size;
    return data;
}

// Перевідкрити файл архіву (після збою читання з картки). Кілька спроб з паузами: картка після збою
// буває не відповідає кілька сотень мілісекунд.
bool ZipReader::reopen() {
    if (!_vfsPath.length()) return false;
    if (_f) { fclose(_f); _f = nullptr; }
    static const int waitMs[] = {50, 300, 1000};
    for (int i = 0; i < 3; i++) {
        delay(waitMs[i]);
        _f = fopen(_vfsPath.c_str(), "rb");
        if (_f) return true;
        Serial.printf("ZIP: перевідкрити %s не вдалось (спроба %d, errno %d)\n", _vfsPath.c_str(), i + 1, errno);
    }
    return false;
}

uint8_t* ZipReader::readFile(const char* name, size_t* outSize) {
    *outSize = 0;
    // Файл закрито після невдалого перевідкриття — спробувати знову зараз, а не падати мовчки до кінця книжки
    if (!_f && !_entries.empty() && !reopen()) {
        Serial.printf("ZIP: %s — архів не відкривається\n", name);
        return nullptr;
    }
    if (!_f) return nullptr;

    for (const auto& entry : _entries) {
        if (entry.name != name) continue;
        const char* why = "";
        uint8_t* data = readEntry(entry, outSize, &why);
        if (data) return data;
        // Читання з картки буває зривається (напр., поки поруч працює Wi-Fi чи інше завдання) — один повтор
        // з перевідкритим файлом; причину — в журнал, щоб було видно, що сталось.
        Serial.printf("ZIP: %s не прочиталось (%s, errno %d, heap %u, largest %u) — пробую ще раз\n", name, why,
                      errno, (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        const char* why1 = why;
        if (reopen()) data = readEntry(entry, outSize, &why);
        else why = "не перевідкрився";
        if (!data) Serial.printf("ZIP: %s не прочиталось і вдруге (%s)\n", name, why);
        {   // слід у NVS (консоль: resets) — щоб причину було видно й тоді, коли кабель не підключений
            Preferences d;
            d.begin("diag", false);
            d.putUInt("zipfail", d.getUInt("zipfail", 0) + 1);
            d.putString("zip", String(_vfsPath.substring(_vfsPath.lastIndexOf('/') + 1)) + " | " + name + " | " +
                               why1 + (data ? " → повтор ОК" : String(" → і вдруге: ") + why) +
                               " | heap " + String((unsigned)ESP.getFreeHeap()));
            d.end();
        }
        return data;
    }
    Serial.printf("ZIP: %s немає в архіві\n", name);
    return nullptr;
}

// Потоково розпакувати запис у sink шматками по 1 КБ і звірити CRC32 з архівом. why — причина невдачі.
bool ZipReader::streamEntry(const ZipEntry& entry, const std::function<bool(const uint8_t*, size_t)>& sink,
                            const char** why) {
    if (!zipSeekToData(_f, entry)) { *why = "seek/local header"; return false; }
    uint32_t crc = 0, total = 0;
    uint8_t inBuf[1024];
    if (entry.compression_method == 0) {
        uint32_t remaining = entry.uncompressed_size;
        while (remaining > 0) {
            size_t want = remaining > sizeof(inBuf) ? sizeof(inBuf) : remaining;
            size_t n = fread(inBuf, 1, want, _f);
            if (n != want) { *why = "short read"; return false; }
            crc = esp_rom_crc32_le(crc, inBuf, n);
            if (!sink(inBuf, n)) { *why = "write"; return false; }
            remaining -= n;
            total += n;
            yield();
        }
    } else if (entry.compression_method == 8) {
        uint8_t outBuf[1024];
        z_stream strm;
        memset(&strm, 0, sizeof(strm));
        if (inflateInit2(&strm, -MAX_WBITS) != Z_OK) { *why = "inflateInit"; return false; }
        uint32_t compressedRemaining = entry.compressed_size;
        bool ok = true;
        while (ok) {
            if (strm.avail_in == 0 && compressedRemaining > 0) {
                size_t want = compressedRemaining > sizeof(inBuf) ? sizeof(inBuf) : compressedRemaining;
                size_t n = fread(inBuf, 1, want, _f);
                if (n != want) { *why = "short read"; ok = false; break; }
                compressedRemaining -= n;
                strm.next_in = inBuf;
                strm.avail_in = n;
            }
            strm.next_out = outBuf;
            strm.avail_out = sizeof(outBuf);
            // Z_NO_FLUSH і на останньому шматку: з Z_FINISH miniz повертає Z_BUF_ERROR, коли вихід не влазить у 1 КБ
            uint32_t inBefore = strm.avail_in;
            int ret = inflate(&strm, Z_NO_FLUSH);
            size_t produced = sizeof(outBuf) - strm.avail_out;
            if (produced) {
                crc = esp_rom_crc32_le(crc, outBuf, produced);
                total += produced;
                if (!sink(outBuf, produced)) { *why = "write"; ok = false; break; }
            }
            if (ret == Z_STREAM_END) break;
            bool progress = produced || strm.avail_in != inBefore;
            if (ret == Z_BUF_ERROR && progress) continue;
            if (ret == Z_BUF_ERROR && compressedRemaining == 0 && strm.avail_in == 0) { *why = "inflate (обірвано)"; ok = false; break; }
            if (ret != Z_OK && ret != Z_BUF_ERROR) { *why = "inflate"; ok = false; break; }
            if (!progress && compressedRemaining == 0 && strm.avail_in == 0) { *why = "inflate (обірвано)"; ok = false; break; }
            yield();
        }
        inflateEnd(&strm);
        if (!ok) return false;
    } else {
        *why = "unsupported compression";
        return false;
    }
    if (total != entry.uncompressed_size) { *why = "size"; return false; }
    if (crc != entry.crc_32) { *why = "crc"; return false; }
    return true;
}

bool ZipReader::extractFileTo(const char* name, const char* outPath, size_t* outSize) {
    if (outSize) *outSize = 0;
    if (!name || !outPath) return false;
    if (!_f && (_entries.empty() || !reopen())) return false;

    for (const auto& entry : _entries) {
        if (entry.name != name) continue;
        File out = SD.open(outPath, FILE_WRITE);
        if (!out || out.isDirectory()) {
            if (out) out.close();
            return false;
        }
        const char* why = "";
        bool ok = streamEntry(entry, [&](const uint8_t* d, size_t n) { return out.write(d, n) == n; }, &why);
        size_t finalSize = out.size();
        out.close();
        if (!ok || finalSize != entry.uncompressed_size) {
            Serial.printf("ZIP: %s → %s не вдалось (%s)\n", name, outPath, why);
            SD.remove(outPath);
            return false;
        }
        if (outSize) *outSize = finalSize;
        return true;
    }
    return false;
}

// Перевірити весь архів: кожен запис розпакувати й звірити CRC32. bad — перший зіпсований запис і причина.
bool ZipReader::verifyAll(String& bad, const std::function<void(int)>& progress) {
    if (!_f) { bad = "архів не відкрито"; return false; }
    if (_entries.empty()) { bad = "порожній архів"; return false; }
    uint64_t all = 0, done = 0;
    for (const auto& e : _entries) all += e.compressed_size;
    int shown = -1;
    for (const auto& entry : _entries) {
        if (entry.name.endsWith("/")) continue;        // тека
        wd_beat("zip:verify");
        int pct = all ? (int)(done * 100 / all) : 0;
        if (progress && pct / 5 != shown) { shown = pct / 5; progress(pct); }
        done += entry.compressed_size;
        const char* why = "";
        if (!streamEntry(entry, [](const uint8_t*, size_t) { return true; }, &why)) {
            bad = entry.name + ": " + why;
            return false;
        }
    }
    return true;
}


// ═══════════════════════════════════════════════════════════════════
// Simple XML helpers (no dependency on tinyxml2)
// ═══════════════════════════════════════════════════════════════════

// Find attribute value: <...tag... attr="value"...>
static String xmlAttr(const char* xml, const char* tag, const char* attr) {
    const char* p = xml;
    while ((p = strstr(p, tag)) != nullptr) {
        const char* tagEnd = strchr(p, '>');
        if (!tagEnd) { p++; continue; }

        String attrSearch = String(attr) + "=\"";
        const char* a = strstr(p, attrSearch.c_str());
        if (a && a < tagEnd) {
            a += attrSearch.length();
            const char* end = strchr(a, '"');
            if (end && end < tagEnd + 1) {
                return String(a, end - a);
            }
        }
        p = tagEnd;
    }
    return "";
}

// Find text between <tag>...</tag>
static String xmlText(const char* xml, const char* tag) {
    String openTag = String("<") + tag;
    const char* p = strstr(xml, openTag.c_str());
    if (!p) return "";
    const char* start = strchr(p, '>');
    if (!start) return "";
    start++;
    String closeTag = String("</") + tag + ">";
    const char* end = strstr(start, closeTag.c_str());
    if (!end) return "";
    return String(start, end - start);
}


// ═══════════════════════════════════════════════════════════════════
// EpubParser
// ═══════════════════════════════════════════════════════════════════

bool EpubParser::open(const char* filepath) {
    close();
    Serial.printf("EPUB: open start (heap: %d)\n", (int)ESP.getFreeHeap());
    if (!_zip.open(filepath)) return false;
    if (!parseContainer()) { close(); return false; }
    // ключ книжки для кешу тексту: шлях і розмір (як у кешу рядків)
    File bf = SD.open(filepath, FILE_READ);
    uint32_t sz = bf ? (uint32_t)bf.size() : 0;
    if (bf) bf.close();
    uint32_t k = esp_rom_crc32_le(0, (const uint8_t*)filepath, strlen(filepath));
    k = esp_rom_crc32_le(k, (const uint8_t*)&sz, sizeof sz);
    char key[12];
    snprintf(key, sizeof key, "%08x", (unsigned)k);
    _bookKey = key;
    loadVirtualChapters();
    return true;
}

// ─── Частини великих документів (один раз, кеш /books/.textcache) ─────
// Однофайловий EPUB (уся книжка в одному XHTML на 1 МБ, як «Артеміда» з Calibre) верстався цілком: 12–17 с
// при кожній новій верстці. Великий документ один раз розбираємо в текст (spineText), пишемо в
// <ключ>_s<N>.txt і ріжемо на частини ~SPLIT_PART байтів по межах абзаців; читалка бачить їх як розділи.

static const char* TEXT_CACHE_DIR = "/books/.textcache";
static const uint32_t SPLIT_XHTML = 250000;     // документ, більший за це (розпакований), ділимо
static const uint32_t SPLIT_PART = 120000;      // байтів тексту в частині (~60 тис. літер кирилицею)
static const uint32_t VMAP_MAGIC = 0x31504D56;  // "VMP1"

String EpubParser::textCachePath(int spine) const {
    return String(TEXT_CACHE_DIR) + "/" + _bookKey + "_s" + String(spine) + ".txt";
}

String EpubParser::vmapPath() const { return String(TEXT_CACHE_DIR) + "/" + _bookKey + ".vmap"; }

bool EpubParser::loadVirtualChapters() {
    _virt.clear();
    File f = SD.open(vmapPath(), FILE_READ);
    if (!f) return false;
    uint32_t hdr[2];
    bool ok = f.read((uint8_t*)hdr, sizeof hdr) == sizeof hdr && hdr[0] == VMAP_MAGIC && hdr[1] < 20000;
    for (uint32_t i = 0; ok && i < hdr[1]; i++) {
        VChapter c;
        ok = f.read((uint8_t*)&c, sizeof c) == sizeof c && c.spine >= 0 && c.spine < (int32_t)_spine.size();
        if (ok) _virt.push_back(c);
    }
    f.close();
    if (!ok) _virt.clear();
    return ok;
}

bool EpubParser::needsSplit() {
    if (!_virt.empty()) return false;
    for (const auto& sp : _spine) {
        uint32_t crc = 0, cs = 0, us = 0; uint16_t m = 0;
        if (_zip.getFileSignature(sp.href.c_str(), crc, cs, us, m) && us > SPLIT_XHTML) return true;
    }
    return false;
}

bool EpubParser::prepareSplit() {
    if (!SD.exists(TEXT_CACHE_DIR)) SD.mkdir(TEXT_CACHE_DIR);
    std::vector<VChapter> virt;
    for (int s = 0; s < (int)_spine.size(); s++) {
        uint32_t crc = 0, cs = 0, us = 0; uint16_t m = 0;
        if (!_zip.getFileSignature(_spine[s].href.c_str(), crc, cs, us, m) || us <= SPLIT_XHTML) {
            virt.push_back({ (int32_t)s, 0, 0 });
            continue;
        }
        String text = spineText(s);
        uint32_t len = text.length();
        File f = SD.open(textCachePath(s), FILE_WRITE);
        if (!f || f.write((const uint8_t*)text.c_str(), len) != len) {
            if (f) f.close();
            return false;
        }
        f.close();
        uint32_t pos = 0, parts = 0;
        while (pos < len) {
            uint32_t end = min(len, pos + SPLIT_PART);
            if (end < len) {                          // межа — кінець абзацу (\n) після позначки, недалеко
                int nl = text.indexOf('\n', end);
                end = (nl >= 0 && (uint32_t)nl - end < 30000) ? (uint32_t)nl + 1 : end;
                while (end < len && ((uint8_t)text[end] & 0xC0) == 0x80) end++;   // не посеред літери
            }
            virt.push_back({ (int32_t)s, pos, end - pos });
            pos = end;
            parts++;
        }
        Serial.printf("EPUB: документ %d (%u Б тексту) → %u частин\n", s, (unsigned)len, (unsigned)parts);
        yield();
    }
    File f = SD.open(vmapPath(), FILE_WRITE);
    if (!f) return false;
    uint32_t hdr[2] = { VMAP_MAGIC, (uint32_t)virt.size() };
    bool ok = f.write((const uint8_t*)hdr, sizeof hdr) == sizeof hdr;
    for (const auto& c : virt) ok = ok && f.write((const uint8_t*)&c, sizeof c) == sizeof c;
    f.close();
    if (!ok) { SD.remove(vmapPath()); return false; }
    _virt = virt;
    return true;
}

int EpubParser::getChapterCount() const { return _virt.empty() ? (int)_spine.size() : (int)_virt.size(); }

int EpubParser::spineOfChapter(int v) const {
    if (_virt.empty()) return v;
    return (v >= 0 && v < (int)_virt.size()) ? _virt[v].spine : -1;
}

int EpubParser::firstChapterOfSpine(int s) const {
    if (_virt.empty()) return s;
    for (int i = 0; i < (int)_virt.size(); i++) if (_virt[i].spine == s) return i;
    return -1;
}

bool EpubParser::isSplitSpine(int s) const {
    for (const auto& c : _virt) if (c.spine == s && c.len > 0) return true;
    return false;
}

String EpubParser::getChapterText(int v) {
    _readFailed = false;
    if (_virt.empty()) return spineText(v);
    if (v < 0 || v >= (int)_virt.size()) { _readFailed = true; return ""; }
    const VChapter& c = _virt[v];
    if (c.len == 0) return spineText(c.spine);
    File f = SD.open(textCachePath(c.spine), FILE_READ);
    if (!f || !f.seek(c.off)) { if (f) f.close(); _readFailed = true; return ""; }
    char* b = (char*)ps_malloc(c.len + 1);
    if (!b) { f.close(); _readFailed = true; return ""; }
    size_t n = f.read((uint8_t*)b, c.len);
    f.close();
    b[n] = 0;
    String out(b);
    free(b);
    return out;
}

String EpubParser::getChapterHtml(int v) { return spineHtml(spineOfChapter(v)); }

String EpubParser::resolveChapterAssetPath(int v, const String& relativePath) {
    return spineAssetPath(spineOfChapter(v), relativePath);
}

String EpubParser::getChapterTitle(int v) {
    int s = spineOfChapter(v);
    String t = spineTitle(s);
    int k = v - firstChapterOfSpine(s);
    if (isSplitSpine(s)) t += " (" + String(k + 1) + ")";
    return t;
}

void EpubParser::close() {
    _zip.close();
    _title = "";
    _author = "";
    _basePath = "";
    _spine.clear();
    _manifest.clear();
    _toc.clear();
    _coverImagePath = "";
    _chapterTitleCache.clear();
    _virt.clear();
    _bookKey = "";
}

bool EpubParser::parseContainer() {
    size_t size;
    uint8_t* data = _zip.readFile("META-INF/container.xml", &size);
    if (!data) {
        Serial.println("EPUB: cannot read container.xml");
        return false;
    }

    String opfPath = xmlAttr((const char*)data, "rootfile", "full-path");
    free(data);

    if (opfPath.length() == 0) {
        Serial.println("EPUB: no rootfile in container.xml");
        return false;
    }

    Serial.printf("EPUB: content.opf at %s\n", opfPath.c_str());
    return parseContentOpf(opfPath.c_str());
}

bool EpubParser::parseContentOpf(const char* opfPath) {
    size_t size;
    uint8_t* data = _zip.readFile(opfPath, &size);
    if (!data) {
        Serial.printf("EPUB: cannot read %s\n", opfPath);
        return false;
    }

    // Extract base path (directory of OPF file)
    _basePath = String(opfPath);
    int lastSlash = _basePath.lastIndexOf('/');
    if (lastSlash >= 0) {
        _basePath = _basePath.substring(0, lastSlash + 1);
    } else {
        _basePath = "";
    }

    const char* xml = (const char*)data;

    // Extract title — try both dc:title and title
    _title = xmlText(xml, "dc:title");
    if (_title.length() == 0) {
        _title = xmlText(xml, "title");
    }
    if (_title.length() == 0) {
        _title = "Untitled";
    }

    _author = xmlText(xml, "dc:creator");
    if (_author.length() == 0) {
        _author = xmlText(xml, "creator");
    }
    _author = stripTagsAndTrim(_author);

    Serial.printf("EPUB: title = %s\n", _title.c_str());

    // Build manifest and detect cover image metadata.
    _manifest.clear();
    _toc.clear();
    _coverImagePath = "";
    String coverId;
    String navDocPath;
    String ncxPath;

    const char* p = xml;
    while ((p = strstr(p, "<meta")) != nullptr) {
        const char* metaEnd = strchr(p, '>');
        if (!metaEnd) break;

        const char* namePos = strstr(p, "name=\"");
        const char* contentPos = strstr(p, "content=\"");
        if (namePos && contentPos && namePos < metaEnd && contentPos < metaEnd) {
            namePos += 6;
            const char* nameEnd = strchr(namePos, '"');
            contentPos += 9;
            const char* contentEnd = strchr(contentPos, '"');
            if (nameEnd && contentEnd && nameEnd <= metaEnd && contentEnd <= metaEnd) {
                String name = String(namePos, nameEnd - namePos);
                if (name == "cover") {
                    coverId = String(contentPos, contentEnd - contentPos);
                }
            }
        }
        p = metaEnd + 1;
    }

    p = xml;
    while ((p = strstr(p, "<item ")) != nullptr) {
        const char* itemEnd = strchr(p, '>');
        if (!itemEnd) break;

        // Extract id/href/media metadata from this <item> tag
        String id, href, mediaType, properties;
        const char* scan = p;

        // Extract id
        const char* idPos = strstr(scan, "id=\"");
        if (idPos && idPos < itemEnd) {
            idPos += 4;
            const char* idEnd = strchr(idPos, '"');
            if (idEnd) id = String(idPos, idEnd - idPos);
        }

        // Extract href
        const char* hrefPos = strstr(scan, "href=\"");
        if (hrefPos && hrefPos < itemEnd) {
            hrefPos += 6;
            const char* hrefEnd = strchr(hrefPos, '"');
            if (hrefEnd) href = String(hrefPos, hrefEnd - hrefPos);
        }

        const char* mediaPos = strstr(scan, "media-type=\"");
        if (mediaPos && mediaPos < itemEnd) {
            mediaPos += 12;
            const char* mediaEnd = strchr(mediaPos, '"');
            if (mediaEnd) mediaType = String(mediaPos, mediaEnd - mediaPos);
        }

        const char* propsPos = strstr(scan, "properties=\"");
        if (propsPos && propsPos < itemEnd) {
            propsPos += 12;
            const char* propsEnd = strchr(propsPos, '"');
            if (propsEnd) properties = String(propsPos, propsEnd - propsPos);
        }

        if (id.length() > 0 && href.length() > 0) {
            ManifestItem item;
            item.id = id;
            item.href = _basePath + href;
            item.mediaType = mediaType;
            item.properties = properties;
            _manifest.push_back(item);

            String hrefLower = href;
            hrefLower.toLowerCase();
            bool isImage = mediaType == "image/jpeg" || mediaType == "image/jpg" || mediaType == "image/png";
            String propsLower = properties;
            propsLower.toLowerCase();
            if (_coverImagePath.length() == 0) {
                if ((properties.indexOf("cover-image") >= 0 && isImage) ||
                    (coverId.length() > 0 && id == coverId) ||
                    (isImage && hrefLower.indexOf("cover") >= 0)) {
                    _coverImagePath = item.href;
                }
            }

            if (navDocPath.length() == 0 && propsLower.indexOf("nav") >= 0) {
                navDocPath = item.href;
            }
            if (ncxPath.length() == 0 && (mediaType == "application/x-dtbncx+xml" || hrefLower.endsWith(".ncx"))) {
                ncxPath = item.href;
            }
        }

        p = itemEnd + 1;
    }

    // Parse spine — <itemref idref="..."/>
    p = strstr(xml, "<spine");
    if (!p) { free(data); return false; }

    while ((p = strstr(p, "<itemref")) != nullptr) {
        String idref = xmlAttr(p, "itemref", "idref");
        if (idref.length() > 0) {
            // Find in manifest
            for (const auto& mi : _manifest) {
                if (mi.id == idref) {
                    SpineItem si;
                    si.id = mi.id;
                    si.href = mi.href;
                    _spine.push_back(si);
                    break;
                }
            }
        }
        p++;
    }

    if (_coverImagePath.length() == 0) {
        const char* guide = strstr(xml, "<guide");
        if (guide) {
            const char* gp = guide;
            while ((gp = strstr(gp, "<reference")) != nullptr) {
                const char* refEnd = strchr(gp, '>');
                if (!refEnd) break;
                String type = xmlAttr(gp, "reference", "type");
                String href = xmlAttr(gp, "reference", "href");
                type.toLowerCase();
                if (type.indexOf("cover") >= 0 && href.length() > 0) {
                    _coverImagePath = resolveRelativePath(_basePath, href);
                    break;
                }
                gp = refEnd + 1;
            }
        }
    }

    free(data);
    Serial.printf("EPUB: %d chapters in spine\n", _spine.size());
    _chapterTitleCache.assign(_spine.size(), String());

    // Try semantic TOC first (EPUB3 nav document, then EPUB2 NCX).
    // Fall back to spine-derived TOC only if both fail.
    // WDT-safe: stripHtml/decodeEntities now yield() periodically.
    bool haveToc = false;
    if (navDocPath.length() > 0) {
        haveToc = parseNavigationDocument(navDocPath);
        if (haveToc) {
            Serial.printf("EPUB: parsed nav document TOC (%d entries)\n", (int)_toc.size());
        }
    }
    if (!haveToc && ncxPath.length() > 0) {
        haveToc = parseNcx(ncxPath);
        if (haveToc) {
            Serial.printf("EPUB: parsed NCX TOC (%d entries)\n", (int)_toc.size());
        }
    }
    if (!haveToc) {
        buildSpineFallbackToc();
        Serial.printf("EPUB: using spine fallback TOC (%d entries)\n", (int)_toc.size());
    }

    // Manifest is only needed during OPF parsing to resolve spine hrefs.
    // Free it now to reclaim heap (72 items × 4 Strings each ≈ 15-20KB).
    _manifest.clear();
    _manifest.shrink_to_fit();

    Serial.printf("EPUB: open complete (heap: %d)\n", (int)ESP.getFreeHeap());
    return _spine.size() > 0;
}

static String stripFragment(const String& href) {
    int hash = href.indexOf('#');
    if (hash >= 0) return href.substring(0, hash);
    return href;
}

static String stripTagsAndTrim(const String& html) {
    String out;
    bool inTag = false;
    for (int i = 0; i < (int)html.length(); i++) {
        char c = html[i];
        if (c == '<') { inTag = true; continue; }
        if (c == '>') { inTag = false; continue; }
        if (!inTag) out += c;
    }
    out.trim();
    return decodeEntities(out);
}

// Без нових рядків на кожне порівняння і з місця останнього збігу: зміст (NCX/nav) іде в порядку розділів,
// тож пошук майже завжди влучає з першої спроби. Раніше — 291 пункт × 291 розділ з виділенням пам'яті
// на кожне порівняння: понад 5 с чистого CPU; у фоні (ядро 0) це скидало плату сторожем (TASK_WDT).
int EpubParser::findSpineIndexForHref(const String& href) const {
    String target = stripFragment(resolveRelativePath(_basePath, href));
    const char* t = target.c_str();
    size_t tl = target.length();
    int n = (int)_spine.size();
    for (int k = 0; k < n; k++) {
        int i = (_spineHint + k) % n;
        const String& h = _spine[i].href;
        int hl = h.indexOf('#');
        if (hl < 0) hl = h.length();
        if ((size_t)hl == tl && memcmp(h.c_str(), t, tl) == 0) {
            _spineHint = i;
            return i;
        }
    }
    return -1;
}

void EpubParser::buildSpineFallbackToc() {
    _toc.clear();
    for (int i = 0; i < (int)_spine.size(); i++) {
        TocEntry e;
        e.chapterIndex = i;
        e.href = _spine[i].href;
        // Use cached title if already available; otherwise use a cheap
        // placeholder.  Titles are loaded lazily via getChapterTitle()
        // when the TOC screen is actually displayed, avoiding 72 ZIP
        // reads during book open that consumed ~60 KB of heap.
        if (i < (int)_chapterTitleCache.size() && _chapterTitleCache[i].length() > 0) {
            e.label = _chapterTitleCache[i];
        } else {
            e.label = String("Section ") + String(i + 1);
        }
        _toc.push_back(e);
    }
}

bool EpubParser::parseNavigationDocument(const String& navPath) {
    size_t size = 0;
    uint8_t* data = _zip.readFile(navPath.c_str(), &size);
    if (!data) return false;

    String html = String((const char*)data);
    free(data);

    String lower = html;
    lower.toLowerCase();
    int navStart = lower.indexOf("epub:type=\"toc\"");
    if (navStart < 0) navStart = lower.indexOf("type=\"toc\"");
    if (navStart < 0) navStart = lower.indexOf("<nav");
    if (navStart < 0) return false;

    int navTagStart = lower.lastIndexOf("<nav", navStart);
    if (navTagStart >= 0) navStart = navTagStart;
    int navEnd = lower.indexOf("</nav>", navStart);
    if (navEnd < 0) return false;

    String navHtml = html.substring(navStart, navEnd);
    int pos = 0;
    int added = 0;
    while (true) {
        int aStart = navHtml.indexOf("<a", pos);
        if (aStart < 0) break;
        int tagEnd = navHtml.indexOf('>', aStart);
        if (tagEnd < 0) break;
        int close = navHtml.indexOf("</a>", tagEnd);
        if (close < 0) break;

        String tag = navHtml.substring(aStart, tagEnd + 1);
        String href = xmlAttr(tag.c_str(), "a", "href");
        String label = stripTagsAndTrim(navHtml.substring(tagEnd + 1, close));
        int chapterIndex = findSpineIndexForHref(resolveRelativePath(navPath.substring(0, navPath.lastIndexOf('/') + 1), href));
        if (href.length() > 0 && label.length() > 0 && chapterIndex >= 0) {
            TocEntry e;
            e.label = label;
            e.href = href;
            e.chapterIndex = chapterIndex;
            bool dup = false;
            for (const auto& existing : _toc) {
                if (existing.chapterIndex == e.chapterIndex && existing.label == e.label) { dup = true; break; }
            }
            if (!dup) {
                _toc.push_back(e);
                added++;
            }
        }
        pos = close + 4;
    }

    return added > 0;
}

bool EpubParser::parseNcx(const String& ncxPath) {
    size_t size = 0;
    uint8_t* data = _zip.readFile(ncxPath.c_str(), &size);
    if (!data) return false;

    String xml = String((const char*)data);
    free(data);

    int pos = 0;
    int added = 0;
    while (true) {
        yield();  // Prevent WDT on books with many navPoints
        int npStart = xml.indexOf("<navPoint", pos);
        if (npStart < 0) break;
        int npEnd = xml.indexOf("</navPoint>", npStart);
        if (npEnd < 0) break;
        String block = xml.substring(npStart, npEnd);
        String label = xmlText(block.c_str(), "text");
        String href = xmlAttr(block.c_str(), "content", "src");
        label.trim();
        int chapterIndex = findSpineIndexForHref(resolveRelativePath(ncxPath.substring(0, ncxPath.lastIndexOf('/') + 1), href));
        if (href.length() > 0 && label.length() > 0 && chapterIndex >= 0) {
            TocEntry e;
            e.label = label;
            e.href = href;
            e.chapterIndex = chapterIndex;
            bool dup = false;
            for (const auto& existing : _toc) {
                if (existing.chapterIndex == e.chapterIndex && existing.label == e.label) { dup = true; break; }
            }
            if (!dup) {
                _toc.push_back(e);
                added++;
            }
        }
        pos = npEnd + 11;
    }

    return added > 0;
}

String EpubParser::getTocLabel(int index) const {
    if (index < 0 || index >= (int)_toc.size()) return "";
    return _toc[index].label;
}

int EpubParser::getTocChapterIndex(int index) const {
    if (index < 0 || index >= (int)_toc.size()) return -1;
    int s = _toc[index].chapterIndex;
    return s < 0 ? s : firstChapterOfSpine(s);
}

String EpubParser::resolveRelativePath(const String& base, const String& relative) const {
    if (relative.startsWith("/")) return relative;
    String result = base + relative;
    // Resolve ".." components
    while (true) {
        int dotdot = result.indexOf("/..");
        if (dotdot < 0) break;
        int prevSlash = result.lastIndexOf('/', dotdot - 1);
        if (prevSlash < 0) break;
        result = result.substring(0, prevSlash) + result.substring(dotdot + 3);
    }
    return result;
}

String EpubParser::spineText(int index) {
    if (index < 0 || index >= (int)_spine.size()) return "";

    Serial.printf("EPUB: reading chapter %d: %s (heap: %d)\n",
                  index, _spine[index].href.c_str(), (int)ESP.getFreeHeap());
    yield();

    size_t size;
    uint8_t* data = _zip.readFile(_spine[index].href.c_str(), &size);
    if (!data) {
        Serial.printf("EPUB: cannot read chapter %s\n", _spine[index].href.c_str());
        _readFailed = true;
        return "";
    }

    Serial.printf("EPUB: decompressed %d bytes, stripping HTML (heap: %d)\n",
                  (int)size, (int)ESP.getFreeHeap());
    yield();

    String text = stripHtml((const char*)data, size);
    free(data);

    Serial.printf("EPUB: stripped to %d chars (heap: %d)\n",
                  (int)text.length(), (int)ESP.getFreeHeap());

    // Resolve relative image paths in \x01IMG|path\x01 markers to absolute ZIP paths
    if (text.indexOf('\x01') >= 0) {
        String resolved;
        resolved.reserve(text.length() + 128);
        int pos = 0;
        int tlen = text.length();
        while (pos < tlen) {
            if (text[pos] == '\x01' && pos + 5 < tlen && text.substring(pos + 1, pos + 5) == "IMG|") {
                int end = text.indexOf('\x01', pos + 5);
                if (end > pos) {
                    String relPath = text.substring(pos + 5, end);
                    String absPath = spineAssetPath(index, relPath);
                    resolved += '\x01';
                    resolved += "IMG|";
                    resolved += absPath;
                    resolved += '\x01';
                    pos = end + 1;
                    continue;
                }
            }
            resolved += text[pos];
            pos++;
        }
        return resolved;
    }
    return text;
}

String EpubParser::spineHtml(int index) {
    if (index < 0 || index >= (int)_spine.size()) return "";

    size_t size;
    uint8_t* data = _zip.readFile(_spine[index].href.c_str(), &size);
    if (!data) return "";

    String html = String((const char*)data);
    free(data);
    return html;
}

uint8_t* EpubParser::readAsset(const String& zipPath, size_t* outSize) {
    return _zip.readFile(zipPath.c_str(), outSize);
}

bool EpubParser::extractAssetToFile(const String& zipPath, const String& outPath, size_t* outSize) {
    return _zip.extractFileTo(zipPath.c_str(), outPath.c_str(), outSize);
}

String EpubParser::getAssetSignature(const String& zipPath) {
    uint32_t crc32 = 0, compressedSize = 0, uncompressedSize = 0;
    uint16_t compressionMethod = 0;
    if (!_zip.getFileSignature(zipPath.c_str(), crc32, compressedSize, uncompressedSize, compressionMethod)) return "";
    return String(crc32, HEX) + ":" + String(compressedSize, HEX) + ":" +
           String(uncompressedSize, HEX) + ":" + String(compressionMethod, HEX);
}

String EpubParser::spineAssetPath(int chapterIndex, const String& relativePath) {
    if (chapterIndex < 0 || chapterIndex >= (int)_spine.size()) return relativePath;
    String chapterPath = _spine[chapterIndex].href;
    int lastSlash = chapterPath.lastIndexOf('/');
    String chapterBase = (lastSlash >= 0) ? chapterPath.substring(0, lastSlash + 1) : "";
    return resolveRelativePath(chapterBase, relativePath);
}

String EpubParser::spineTitle(int index) {
    if (index < 0 || index >= (int)_spine.size()) return "";

    if (index < (int)_chapterTitleCache.size() && _chapterTitleCache[index].length() > 0) {
        return _chapterTitleCache[index];
    }

    size_t size;
    uint8_t* data = _zip.readFile(_spine[index].href.c_str(), &size);
    if (!data) {
        String fallback = String("Chapter ") + String(index + 1);
        if (index < (int)_chapterTitleCache.size()) _chapterTitleCache[index] = fallback;
        return fallback;
    }

    const char* html = (const char*)data;

    // Try <title> tag first
    String title = xmlText(html, "title");
    if (title.length() > 0) {
        title.trim();
        if (title.length() > 0 && title != "Untitled") {
            free(data);
            if (index < (int)_chapterTitleCache.size()) _chapterTitleCache[index] = title;
            return title;
        }
    }

    // Try <h1>, <h2>, <h3>
    const char* hTags[] = {"h1", "h2", "h3"};
    for (const char* tag : hTags) {
        title = xmlText(html, tag);
        if (title.length() > 0) {
            // Strip any inner HTML tags from the heading
            String clean;
            bool inTag = false;
            for (int i = 0; i < (int)title.length(); i++) {
                if (title[i] == '<') inTag = true;
                else if (title[i] == '>') inTag = false;
                else if (!inTag) clean += title[i];
            }
            clean.trim();
            if (clean.length() > 0) {
                free(data);
                if (index < (int)_chapterTitleCache.size()) _chapterTitleCache[index] = clean;
                return clean;
            }
        }
    }

    free(data);

    // Fall back to spine ID
    String fallback = _spine[index].id.length() > 0 ? _spine[index].id : String("Chapter ") + String(index + 1);
    if (index < (int)_chapterTitleCache.size()) _chapterTitleCache[index] = fallback;
    return fallback;
}

void EpubParser::setChapterTitleCache(const std::vector<String>& titles) {
    // Inject persisted chapter titles into the in-memory cache, preventing ZIP
    // reads for titles that were already extracted on a previous open.
    int n = min((int)titles.size(), (int)_chapterTitleCache.size());
    for (int i = 0; i < n; i++) {
        if (titles[i].length() > 0) {
            _chapterTitleCache[i] = titles[i];
        }
    }
}

// Check if a tag name is a block-level element that should produce a line break
static bool isBlockTag(const String& tag) {
    return tag == "p" || tag == "/p" ||
           tag == "div" || tag == "/div" ||
           tag == "br" || tag == "br/" ||
           tag == "li" || tag == "/li" ||
           tag == "tr" || tag == "/tr" ||
           tag == "blockquote" || tag == "/blockquote" ||
           tag == "section" || tag == "/section" ||
           tag == "article" || tag == "/article" ||
           tag == "aside" || tag == "/aside" ||
           tag == "header" || tag == "/header" ||
           tag == "footer" || tag == "/footer" ||
           tag == "figcaption" || tag == "/figcaption" ||
           tag == "ol" || tag == "/ol" ||
           tag == "ul" || tag == "/ul" ||
           tag == "dl" || tag == "/dl" ||
           tag == "dt" || tag == "/dt" ||
           tag == "dd" || tag == "/dd" ||
           tag == "pre" || tag == "/pre" ||
           tag.startsWith("h") || tag.startsWith("/h");
}

// Decode a single numeric HTML entity (&#NNN; or &#xHH;) to UTF-8
static String decodeNumericEntity(const String& entity) {
    uint32_t codepoint = 0;
    if (entity.startsWith("&#x") || entity.startsWith("&#X")) {
        codepoint = strtoul(entity.c_str() + 3, nullptr, 16);
    } else if (entity.startsWith("&#")) {
        codepoint = strtoul(entity.c_str() + 2, nullptr, 10);
    }

    if (codepoint == 0) return "?";

    // Spaces and invisible characters; everything else is encoded to UTF-8
    // below — the fonts carry Latin-1, Cyrillic and typographic punctuation
    // (U+2010–203A, €, №), so dashes, quotes and ellipses are drawn as is.
    switch (codepoint) {
        case 160:   return " ";    // &nbsp;
        case 173:   return "";     // soft hyphen
        case 8194:  // en space
        case 8195:  // em space
        case 8201:  return " ";    // thin space
        case 8203:  return "";     // zero width space
        case 8260:  return "/";    // fraction slash
    }

    // Encode to UTF-8 for characters the font may support
    char buf[5];
    if (codepoint < 0x80) {
        buf[0] = (char)codepoint; buf[1] = 0;
    } else if (codepoint < 0x800) {
        buf[0] = 0xC0 | (codepoint >> 6);
        buf[1] = 0x80 | (codepoint & 0x3F);
        buf[2] = 0;
    } else if (codepoint < 0x10000) {
        buf[0] = 0xE0 | (codepoint >> 12);
        buf[1] = 0x80 | ((codepoint >> 6) & 0x3F);
        buf[2] = 0x80 | (codepoint & 0x3F);
        buf[3] = 0;
    } else {
        buf[0] = 0xF0 | (codepoint >> 18);
        buf[1] = 0x80 | ((codepoint >> 12) & 0x3F);
        buf[2] = 0x80 | ((codepoint >> 6) & 0x3F);
        buf[3] = 0x80 | (codepoint & 0x3F);
        buf[4] = 0;
    }
    return String(buf);
}

static int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + c - 'a';
    if (c >= 'A' && c <= 'F') return 10 + c - 'A';
    return -1;
}

static String urlDecodePathComponent(const String& input) {
    String out;
    out.reserve(input.length());
    for (int i = 0; i < (int)input.length(); i++) {
        char c = input[i];
        if (c == '%' && i + 2 < (int)input.length()) {
            int hi = hexValue(input[i + 1]);
            int lo = hexValue(input[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out += (char)((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        out += c;
    }
    return out;
}

static bool isAttrNameChar(char c) {
    return isalnum((unsigned char)c) || c == '_' || c == '-' || c == ':';
}

static bool extractImageAttr(const String& tagContent, String& outSrc) {
    outSrc = "";
    int i = 0;
    int len = tagContent.length();
    while (i < len) {
        while (i < len && !isAttrNameChar(tagContent[i])) i++;
        int nameStart = i;
        while (i < len && isAttrNameChar(tagContent[i])) i++;
        if (i <= nameStart) break;

        String name = tagContent.substring(nameStart, i);
        name.toLowerCase();
        while (i < len && isspace((unsigned char)tagContent[i])) i++;

        String value;
        if (i < len && tagContent[i] == '=') {
            i++;
            while (i < len && isspace((unsigned char)tagContent[i])) i++;
            if (i < len && (tagContent[i] == '"' || tagContent[i] == '\'')) {
                char quote = tagContent[i++];
                int valueStart = i;
                while (i < len && tagContent[i] != quote) i++;
                value = tagContent.substring(valueStart, i);
                if (i < len && tagContent[i] == quote) i++;
            } else {
                int valueStart = i;
                while (i < len && !isspace((unsigned char)tagContent[i]) && tagContent[i] != '>') i++;
                value = tagContent.substring(valueStart, i);
            }
        }

        if (name == "src" || name == "href" || name == "xlink:href") {
            int hash = value.indexOf('#');
            int query = value.indexOf('?');
            int cut = -1;
            if (hash >= 0 && query >= 0) cut = min(hash, query);
            else if (hash >= 0) cut = hash;
            else if (query >= 0) cut = query;
            if (cut >= 0) value = value.substring(0, cut);
            value = decodeEntities(value);
            value = urlDecodePathComponent(value);
            value.trim();
            if (value.length() > 0) {
                outSrc = value;
                return true;
            }
        }
    }
    return false;
}

// Decode all HTML entities in a string (named + numeric)
static String decodeEntities(const String& input) {
    String result;
    result.reserve(input.length());

    int i = 0;
    int len = input.length();
    unsigned long lastYieldMs = millis();
    while (i < len) {
        // Yield every 50ms to prevent watchdog timeout on large chapters
        unsigned long nowMs = millis();
        if (nowMs - lastYieldMs >= 50) {
            yield();
            lastYieldMs = nowMs;
        }

        if (input[i] == '&') {
            // Entities are short: look for ';' within 12 chars, not to the end of a 1 MB chapter
            int semi = -1;
            for (int k = i + 1; k < len && k < i + 12; k++) {
                if (input[k] == ';') { semi = k; break; }
                if (input[k] == '&' || input[k] == ' ' || input[k] == '\n') break;
            }
            if (semi > i && semi - i < 12) {
                String entity = input.substring(i, semi + 1);
                String lower = entity;
                lower.toLowerCase();

                // Named entities
                if (lower == "&amp;")    { result += '&';  i = semi + 1; continue; }
                if (lower == "&lt;")     { result += '<';  i = semi + 1; continue; }
                if (lower == "&gt;")     { result += '>';  i = semi + 1; continue; }
                if (lower == "&quot;")   { result += '"';  i = semi + 1; continue; }
                if (lower == "&apos;")   { result += '\''; i = semi + 1; continue; }
                if (lower == "&nbsp;")   { result += ' ';  i = semi + 1; continue; }
                if (lower == "&mdash;")  { result += "\u2014"; i = semi + 1; continue; }
                if (lower == "&ndash;")  { result += "\u2013"; i = semi + 1; continue; }
                if (lower == "&lsquo;")  { result += "\u2018"; i = semi + 1; continue; }
                if (lower == "&rsquo;")  { result += "\u2019"; i = semi + 1; continue; }
                if (lower == "&ldquo;")  { result += "\u201C"; i = semi + 1; continue; }
                if (lower == "&laquo;")  { result += "\u00AB"; i = semi + 1; continue; }
                if (lower == "&raquo;")  { result += "\u00BB"; i = semi + 1; continue; }
                if (lower == "&bdquo;")  { result += "\u201E"; i = semi + 1; continue; }
                if (lower == "&sbquo;")  { result += "\u201A"; i = semi + 1; continue; }
                if (lower == "&rdquo;")  { result += "\u201D"; i = semi + 1; continue; }
                if (lower == "&hellip;") { result += "\u2026"; i = semi + 1; continue; }
                if (lower == "&bull;")   { result += "\u2022 "; i = semi + 1; continue; }
                if (lower == "&trade;")  { result += "(TM)"; i = semi + 1; continue; }
                if (lower == "&copy;")   { result += "\u00A9"; i = semi + 1; continue; }
                if (lower == "&reg;")    { result += "\u00AE"; i = semi + 1; continue; }
                if (lower == "&deg;")    { result += "\u00B0"; i = semi + 1; continue; }
                if (lower == "&shy;")    { result += "";     i = semi + 1; continue; }

                // Numeric entities
                if (entity.startsWith("&#")) {
                    result += decodeNumericEntity(entity);
                    i = semi + 1;
                    continue;
                }

                // Unknown named entity — pass through as-is
            }
        }
        result += input[i];
        i++;
    }
    return result;
}

static void (*_stripProgress)(int) = nullptr;
void epub_set_strip_progress(void (*fn)(int pct)) { _stripProgress = fn; }

String EpubParser::stripHtml(const char* html, size_t len) {
    String result;
    // Text never outgrows its HTML. Reserve all of it: growing a String char by char past its
    // reservation reallocates the PSRAM block every 16 bytes, and in a 1 MB single-file EPUB
    // («Артеміда»: 1 060 218 bytes of XHTML → 924 295 chars) those moves corrupted a byte every ~16.
    if (!result.reserve(len + 1)) Serial.printf("stripHtml: cannot reserve %u bytes\n", (unsigned)len);

    bool inTag = false;
    bool inScript = false;
    bool inStyle = false;
    bool inHead = false;       // <head>: <title> там — назва для вкладки, не текст розділу
    bool collectingTag = false;
    bool isImgTag = false;     // only buffer tag content for img/image tags
    String tagName;
    String tagContent;
    unsigned long lastYieldMs = millis();

    for (size_t i = 0; i < len && html[i]; i++) {
        // Yield every 50ms to prevent watchdog timeout on large chapters
        if ((i & 0x3FF) == 0) {
            unsigned long nowMs = millis();
            if (nowMs - lastYieldMs >= 50) {
                yield();
                lastYieldMs = nowMs;
                if (_stripProgress) _stripProgress((int)((uint64_t)i * 100 / len));
            }
        }

        char c = html[i];

        if (c == '<') {
            inTag = true;
            tagName = "";
            tagContent = "";
            collectingTag = true;
            isImgTag = false;
            continue;
        }

        if (c == '>') {
            inTag = false;
            collectingTag = false;
            tagName.toLowerCase();

            // Detect <img> and <image> tags — extract src and emit marker
            if (tagName == "img" || tagName == "image") {
                // Extract src="..." from buffered tag content
                // Scan raw HTML from tag start to find src= or href= attribute
                String src;
                extractImageAttr(tagContent, src);
                if (src.length() > 0) {
                    if (result.length() > 0 && result[result.length()-1] != '\n')
                        result += '\n';
                    result += '\x01';
                    result += "IMG|";
                    result += src;
                    result += '\x01';
                    result += '\n';
                }
            }

            // Skip script/style content
            if (tagName == "script") inScript = true;
            if (tagName == "/script") inScript = false;
            if (tagName == "style") inStyle = true;
            if (tagName == "/style") inStyle = false;
            if (tagName == "head") inHead = true;
            if (tagName == "/head" || tagName == "body") inHead = false;

            // Block elements → newline
            if (isBlockTag(tagName)) {
                if (result.length() > 0 && result[result.length()-1] != '\n') {
                    result += '\n';
                }
            }
            continue;
        }

        if (inTag) {
            if (collectingTag && c != ' ' && c != '/' && c != '\n' && c != '\r') {
                tagName += c;
            } else {
                if (collectingTag) {
                    // Tag name complete — check if it's an img tag
                    collectingTag = false;
                    String lowerTag = tagName;
                    lowerTag.toLowerCase();
                    isImgTag = (lowerTag == "img" || lowerTag == "image");
                }
                // Only buffer tag content for img/image tags to save memory
                if (isImgTag) {
                    tagContent += c;
                }
            }
            continue;
        }

        if (inScript || inStyle || inHead) continue;

        // Collapse whitespace
        if (c == '\r') continue;
        if (c == '\n' || c == '\t') c = ' ';
        if (c == ' ' && result.length() > 0 && result[result.length()-1] == ' ') continue;

        result += c;
    }

    // Decode all HTML entities (named + numeric, including UTF-8)
    result = decodeEntities(result);

    // Trim leading/trailing whitespace
    result.trim();
    return result;
}
