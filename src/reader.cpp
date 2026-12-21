#include "debug_console.h"
#include "reader.h"
#include "display.h"
#include "config.h"
#include "settings.h"
#include "storage_utils.h"
#include "inline_image.h"
#include "debug_trace.h"
#include <ArduinoJson.h>
#include <SD.h>
#include <Preferences.h>
#include <esp_rom_crc.h>
#include "sync.h"
#include "library.h"
#include <esp_heap_caps.h>
#include <algorithm>

static Preferences _prefs;

static ReaderProgressFn _progressFn = nullptr;
void reader_set_progress(ReaderProgressFn fn) { _progressFn = fn; }
static void progress(const char* stage, int pct, bool canStart = true) {
    if (_progressFn) _progressFn(stage, pct, canStart);
}
static void stripProgress(int pct) { progress("Розбираю текст", pct); }

// Whole chapters: single-file EPUBs keep the entire book in one spine item (Артеміда: 918 K chars,
// 1516 pages — 12 s to wrap once, then the per-book line cache). 120 K used to cut such books to ~1/8.
static const int MAX_WRAP_TEXT_CHARS = 2000000;

// Наступний розділ у фоні (prefetchTask нижче)
static volatile int _bgState = 0;           // 0 — нічого, 1 — розкладає, 2 — закінчила
static volatile bool _bgCancel = false;
static String _bgBook, _bgBase;
static int _bgChapter = -1;
static LayoutParams _bgP;
static void prefetchSettle(const String& book, int chapter);

static int countWords(const String& text) {
    int words = 0;
    bool inWord = false;
    for (int i = 0; i < (int)text.length(); i++) {
        char c = text[i];
        bool isWordChar = isalnum((unsigned char)c) || c == '\'' || (unsigned char)c >= 0x80;  // UTF-8 letters (Cyrillic)
        if (isWordChar && !inWord) {
            words++;
            inWord = true;
        } else if (!isWordChar) {
            inWord = false;
        }
    }
    return words;
}

// Файли в теці й підтеках (самі теки лишаються). Повертає кількість стертих.
static int removeTree(const String& dir) {
    File d = SD.open(dir);
    if (!d || !d.isDirectory()) { if (d) d.close(); return 0; }
    std::vector<String> files, dirs;
    while (File f = d.openNextFile()) {
        String p = dir + "/" + String(f.name()).substring(String(f.name()).lastIndexOf('/') + 1);
        (f.isDirectory() ? dirs : files).push_back(p);
        f.close();
    }
    d.close();
    int n = 0;
    for (const auto& p : files) { if (SD.remove(p)) n++; wd_beat("cache:clear"); }
    for (const auto& p : dirs) n += removeTree(p);
    return n;
}

int BookReader::clearAllCaches() {
    prefetchSettle(String(), -1);              // фонове розкладання — скасувати й дочекатись, щоб не писало в кеш
    _preLines.clear();
    _prePage = -1;
    _preCache = "";
    int n = removeTree(LINE_CACHE_DIR) + removeTree("/books/.textcache") + removeTree("/books/.thumbs");
    Serial.printf("CACHE: стерто %d файлів кешу\n", n);
    return n;
}

bool BookReader::openBook(const char* filepath) {
    debug_trace_mark("reader:openBook:start", filepath ? filepath : "");
    closeBook();
    debug_trace_mark("reader:openBook:after_close");
    if (!_parser.open(filepath)) {
        debug_trace_mark("reader:openBook:parser_open_failed", filepath ? filepath : "");
        return false;
    }
    debug_trace_mark("reader:openBook:parser_open_ok");

    _filepath = String(filepath);
    _title = _parser.getTitle();
    _author = _parser.getAuthor();

    // Великий документ (однофайловий EPUB) — один раз на частини (кеш /books/.textcache)
    if (_parser.needsSplit()) {
        unsigned long t0 = millis();
        progress("Готую книжку (один раз)", -1);
        wd_beat("open:split");
        bool ok = _parser.prepareSplit();
        Serial.printf("TIMING split: %s, %lums, розділів %d\n", ok ? "ok" : "ПОМИЛКА", millis() - t0, _parser.getChapterCount());
    }

    recalculateLayout();
    debug_trace_mark("reader:openBook:after_layout");
    _pageTurnsSinceSave = 0;
    _sessionStartMs = millis();
    _lastTimeUpdateMs = _sessionStartMs;
    loadProgress();
    debug_trace_mark("reader:openBook:after_loadProgress", String(_currentChapter) + ":" + String(_currentPage));
    loadChapter(_currentChapter);
    skipEmptyChapters(+1);
    debug_trace_mark("reader:openBook:after_loadChapter", String(_currentChapter));
    if (_topQuote.length() && !pageStartsWith(_topQuote)) {   // розкладка змінилась — сторінка за текстом, а не за номером
        int was = _currentPage;
        bool ok = restoreByQuote(_topQuote);
        Serial.printf("OPEN: розкладка інша — сторінка %d → %d (%s)\n", was, _currentPage, ok ? "за текстом" : "текст не знайдено");
    }
    _userMoved = false;
    _syncPending = sync_book_id(_filepath) >= 0;   // позицію з сервера main.cpp бере у фоні (sync_pull_async)

    // Update last-read order (monotonic counter in NVS)
    _prefs.begin("ereader", false);
    _lastReadOrder = _prefs.getUInt("readOrder", 0) + 1;
    _prefs.putUInt("readOrder", _lastReadOrder);
    _prefs.end();

    return true;
}

void BookReader::recalculateLayout() {
    const Settings& s = settings_get();

    // Switch the actual font in the display module
    int level = s.fontSizeLevel;
    if (level < 0) level = 0;
    if (level >= FONT_SIZE_LEVEL_COUNT) level = FONT_SIZE_LEVEL_COUNT - 1;
    display_set_font(level, s.serifFont);

    // Margins follow font size, but leading is user-adjustable.
    uint8_t spacingLevel = s.lineSpacingLevel;
    if (spacingLevel >= LINE_SPACING_LEVEL_COUNT) spacingLevel = 2;
    int marginX = FONT_MARGIN_X_VALUES[level];

    int bodyFontH = display_font_height();
    int lineHeight = (bodyFontH * LINE_SPACING_PCT[spacingLevel] + 99) / 100;
    if (lineHeight < bodyFontH) lineHeight = bodyFontH;
    int lineSpacing = lineHeight - bodyFontH;
    // The footer already reserves its own area, so only a tiny extra buffer is
    // needed above it now that draw-time spacing matches pagination.
    // Розміри — за орієнтацією читання, а не поточного екрана: книжку відкривають із (книжкової) бібліотеки
    bool landscape = s.readerOrientation != 0;
    int screenW = landscape ? PHYS_WIDTH : PORTRAIT_W, screenH = landscape ? PHYS_HEIGHT : PORTRAIT_H;
    // Без рамок (тап унизу посередині): ні заголовка, ні нижнього рядка — лише смужка на значок батареї
    int usableHeight = s.fullscreen ? screenH - FULLSCREEN_STRIP - MARGIN_Y * 2 - 4
                                    : screenH - HEADER_HEIGHT - FOOTER_HEIGHT - MARGIN_Y * 2 - 4;
    int usableWidth  = screenW - marginX * 2;

    _lineSpacing = lineSpacing;
    _linesPerPage = usableHeight / (bodyFontH + lineSpacing);
    if (_linesPerPage < 1) _linesPerPage = 1;
    _maxLineWidth = usableWidth;

    Serial.printf("Layout: fontLevel=%d, serif=%d, fontH=%d, lineSpacing=%d, linesPerPage=%d, maxWidth=%d\n",
                  s.fontSizeLevel, s.serifFont, bodyFontH, lineSpacing, _linesPerPage, _maxLineWidth);
}

void BookReader::closeBook() {
    if (_filepath.length() > 0) syncPush();
    updateReadingTime();
    saveProgress();
    _parser.close();
    _title = "";
    _author = "";
    _filepath = "";
    _currentChapter = 0;
    _currentPage = 0;
    _totalPages = 0;
    _totalLines = 0;
    _lineOffsets.clear();
    _imageLines.clear();
    _pages.clear();
    _currentPageLines.clear();
    _bookmarks.clear();
    _history.clear();
    _lineCachePath = "";
    _totalReadingTimeSec = 0;
    _totalPagesRead = 0;
    _sessionStartMs = 0;
    _lastTimeUpdateMs = 0;
    _pageShownAtMs = 0;
    _recentPageTimesMs.clear();
    _avgPageTimeMs = 0;
    _currentChapterWordCount = 0;
}

// Чи є в тексті хоч щось видиме (літера, знак, маркер картинки), а не лише пробіли й переводи рядків
static bool hasVisibleText(const String& t) {
    const char* p = t.c_str();
    for (size_t i = 0, n = t.length(); i < n; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c > ' ') {
            if (c == 0xC2 && i + 1 < n && (unsigned char)p[i + 1] == 0xA0) { i++; continue; }   // нерозривний пробіл
            return true;
        }
    }
    return false;
}

// Стоїмо на порожньому розділі — перейти до найближчого непорожнього в напрямку dir (+1 вперед, -1 назад)
void BookReader::skipEmptyChapters(int dir) {
    int from = _currentChapter;
    while (_chapterEmpty) {
        int n = _currentChapter + dir;
        if (n < 0 || n >= _parser.getChapterCount()) break;
        _currentPage = 0;
        loadChapter(n);
    }
    if (_currentChapter != from) Serial.printf("READER: порожні розділи %d…%d пропущено\n", from, _currentChapter - dir);
}

void BookReader::loadChapter(int chapter) {
    debug_trace_mark("reader:loadChapter:start", String(chapter));
    if (chapter < 0 || chapter >= _parser.getChapterCount()) {
        debug_trace_mark("reader:loadChapter:invalid", String(chapter));
        return;
    }

    _currentChapter = chapter;
    _lineOffsets.clear();
    _pages.clear();
    _currentPageLines.clear();
    _totalLines = 0;

    Serial.printf("Chapter %d: loading (heap: %d, psram: %d)\n",
                  chapter, (int)ESP.getFreeHeap(), (int)ESP.getFreePsram());
    yield();

    if (!SD.exists(LINE_CACHE_DIR)) SD.mkdir(LINE_CACHE_DIR);
    if (_bgState == 1 && _bgChapter == chapter && _bgBook == _filepath) progress("Готую розділ", -1);
    prefetchSettle(_filepath, chapter);
    String cacheBase = lineCacheBase(chapter);
    _lineCachePath = cacheBase + ".txt";
    unsigned long tLoad0 = millis();
    _layoutRebuilt = false;
    _chapterFailed = false;
    _chapterEmpty = false;
    if (loadLineIndex(cacheBase + ".idx")) {
        _chapterEmpty = _totalLines == 0;
        paginateLines();
        _totalPages = _pages.size();
        if (_totalPages == 0) _totalPages = 1;
        if (_currentPage >= _totalPages) _currentPage = 0;
        Serial.printf("TIMING chapter %d: line cache hit %s, %lums, %d lines, %d pages\n",
                      chapter, cacheBase.c_str(), millis() - tLoad0, _totalLines, _totalPages);
        updatePageLines();
        notePageShown();
        return;
    }

    debug_trace_mark("reader:loadChapter:before_getText", String(chapter));
    progress("Розпаковую розділ", -1);
    epub_set_strip_progress(stripProgress);
    String text = _parser.getChapterText(chapter);
    if (text.length() == 0 && _parser.lastReadFailed() && !_parser.archiveOpen()) {
        // Файл книжки не відкривається навіть після повторів — картка перестала відповідати. Перепідключити
        // (як у бібліотеці, але одразу тут, щоб не треба було виходити з книжки) і прочитати розділ ще раз.
        progress("Перепідключаю картку", -1);
        wd_beat("reader:sd-remount");
        library_sd_unmount();
        bool m = library_init(3);
        Serial.printf("Chapter %d: картка не відповідала — перепідключення %s\n", chapter, m ? "вдалось" : "не вдалось");
        if (m) text = _parser.getChapterText(chapter);
    }
    epub_set_strip_progress(nullptr);
    unsigned long tLoad1 = millis();
    debug_trace_mark("reader:loadChapter:after_getText", String(text.length()));
    Serial.printf("Chapter %d: text %d chars (heap: %d)\n",
                  chapter, (int)text.length(), (int)ESP.getFreeHeap());

    if (!hasVisibleText(text) && !_parser.lastReadFailed()) {
        // Прочитався, а тексту немає (порожня обгортка, лише пробіли) — запам'ятати як порожній, при гортанні пропустити
        Serial.printf("Chapter %d: порожній — пропускатиму\n", chapter);
        text = String();
        _chapterEmpty = true;
    }
    _chapterFailed = text.length() == 0 && !_chapterEmpty;
    if (_chapterFailed) {
        // Не кешуємо: інакше збій (зірване читання з картки) лишається назавжди — розділ розберемо наново
        Serial.printf("Chapter %d: empty text — не кешую, наступного разу спробую знову\n", chapter);
        text = "[Не вдалося завантажити розділ]\n\nГортніть назад і вперед — спробую ще раз.";
    }

    _currentChapterWordCount = countWords(text);

    debug_trace_mark("reader:loadChapter:before_wrap", String(text.length()));
    wrapTextToFile(text);
    if (!_chapterFailed) saveLineIndex(cacheBase + ".idx");
    _layoutRebuilt = true;
    unsigned long tLoad2 = millis();
    debug_trace_mark("reader:loadChapter:after_wrap", String(_totalLines));
    text = String();  // free source text

    Serial.printf("Chapter %d: %d lines on SD (heap: %d)\n",
                  chapter, _totalLines, (int)ESP.getFreeHeap());

    debug_trace_mark("reader:loadChapter:before_paginate");
    paginateLines();
    _totalPages = _pages.size();
    if (_totalPages == 0) _totalPages = 1;
    if (_currentPage >= _totalPages) _currentPage = 0;
    debug_trace_mark("reader:loadChapter:after_paginate", String(_totalPages));
    Serial.printf("TIMING chapter %d: text %lums, wrap %lums, paginate %lums, %d lines, %d pages, heap %d, psram %d\n",
                  chapter, tLoad1 - tLoad0, tLoad2 - tLoad1, millis() - tLoad2, _totalLines, _totalPages,
                  (int)ESP.getFreeHeap(), (int)ESP.getFreePsram());
    updatePageLines();
    debug_trace_mark("reader:loadChapter:after_updatePageLines", String(_currentPage));
    notePageShown();
}

void BookReader::recordPageTurnTime() {
    unsigned long now = millis();
    if (_pageShownAtMs == 0 || now <= _pageShownAtMs) return;

    uint32_t elapsedMs = now - _pageShownAtMs;
    if (elapsedMs < 1000UL) elapsedMs = 1000UL;
    if (elapsedMs > 15UL * 60UL * 1000UL) {
        _pageShownAtMs = now;
        return;
    }

    _recentPageTimesMs.push_back(elapsedMs);
    if (_recentPageTimesMs.size() > 10) {
        _recentPageTimesMs.erase(_recentPageTimesMs.begin());
    }

    uint64_t totalMs = 0;
    for (uint32_t sample : _recentPageTimesMs) totalMs += sample;
    if (!_recentPageTimesMs.empty()) {
        _avgPageTimeMs = (uint32_t)(totalMs / _recentPageTimesMs.size());
    }
    _pageShownAtMs = now;
}

void BookReader::notePageShown() {
    _pageShownAtMs = millis();
}

void BookReader::pushHistoryPoint() {
    if (_title.length() == 0) return;
    ReaderLocation loc;
    loc.chapter = _currentChapter;
    loc.page = _currentPage;
    if (!_history.empty()) {
        const ReaderLocation& last = _history.back();
        if (last.chapter == loc.chapter && last.page == loc.page) return;
    }
    _history.push_back(loc);
    if (_history.size() > 10) {
        _history.erase(_history.begin());
    }
}

void BookReader::updatePageLines() {
    debug_trace_mark("reader:updatePageLines:start", String(_currentPage));
    _currentPageLines.clear();
    if (_currentPage < (int)_pages.size()) {
        const PageRange& pr = _pages[_currentPage];
        Serial.printf("updatePageLines: page %d, lines %d-%d from %s\n",
                      _currentPage, pr.lineStart, pr.lineEnd, _lineCachePath.c_str());

        // Наступна сторінка вже прочитана заздалегідь (prefetchNextPage) — без картки
        if (_prePage == _currentPage && _preCache == _lineCachePath && !_preLines.empty()) {
            _currentPageLines.swap(_preLines);
            _preLines.clear();
            _prePage = -1;
            Serial.printf("updatePageLines: page %d — з пам'яті\n", _currentPage);
            return;
        }
        // Read all lines for this page in a single file open
        File f = SD.open(_lineCachePath, FILE_READ);
        if (f) {
            for (int i = pr.lineStart; i < pr.lineEnd && i < _totalLines; i++) {
                if (i < (int)_lineOffsets.size()) {
                    f.seek(_lineOffsets[i]);
                    String line = f.readStringUntil('\n');
                    _currentPageLines.push_back(line);
                }
            }
            f.close();
            Serial.printf("updatePageLines: read %d lines (heap: %d)\n",
                          (int)_currentPageLines.size(), (int)ESP.getFreeHeap());
            debug_trace_mark("reader:updatePageLines:read_ok", String(_currentPageLines.size()));
        } else {
            Serial.printf("updatePageLines: FAILED to open %s\n", _lineCachePath.c_str());
            debug_trace_mark("reader:updatePageLines:file_open_failed", _lineCachePath);
        }
    }

    if (_currentPageLines.empty()) {
        debug_trace_mark("reader:updatePageLines:empty_result", String(_currentPage));
        if (_chapterFailed) {           // і рядки з повідомленням не записались (картка не пише)
            _currentPageLines.push_back("[Не вдалося прочитати розділ з картки]");
            _currentPageLines.push_back("");
            _currentPageLines.push_back("Гортніть назад і вперед — спробую ще раз.");
        } else {
            _currentPageLines.push_back("[У цьому розділі немає тексту]");
        }
    }
}

String BookReader::readLineFromCache(int lineIndex) {
    if (lineIndex < 0 || lineIndex >= _totalLines) return "";
    if (lineIndex >= (int)_lineOffsets.size()) return "";

    File f = SD.open(_lineCachePath, FILE_READ);
    if (!f) {
        Serial.printf("readLineFromCache: cannot open %s\n", _lineCachePath.c_str());
        return "[Помилка читання SD]";
    }

    f.seek(_lineOffsets[lineIndex]);
    String line = f.readStringUntil('\n');
    f.close();
    return line;
}

// ─── Per-book line cache ──────────────────────────────────────────
// <LINE_CACHE_DIR>/<book>_<layout>_c<chapter>.txt — wrapped lines,
// .idx — line offsets, image lines and word count. A hit skips EPUB
// extraction and wrapping (a 1 MB chapter: ~12 s → well under 1 s).

static const uint32_t LINE_INDEX_MAGIC = 0x3349434C;   // "LCI3": текст без <head> (у LCI2 рядком ішов <title>); LCI2 + CRC32 файлу рядків

// CRC32 файлу на картці (кеш рядків розділу: ~30–150 КБ, ~20–100 мс)
static bool fileCrc(const String& path, uint32_t& crc, uint32_t& size) {
    File f = SD.open(path, FILE_READ);
    if (!f) return false;
    uint8_t buf[2048];                 // не static: кличуть і основний цикл, і фонове завдання prefetch
    crc = 0; size = 0;
    while (int n = f.read(buf, sizeof buf)) { crc = esp_rom_crc32_le(crc, buf, n); size += n; }
    bool ok = size == (uint32_t)f.size();
    f.close();
    return ok;
}
static const uint32_t LINE_CACHE_VERSION = 5;          // bump when wrapping changes (3: розділи — частини великих документів; 4: PNG-картинки замість «[Зображення]»; 5: переноси)

String BookReader::lineCacheBase(int chapter) {
    const Settings& s = settings_get();
    File bf = SD.open(_filepath, FILE_READ);
    uint32_t bookSize = bf ? (uint32_t)bf.size() : 0;
    if (bf) bf.close();
    uint32_t book = esp_rom_crc32_le(0, (const uint8_t*)_filepath.c_str(), _filepath.length());
    book = esp_rom_crc32_le(book, (const uint8_t*)&bookSize, sizeof bookSize);
    int32_t layout[] = { (int32_t)LINE_CACHE_VERSION, s.fontSizeLevel, (int32_t)s.serifFont, _maxLineWidth,
                         _lineSpacing, _linesPerPage, display_font_height() };
    uint32_t lay = esp_rom_crc32_le(0, (const uint8_t*)layout, sizeof layout);
    char name[64];
    snprintf(name, sizeof name, "%s/%08x_%08x_c%d", LINE_CACHE_DIR, (unsigned)book, (unsigned)lay, chapter);
    return String(name);
}

static bool writeIndex(const String& idxPath, const String& txtPath, const std::vector<uint32_t>& offsets,
                       const std::map<int, int>& imageLines, int totalLines, int words) {
    uint32_t txtCrc = 0, txtSize = 0;
    if (!fileCrc(txtPath, txtCrc, txtSize) || !txtSize) return false;
    File f = SD.open(idxPath, FILE_WRITE);
    if (!f) return false;
    uint32_t hdr[] = { LINE_INDEX_MAGIC, (uint32_t)totalLines, (uint32_t)words, txtSize,
                       (uint32_t)offsets.size(), (uint32_t)imageLines.size(), txtCrc };
    bool ok = f.write((const uint8_t*)hdr, sizeof hdr) == sizeof hdr;
    if (ok && !offsets.empty()) {
        size_t n = offsets.size() * sizeof(uint32_t);
        ok = f.write((const uint8_t*)offsets.data(), n) == n;
    }
    for (const auto& kv : imageLines) {
        if (!ok) break;
        int32_t pair[] = { kv.first, kv.second };
        ok = f.write((const uint8_t*)pair, sizeof pair) == sizeof pair;
    }
    f.close();
    if (!ok) SD.remove(idxPath);
    return ok;
}

bool BookReader::saveLineIndex(const String& idxPath) {
    return writeIndex(idxPath, _lineCachePath, _lineOffsets, _imageLines, _totalLines, _currentChapterWordCount);
}

bool BookReader::loadLineIndex(const String& idxPath) {
    if (!SD.exists(idxPath) || !SD.exists(_lineCachePath)) return false;
    File f = SD.open(idxPath, FILE_READ);
    if (!f) return false;
    uint32_t hdr[7];
    bool ok = f.read((uint8_t*)hdr, sizeof hdr) == sizeof hdr && hdr[0] == LINE_INDEX_MAGIC &&
              hdr[4] == hdr[1];
    if (ok) {                                    // рядки на картці — ті самі, що записали (розмір і CRC32)
        uint32_t crc = 0, size = 0;
        ok = fileCrc(_lineCachePath, crc, size) && size == hdr[3] && crc == hdr[6];
        if (!ok) Serial.printf("CACHE: %s не збігся (розмір %u/%u, crc %08x/%08x) — розкладаю наново\n",
                               _lineCachePath.c_str(), (unsigned)size, (unsigned)hdr[3], (unsigned)crc, (unsigned)hdr[6]);
    }
    if (ok) {
        _lineOffsets.resize(hdr[4]);
        size_t n = hdr[4] * sizeof(uint32_t);
        ok = (size_t)f.read((uint8_t*)_lineOffsets.data(), n) == n;
    }
    _imageLines.clear();
    for (uint32_t i = 0; ok && i < hdr[5]; i++) {
        int32_t pair[2];
        ok = f.read((uint8_t*)pair, sizeof pair) == sizeof pair;
        if (ok) _imageLines[pair[0]] = pair[1];
    }
    f.close();
    if (!ok) { _lineOffsets.clear(); _imageLines.clear(); return false; }
    _totalLines = (int)hdr[1];
    _currentChapterWordCount = (int)hdr[2];
    return true;
}

void BookReader::paginateLines() {
    _pages.clear();
    if (_totalLines <= 0) {
        _totalPages = 1;
        return;
    }

    // Image marker lines occupy several lines and are followed by continuation
    // markers; everything else is one line. _imageLines comes from wrapTextToFile.
    int pageStart = 0;
    int usedLines = 0;
    int lineIndex = 0;
    while (lineIndex < _totalLines) {
        auto img = _imageLines.find(lineIndex);
        bool isImage = img != _imageLines.end();
        int consumes = isImage ? max(1, img->second) : 1;

        if (usedLines > 0 && usedLines + consumes > _linesPerPage) {
            PageRange pr;
            pr.lineStart = pageStart;
            pr.lineEnd = lineIndex;
            _pages.push_back(pr);
            pageStart = lineIndex;
            usedLines = 0;
            continue;
        }

        usedLines += consumes;
        lineIndex += isImage ? consumes : 1;
    }

    if (pageStart < _totalLines) {
        PageRange pr;
        pr.lineStart = pageStart;
        pr.lineEnd = _totalLines;
        _pages.push_back(pr);
    }
    _totalPages = _pages.size();
    if (_totalPages == 0) _totalPages = 1;
    Serial.printf("Paginated: %d pages from %d lines (%d lines/page, %d images)\n",
                  _totalPages, _totalLines, _linesPerPage, (int)_imageLines.size());
}

// Write a single line to the cache file, tracking its offset
static void writeLine(File& f, std::vector<uint32_t>& offsets, const String& line) {
    offsets.push_back((uint32_t)f.position());
    f.print(line);
    f.print('\n');
}

LayoutParams BookReader::layoutParams(bool showProgress) {
    const Settings& st = settings_get();
    int level = constrain((int)st.fontSizeLevel, 0, FONT_SIZE_LEVEL_COUNT - 1);
    LayoutParams P;
    P.font = display_font_for(level, st.serifFont);
    P.fontH = display_font_height_in(P.font);
    P.maxWidth = _maxLineWidth;
    P.linesPerPage = _linesPerPage;
    P.lineSpacing = _lineSpacing;
    P.filepath = _filepath;
    P.quiet = !showProgress;
    return P;
}

// Розбити текст розділу на рядки у файл кешу. Лише явні параметри (шрифт, ширина…) — працює і з фонової
// задачі (prefetch), не чіпаючи поточний шрифт екрана й поля BookReader. false — скасовано.
// ─── Прості переноси за складами (як у читалці PicoCalc, app/reader.py) ─────────────────────────
// Розрив word[:p] | word[p:]: по обидва боки щонайменше дві літери й голосна; ніколи перед ь/ъ чи апострофом,
// перед й — лише коли за нею голосна (ра-йон, зна-йо-мий; але мій-ний, а не мі-йний);
// голосна | приголосна+голосна, приголосна | приголосна, голосна | голосна, або після дефіса в самому слові.
static bool hyIsVowel(uint32_t c) {
    switch (c) {
        case 0x430: case 0x435: case 0x454: case 0x438: case 0x456: case 0x457: case 0x43E: case 0x443:
        case 0x44E: case 0x44F: case 0x44B: case 0x44D: case 0x451:                       // а е є и і ї о у ю я ы э ё
        case 0x410: case 0x415: case 0x404: case 0x418: case 0x406: case 0x407: case 0x41E: case 0x423:
        case 0x42E: case 0x42F: case 0x42B: case 0x42D: case 0x401:
        case 'a': case 'e': case 'i': case 'o': case 'u': case 'y':
        case 'A': case 'E': case 'I': case 'O': case 'U': case 'Y':
            return true;
    }
    return false;
}
static bool hyIsApos(uint32_t c) { return c == '\'' || c == 0x2019 || c == 0x2BC; }
static bool hyIsAlpha(uint32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7) ||
           (c >= 0x400 && c <= 0x4FF);
}
static bool hyNoLineStart(uint32_t c) {
    return c == 0x44C || c == 0x44A || c == 0x439 || c == 0x42C || c == 0x42A || c == 0x419 || hyIsApos(c);
}

// Найдовший склад-префікс слова, що разом із «-» влазить у avail px: cut — скільки байтів забрати, shown — що надрукувати
static bool hyphenate(const String& word, const void* font, int avail, int& cut, String& shown) {
    if (avail <= 0) return false;
    uint32_t cp[64];
    uint16_t off[65];
    int n = 0;
    const uint8_t* p = (const uint8_t*)word.c_str();
    int len = word.length(), i = 0;
    while (i < len && n < 64) {
        uint32_t c; int l;
        if (p[i] < 0x80) { c = p[i]; l = 1; }
        else if ((p[i] & 0xE0) == 0xC0) { c = p[i] & 0x1F; l = 2; }
        else if ((p[i] & 0xF0) == 0xE0) { c = p[i] & 0x0F; l = 3; }
        else { c = p[i] & 0x07; l = 4; }
        if (i + l > len) break;
        for (int k = 1; k < l; k++) c = (c << 6) | (p[i + k] & 0x3F);
        off[n] = i;
        cp[n++] = c;
        i += l;
    }
    if (i < len || n < 4) return false;                  // задовге (понад 64 знаки) чи закоротке — не переносити
    off[n] = len;
    int alphaBefore[65];                                 // скільки літер у cp[0..p)
    alphaBefore[0] = 0;
    for (int k = 0; k < n; k++) alphaBefore[k + 1] = alphaBefore[k] + (hyIsAlpha(cp[k]) ? 1 : 0);
    int vowelBefore[65];
    vowelBefore[0] = 0;
    for (int k = 0; k < n; k++) vowelBefore[k + 1] = vowelBefore[k] + (hyIsVowel(cp[k]) ? 1 : 0);
    auto letter = [&](int k) { return hyIsAlpha(cp[k]) || hyIsApos(cp[k]); };
    for (int q = n - 1; q >= 1; q--) {                   // праворуч наліво: найдовший префікс, що влазить
        uint32_t a = cp[q - 1], b = cp[q];
        int leftA = alphaBefore[q], rightA = alphaBefore[n] - alphaBefore[q];
        bool ok = false;
        if (a == '-') {
            ok = leftA >= 2 && rightA >= 2;
        } else if (letter(q - 1) && letter(q) && !hyIsApos(a) && leftA >= 2 && rightA >= 2 &&
                   (!hyNoLineStart(b) || ((b == 0x439 || b == 0x419) && q + 1 < n && hyIsVowel(cp[q + 1]))) &&
                   vowelBefore[q] > 0 && vowelBefore[n] - vowelBefore[q] > 0) {
            bool va = hyIsVowel(a), vb = hyIsVowel(b), vc = q + 1 < n && hyIsVowel(cp[q + 1]);
            ok = (va && !vb && vc) || (!va && !vb) || (va && vb);
        }
        if (!ok) continue;
        String s = word.substring(0, off[q]);
        if (a != '-') s += '-';
        if (display_text_width_in(font, s.c_str()) <= avail) {
            cut = off[q];
            shown = s;
            return true;
        }
    }
    return false;
}

static bool wrapToFileImpl(EpubParser& parser, const String& text, const String& txtPath, const LayoutParams& P,
                           LayoutResult& R);

// Розкладка — тисячі короткоживучих рядків (слова, рядки): у внутрішній пам'яті вона на ~40 % швидша, ніж
// у PSRAM (530 рядків: 1,16 с проти 2,0 с). Тож на її час дрібні malloc — знову внутрішні (поріг 4096),
// а потім — назад у PSRAM (поріг 16, main.cpp). Лічильник: розкладка буває водночас і у фоні.
static portMUX_TYPE _wrapMux = portMUX_INITIALIZER_UNLOCKED;
static int _wrapDepth = 0;

static bool wrapToFile(EpubParser& parser, const String& text, const String& txtPath, const LayoutParams& P,
                       LayoutResult& R) {
    portENTER_CRITICAL(&_wrapMux);
    if (_wrapDepth++ == 0) heap_caps_malloc_extmem_enable(4096);
    portEXIT_CRITICAL(&_wrapMux);
    bool ok = wrapToFileImpl(parser, text, txtPath, P, R);
    portENTER_CRITICAL(&_wrapMux);
    if (--_wrapDepth == 0) heap_caps_malloc_extmem_enable(16);
    portEXIT_CRITICAL(&_wrapMux);
    return ok;
}

static bool wrapToFileImpl(EpubParser& parser, const String& text, const String& txtPath, const LayoutParams& P,
                           LayoutResult& R) {
    // Ensure cache directory exists
    if (!SD.exists(LINE_CACHE_DIR)) SD.mkdir(LINE_CACHE_DIR);

    R.offsets.clear();
    R.imageLines.clear();
    R.totalLines = 0;

    File f = SD.open(txtPath, FILE_WRITE);
    if (!f) {
        Serial.println("ERROR: cannot open line cache for writing");
        return false;
    }

    String workingText = text;
    if ((int)workingText.length() > MAX_WRAP_TEXT_CHARS) {
        workingText = workingText.substring(0, MAX_WRAP_TEXT_CHARS);
        workingText += "\n\n[Далі розділ обрізано]";
    }

    int textLen = workingText.length();
    if (textLen == 0) { f.close(); return true; }

    int start = 0;
    unsigned long lastYieldMs = millis();
    while (start < textLen) {
        unsigned long nowMs = millis();
        if (nowMs - lastYieldMs >= 50) {
            yield();
            lastYieldMs = nowMs;
            if (!P.quiet) progress("Розбиваю на рядки", (int)((int64_t)start * 100 / textLen));
        }

        if (P.cancel && *P.cancel) { f.close(); SD.remove(txtPath); return false; }   // фон: людина пішла далі
        int nl = workingText.indexOf('\n', start);
        if (nl < 0) nl = textLen;

        String paragraph = workingText.substring(start, nl);
        paragraph.trim();

        if (paragraph.length() == 0) {
            writeLine(f, R.offsets, "");
            R.totalLines++;
            start = nl + 1;
            continue;
        }

        // Handle image markers
        if (paragraph[0] == IMG_MARKER_BYTE) {
            String imgPath;
            if (inline_image_parse_raw(paragraph, imgPath)) {
                bool probed = false;
                if ((int)ESP.getFreeHeap() > 20000) {     // декодери й буфери картинок — у PSRAM
                    int lineH = P.fontH + P.lineSpacing;
                    int maxImgH = P.linesPerPage * lineH;
                    InlineImageInfo info;
                    if (inline_image_probe(parser, P.filepath, imgPath, P.maxWidth, maxImgH, info)) {
                        info.linesConsumed = max(1, (info.displayH + lineH - 1) / lineH);
                        R.imageLines[R.totalLines] = info.linesConsumed;
                        writeLine(f, R.offsets, inline_image_build_marker(
                            info.assetPath, info.displayW, info.displayH, info.linesConsumed));
                        R.totalLines++;
                        for (int j = 1; j < info.linesConsumed; j++) {
                            writeLine(f, R.offsets, IMG_CONT_MARKER);
                            R.totalLines++;
                        }
                        probed = true;
                    }
                }
                if (!probed) {
                    Serial.printf("IMG: «%s» лишається заглушкою (вільно %u)\n", imgPath.c_str(), (unsigned)ESP.getFreeHeap());
                    writeLine(f, R.offsets, "[Зображення]");
                    R.totalLines++;
                }
                start = nl + 1;
                continue;
            }
        }

        // Word-wrap the paragraph: слово, що не влазить, — переносом за складами (як у читалці PicoCalc)
        String currentLine = "   ";                  // відступ першого рядка абзацу
        int spaceWidth = display_text_width_in(P.font, " ");
        int currentWidth = spaceWidth * 3;
        bool lineHasWords = false;
        auto flushLine = [&]() {
            writeLine(f, R.offsets, currentLine);
            R.totalLines++;
            currentLine = "";
            currentWidth = 0;
            lineHasWords = false;
        };

        int wStart = 0;
        int paraLen = paragraph.length();
        while (wStart < paraLen) {
            while (wStart < paraLen && paragraph[wStart] == ' ') wStart++;
            if (wStart >= paraLen) break;

            int wEnd = wStart;
            while (wEnd < paraLen && paragraph[wEnd] != ' ') wEnd++;

            String rest = paragraph.substring(wStart, wEnd);
            while (rest.length()) {
                int sep = lineHasWords ? spaceWidth : 0;
                int rw = display_text_width_in(P.font, rest.c_str());
                if (currentWidth + sep + rw <= P.maxWidth) {
                    if (lineHasWords) currentLine += ' ';
                    currentLine += rest;
                    currentWidth += sep + rw;
                    lineHasWords = true;
                    break;
                }
                int cut = 0;
                String shown;
                if (hyphenate(rest, P.font, P.maxWidth - currentWidth - sep, cut, shown)) {
                    if (lineHasWords) currentLine += ' ';
                    currentLine += shown;
                    flushLine();
                    rest = rest.substring(cut);
                    continue;
                }
                if (lineHasWords) { flushLine(); continue; }   // усе слово — на наступний рядок
                // і на порожньому рядку жоден склад не влазить: різати де завгодно, не всередині літери UTF-8
                int ci = 0;
                int pw = currentWidth;
                while (ci < (int)rest.length()) {
                    int cl = 1;
                    while (ci + cl < (int)rest.length() && ((uint8_t)rest[ci + cl] & 0xC0) == 0x80) cl++;
                    int cw = display_text_width_in(P.font, rest.substring(ci, ci + cl).c_str());
                    if (pw + cw > P.maxWidth && ci > 0) break;
                    pw += cw;
                    ci += cl;
                }
                currentLine += rest.substring(0, ci);
                flushLine();
                rest = rest.substring(ci);
            }
            wStart = wEnd;
        }

        if (lineHasWords) flushLine();

        start = nl + 1;
    }

    f.close();
    return true;
}

void BookReader::wrapTextToFile(const String& text) {
    LayoutParams P = layoutParams(true);
    LayoutResult R;
    wrapToFile(_parser, text, _lineCachePath, P, R);
    _lineOffsets.swap(R.offsets);
    _imageLines.swap(R.imageLines);
    _totalLines = R.totalLines;
}



// ─── Наступний розділ у фоні ──────────────────────────────────────────

static void prefetchTask(void*) {
    unsigned long t0 = millis();
    bool ok = false;
    int lines = 0, images = 0;
    {
        EpubParser parser;
        if (!_bgCancel && parser.open(_bgBook.c_str()) && !parser.needsSplit()) {   // великі — вже поділені main
            String text = parser.getChapterText(_bgChapter);
            if (text.length() == 0) {                  // не кешувати збій: основний цикл розбере розділ сам
                Serial.printf("PREFETCH: розділ %d — порожній текст, не кешую\n", _bgChapter);
            } else {
                int words = countWords(text);
                LayoutResult R;
                inline_image_set_cancel(&_bgCancel);
                ok = !_bgCancel && wrapToFile(parser, text, _bgBase + ".txt", _bgP, R) && !_bgCancel;
                inline_image_set_cancel(nullptr);
                text = String();
                if (ok) ok = writeIndex(_bgBase + ".idx", _bgBase + ".txt", R.offsets, R.imageLines, R.totalLines, words);
                lines = R.totalLines;
                images = (int)R.imageLines.size();
                if (!ok) { SD.remove(_bgBase + ".txt"); SD.remove(_bgBase + ".idx"); }
            }
        }
        parser.close();
    }
    Serial.printf("PREFETCH: розділ %d — %s за %lu мс (%d рядків, %d картинок)\n", _bgChapter,
                  ok ? "готовий" : (_bgCancel ? "скасовано" : "не вдалося"), millis() - t0, lines, images);
    _bgState = 2;
    vTaskDelete(nullptr);
}

void BookReader::prefetchNextPage() {
    int p = _currentPage + 1;
    if (p >= (int)_pages.size() || (_prePage == p && _preCache == _lineCachePath)) return;
    unsigned long t0 = millis();
    std::vector<String> lines;
    File f = SD.open(_lineCachePath, FILE_READ);
    if (!f) return;
    const PageRange& pr = _pages[p];
    for (int i = pr.lineStart; i < pr.lineEnd && i < _totalLines && i < (int)_lineOffsets.size(); i++) {
        f.seek(_lineOffsets[i]);
        lines.push_back(f.readStringUntil('\n'));
    }
    f.close();
    int imgs = 0;
    for (const String& l : lines) {
        String path;
        int w = 0, h = 0, n = 0;
        if (inline_image_is_marker(l) && inline_image_parse_enriched(l, path, w, h, n) && inline_image_prefetch(path, w, h)) imgs++;
    }
    _preLines.swap(lines);
    _prePage = p;
    _preCache = _lineCachePath;
    Serial.printf("PREFETCH: сторінка %d — %d рядків, %d картинок, %lu мс\n", p + 1, (int)_preLines.size(), imgs, millis() - t0);
}

void BookReader::prefetchTick() {
    prefetchNextPage();
    if (_bgState == 2) _bgState = 0;
    if (_bgState != 0 || _filepath.length() == 0) return;
    int next = _currentChapter + 1;
    if (next >= _parser.getChapterCount()) return;
    if (_prefetchBook == _filepath && _prefetchBookChapter == next) return;   // уже готовий чи пробували
    _prefetchBook = _filepath;
    _prefetchBookChapter = next;
    String base = lineCacheBase(next);
    if (SD.exists(base + ".idx")) return;
    _bgBook = _filepath;
    _bgBase = base;
    _bgChapter = next;
    _bgP = layoutParams(false);
    _bgP.cancel = &_bgCancel;
    _bgCancel = false;
    _bgState = 1;
    if (xTaskCreatePinnedToCore(prefetchTask, "prefetch", 16384, nullptr, tskIDLE_PRIORITY, nullptr, 0) != pdPASS) _bgState = 0;
    else Serial.printf("PREFETCH: готую розділ %d у фоні\n", next);
}

void BookReader::prefetchCancel() {
    if (_bgState != 1) return;
    _bgCancel = true;
    while (_bgState == 1) { wd_beat("prefetch:cancel"); delay(10); }
}

// loadChapter: розділ, який саме готує фон, — дочекатися (далі з кешу); інший — фон скасувати
static void prefetchSettle(const String& book, int chapter) {
    if (_bgState != 1) return;
    bool same = _bgBook == book && _bgChapter == chapter;
    if (!same) _bgCancel = true;
    unsigned long t0 = millis();
    while (_bgState == 1) { wd_beat(same ? "prefetch:wait" : "prefetch:cancel"); delay(10); }
    Serial.printf("PREFETCH: %s розділу %d — %lu мс\n", same ? "дочекався" : "скасував", _bgChapter, millis() - t0);
}

bool BookReader::nextPage() {
    _userMoved = true;   // позицію змінила людина — при закритті/сні її варто віддати серверу
    recordPageTurnTime();
    bool chapterChange = false;
    if (_currentPage + 1 < _totalPages) {
        _currentPage++;
    } else if (_currentChapter + 1 < _parser.getChapterCount()) {
        _currentPage = 0;
        chapterChange = true;
        Serial.printf("nextPage: advancing to chapter %d (heap free: %d, PSRAM free: %d)\n",
                      _currentChapter + 1, (int)ESP.getFreeHeap(), (int)ESP.getFreePsram());
        loadChapter(_currentChapter + 1);
        skipEmptyChapters(+1);
    } else {
        return false;
    }

    _totalPagesRead++;
    _chapterChanged = chapterChange;
    updatePageLines();
    notePageShown();
    if (++_pageTurnsSinceSave >= SAVE_EVERY_N_TURNS) {
        updateReadingTime();
        saveProgress();
        _pageTurnsSinceSave = 0;
    }
    return true;
}

bool BookReader::prevPage() {
    _userMoved = true;   // позицію змінила людина — при закритті/сні її варто віддати серверу
    recordPageTurnTime();
    bool chapterChange = false;
    if (_currentPage > 0) {
        _currentPage--;
    } else if (_currentChapter > 0) {
        chapterChange = true;
        Serial.printf("prevPage: going back to chapter %d (heap free: %d, PSRAM free: %d)\n",
                      _currentChapter - 1, (int)ESP.getFreeHeap(), (int)ESP.getFreePsram());
        loadChapter(_currentChapter - 1);
        skipEmptyChapters(-1);
        _currentPage = _totalPages - 1;
    } else {
        return false;
    }

    _totalPagesRead++;
    _chapterChanged = chapterChange;
    updatePageLines();
    notePageShown();
    if (++_pageTurnsSinceSave >= SAVE_EVERY_N_TURNS) {
        updateReadingTime();
        saveProgress();
        _pageTurnsSinceSave = 0;
    }
    return true;
}

void BookReader::updateReadingTime() {
    unsigned long now = millis();
    if (_lastTimeUpdateMs > 0 && now > _lastTimeUpdateMs) {
        unsigned long elapsedMs = now - _lastTimeUpdateMs;
        // Cap at 5 minutes per interval to avoid counting idle/sleep time
        if (elapsedMs > 300000UL) elapsedMs = 300000UL;
        _totalReadingTimeSec += elapsedMs / 1000;
    }
    _lastTimeUpdateMs = now;
}

void BookReader::jumpToChapter(int chapter, bool rememberHistory) {
    _userMoved = true;   // позицію змінила людина — при закритті/сні її варто віддати серверу
    if (chapter < 0 || chapter >= _parser.getChapterCount()) return;
    if (rememberHistory) pushHistoryPoint();
    recordPageTurnTime();
    _currentPage = 0;
    _currentPageLines.clear();
    loadChapter(chapter);
    skipEmptyChapters(+1);
}

void BookReader::restorePage(int page) {
    if (page < 0) page = 0;
    if (page >= _totalPages) page = _totalPages - 1;
    _currentPage = page;
    updatePageLines();
    notePageShown();
}

void BookReader::restoreLocation(int chapter, int page) {
    recordPageTurnTime();
    if (chapter < 0) chapter = 0;
    if (chapter >= _parser.getChapterCount()) chapter = _parser.getChapterCount() - 1;
    _currentPage = 0;
    loadChapter(chapter);
    if (_chapterEmpty) skipEmptyChapters(+1);
    else restorePage(page);
}

bool BookReader::jumpToBookProgressPercent(int percent, bool rememberHistory) {
    _userMoved = true;   // позицію змінила людина — при закритті/сні її варто віддати серверу
    if (_parser.getChapterCount() <= 0) return false;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    if (rememberHistory) pushHistoryPoint();

    int chapterCount = _parser.getChapterCount();
    int targetChapter = (percent >= 100) ? (chapterCount - 1) : ((percent * chapterCount) / 100);
    if (targetChapter >= chapterCount) targetChapter = chapterCount - 1;
    int withinPct = (percent >= 100) ? 100 : ((percent * chapterCount) % 100);

    restoreLocation(targetChapter, 0);
    int targetPage = (_totalPages > 1) ? ((withinPct * (_totalPages - 1)) / 100) : 0;
    restorePage(targetPage);
    return true;
}

bool BookReader::jumpToApproxBookPage(int page, bool rememberHistory) {
    _userMoved = true;   // позицію змінила людина — при закритті/сні її варто віддати серверу
    int totalApproxPages = getApproxBookPageCount();
    if (totalApproxPages <= 0) return false;
    if (page < 1) page = 1;
    if (page > totalApproxPages) page = totalApproxPages;
    int percent = (page - 1) * 100 / max(1, totalApproxPages - 1);
    return jumpToBookProgressPercent(percent, rememberHistory);
}

const std::vector<String>& BookReader::getPageLines() const {
    return _currentPageLines;
}

String BookReader::getChapterTitle(int index) {
    return _parser.getChapterTitle(index);
}

String BookReader::getTocLabel(int index) {
    return _parser.getTocLabel(index);
}

int BookReader::getTocChapterIndex(int index) {
    return _parser.getTocChapterIndex(index);
}

// ─── Bookmarks ──────────────────────────────────────────────────────

void BookReader::addBookmark() {
    // Don't add duplicate
    for (const auto& bm : _bookmarks) {
        if (bm.chapter == _currentChapter && bm.page == _currentPage) return;
    }
    Bookmark bm;
    bm.chapter = _currentChapter;
    bm.page = _currentPage;
    String chapterTitle = _parser.getChapterTitle(_currentChapter);
    chapterTitle.trim();
    if (chapterTitle.length() > 24) {
        chapterTitle = chapterTitle.substring(0, 21) + "...";
    }
    bm.label = String("Розд. ") + String(_currentChapter + 1) + ", стор. " + String(_currentPage + 1);
    if (chapterTitle.length() > 0) {
        bm.label += " - ";
        bm.label += chapterTitle;
    }
    _bookmarks.push_back(bm);
    saveProgress();
    Serial.printf("Bookmark added: %s\n", bm.label.c_str());
}

void BookReader::removeBookmark(int idx) {
    if (idx >= 0 && idx < (int)_bookmarks.size()) {
        _bookmarks.erase(_bookmarks.begin() + idx);
        saveProgress();
    }
}

bool BookReader::jumpToBookmark(int idx) {
    _userMoved = true;   // позицію змінила людина — при закритті/сні її варто віддати серверу
    if (idx < 0 || idx >= (int)_bookmarks.size()) return false;
    const Bookmark& bm = _bookmarks[idx];
    pushHistoryPoint();
    restoreLocation(bm.chapter, bm.page);
    return true;
}

bool BookReader::isCurrentPageBookmarked() const {
    for (const auto& bm : _bookmarks) {
        if (bm.chapter == _currentChapter && bm.page == _currentPage) return true;
    }
    return false;
}

bool BookReader::goBackInHistory() {
    _userMoved = true;   // позицію змінила людина — при закритті/сні її варто віддати серверу
    if (_history.empty()) return false;
    ReaderLocation loc = _history.back();
    _history.pop_back();
    restoreLocation(loc.chapter, loc.page);
    return true;
}

uint32_t BookReader::getEstimatedChapterRemainingMs() const {
    if (_avgPageTimeMs == 0) return 0;
    int remainingPages = _totalPages - _currentPage - 1;
    if (remainingPages < 0) remainingPages = 0;
    return remainingPages * _avgPageTimeMs;
}

uint32_t BookReader::getEstimatedBookRemainingMs() const {
    if (_avgPageTimeMs == 0) return 0;
    int remainingCurrent = _totalPages - _currentPage - 1;
    if (remainingCurrent < 0) remainingCurrent = 0;
    int remainingChapters = _parser.getChapterCount() - _currentChapter - 1;
    if (remainingChapters < 0) remainingChapters = 0;
    int approxPagesPerChapter = max(1, _totalPages);
    uint32_t remainingPages = remainingCurrent + remainingChapters * approxPagesPerChapter;
    return remainingPages * _avgPageTimeMs;
}

int BookReader::getApproxBookPercent() const {
    int total = getApproxBookPageCount();
    if (total <= 1) return 0;
    return (getApproxBookPage() * 100) / (total - 1);
}

int BookReader::getApproxBookPage() const {
    return _currentChapter * max(1, _totalPages) + _currentPage + 1;
}

int BookReader::getApproxBookPageCount() const {
    int chapters = _parser.getChapterCount();
    if (chapters <= 0) return max(1, _totalPages);
    return max(1, chapters * max(1, _totalPages));
}

// ─── Progress save/load ────────────────────────────────────────────

static String progressPath(const String& filepath) {
    String name = filepath;
    int lastSlash = name.lastIndexOf('/');
    if (lastSlash >= 0) name = name.substring(lastSlash + 1);
    return String(PROGRESS_DIR) + "/" + name + ".json";
}

static String progressTmpPath(const String& filepath) {
    String name = filepath;
    int lastSlash = name.lastIndexOf('/');
    if (lastSlash >= 0) name = name.substring(lastSlash + 1);
    return String(PROGRESS_DIR) + "/." + name + ".tmp";
}

void BookReader::saveProgress() {
    if (_filepath.length() == 0) return;

    String path = progressPath(_filepath);
    String tmpPath = progressTmpPath(_filepath);

    int chapterCount = _parser.getChapterCount();
    // Allocate enough for base fields + bookmarks + chapter title cache
    // (up to 200 chapters × ~64 bytes each + 1024 base)
    size_t docSize = 2048;
    DynamicJsonDocument doc(docSize);
    doc["chapter"] = _currentChapter;
    doc["page"] = _currentPage;
    doc["total_chapters"] = chapterCount;
    doc["last_read"] = _lastReadOrder;

    // Reading statistics
    doc["reading_time_sec"] = _totalReadingTimeSec;
    doc["pages_read"] = _totalPagesRead;
    if (_syncT > 0) {
        doc["sync_t"] = _syncT;
        doc["sync_q"] = _syncQuote;
    }
    {
        String tq = pageQuote();
        if (tq.length() == 0) tq = _topQuote;      // сторінка ще не на екрані — лишити збережене
        if (tq.length()) doc["top_q"] = tq;
    }

    // Cache invalidation: record EPUB file size so stale cache is discarded
    // if the file is replaced.
    doc["cache_version"] = 1;
    File ef = SD.open(_filepath.c_str(), FILE_READ);
    if (ef) {
        doc["epub_size"] = (uint32_t)ef.size();
        ef.close();
    }

    // Chapter title cache persistence removed to save heap — titles are
    // loaded lazily from ZIP when the TOC screen is opened.

    // Save bookmarks
    if (!_bookmarks.empty()) {
        JsonArray bArr = doc.createNestedArray("bookmarks");
        for (const auto& bm : _bookmarks) {
            JsonObject obj = bArr.createNestedObject();
            obj["chapter"] = bm.chapter;
            obj["page"] = bm.page;
            obj["label"] = bm.label;
        }
    }

    String json;
    serializeJson(doc, json);
    if (storage_write_text_atomic(path, tmpPath, json)) {
        Serial.printf("Progress saved atomically: ch%d pg%d -> %s\n",
                      _currentChapter, _currentPage, path.c_str());
    } else {
        Serial.printf("Progress save failed: %s\n", path.c_str());
    }
}

void BookReader::loadProgress() {
    if (_filepath.length() == 0) return;

    String path = progressPath(_filepath);
    File f = SD.open(path, FILE_READ);
    if (!f) {
        _currentChapter = 0;
        _currentPage = 0;
        return;
    }

    int chapterCount = _parser.getChapterCount();
    size_t docSize = 2048;
    DynamicJsonDocument doc(docSize);
    DeserializationError err = deserializeJson(doc, f);
    f.close();

    if (err) {
        _currentChapter = 0;
        _currentPage = 0;
        return;
    }

    _currentChapter = doc["chapter"] | 0;
    _currentPage = doc["page"] | 0;
    _lastReadOrder = doc["last_read"] | (uint32_t)0;
    _totalReadingTimeSec = doc["reading_time_sec"] | (uint32_t)0;
    _totalPagesRead = doc["pages_read"] | (uint32_t)0;
    _syncT = doc["sync_t"] | 0.0;
    _syncQuote = doc["sync_q"] | "";
    _topQuote = doc["top_q"] | "";

    if (_currentChapter >= chapterCount) {
        _currentChapter = 0;
        _currentPage = 0;
    }

    // Chapter title cache restore disabled — the 72+ String objects consumed
    // ~60KB of heap on books with many spine entries, leaving <11KB for chapter
    // loading which caused OOM crashes.  Titles are loaded lazily from ZIP when
    // the TOC screen is opened instead.
    Serial.printf("Progress loaded (heap: %d)\n", (int)ESP.getFreeHeap());

    // Load bookmarks
    _bookmarks.clear();
    if (doc.containsKey("bookmarks")) {
        JsonArray bArr = doc["bookmarks"].as<JsonArray>();
        for (JsonObject obj : bArr) {
            Bookmark bm;
            bm.chapter = obj["chapter"] | 0;
            bm.page = obj["page"] | 0;
            bm.label = obj["label"].as<String>();
            if (bm.label.length() == 0) {
                bm.label = String("Розд. ") + String(bm.chapter + 1) + ", стор. " + String(bm.page + 1);
            }
            _bookmarks.push_back(bm);
        }
    }

    Serial.printf("Progress loaded: ch%d pg%d, %d bookmarks\n",
                  _currentChapter, _currentPage, _bookmarks.size());
}


// ─── Спільна позиція (sync.cpp) ───────────────────────────────────

static String utf8Cut(const String& s, int maxBytes) {
    if ((int)s.length() <= maxBytes) return s;
    int n = maxBytes;
    while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
    return s.substring(0, n);
}

String BookReader::pageQuote() const {
    if (_chapterFailed) return "";         // текст помилки — не цитата: ні на сервер, ні в top_q
    String q;
    for (const auto& l : _currentPageLines) {
        if (inline_image_is_marker(l) || inline_image_is_continuation(l)) continue;
        String t = l;
        t.trim();
        if (!t.length()) continue;
        if (q.length()) q += ' ';
        q += t;
        if (q.length() > 200) break;
    }
    return utf8Cut(q, 200);
}

bool BookReader::pageStartsWith(const String& quote) const {
    String q = utf8Cut(sync_squash(quote), 40);
    return q.length() > 0 && sync_squash(pageQuote()).startsWith(q);
}

bool BookReader::restoreByQuote(const String& quote) {
    if (sync_squash(quote).length() < 16 || _currentChapter < 0) return false;
    bool ok = jumpToQuote(_parser.spineOfChapter(_currentChapter), quote);
    if (ok) notePageShown();
    return ok;
}

bool BookReader::jumpToQuote(int spine, const String& quote) {
    String q = utf8Cut(sync_squash(quote), 80);
    if (q.length() < 16) return false;
    if (spine < 0 || spine >= (int)_parser.getSpine().size()) return false;
    unsigned long t0 = millis();
    // spine — номер документа на сервері; у плати великий документ може бути поділено на частини
    int chapter = _parser.firstChapterOfSpine(spine);
    if (_parser.isSplitSpine(spine)) {
        String q40 = utf8Cut(q, 40);
        for (int v = chapter; v < _parser.getChapterCount() && _parser.spineOfChapter(v) == spine; v++) {
            if (sync_squash(_parser.getChapterText(v)).indexOf(q40) >= 0) { chapter = v; break; }
        }
    }
    if (chapter < 0) return false;
    spine = chapter;
    if (spine != _currentChapter) {
        _currentPage = 0;
        loadChapter(spine);
    }
    // Кеш рядків блоками по 4 КБ (рядок за рядком через readStringUntil 927 КБ «Артеміди» — десятки секунд)
    File f = SD.open(_lineCachePath, FILE_READ);
    if (!f) return false;
    String all;
    all.reserve(f.size());
    std::vector<uint32_t> starts;
    starts.reserve(_totalLines + 1);
    starts.push_back(0);
    static char buf[4096];
    std::string cur;                               // рядок, що не вмістився в блок
    bool marker = false;                           // рядок-картинка (\x01…) — без тексту
    while (int n = f.read((uint8_t*)buf, sizeof buf)) {
        int a = 0;
        for (int i = 0; i < n; i++) {
            if (buf[i] != '\n') continue;
            cur.append(buf + a, i - a);
            if (!cur.empty() && cur[0] == IMG_MARKER_BYTE) marker = true;
            if (!marker) sync_squash_append(all, cur.data(), cur.size());
            cur.clear(); marker = false;
            starts.push_back(all.length());
            a = i + 1;
        }
        cur.append(buf + a, n - a);
        yield();
    }
    f.close();
    wd_beat("jump:search");
    int k = all.indexOf(q);
    if (k < 0) k = all.indexOf(utf8Cut(q, 40));          // кінець цитати міг розійтись (лапки, переноси)
    if (k < 0) {
        Serial.printf("SYNC: цитату не знайдено в розділі %d\n", spine);
        return false;
    }
    int line = (int)(std::upper_bound(starts.begin(), starts.end(), (uint32_t)k) - starts.begin()) - 1;
    for (int p = 0; p < (int)_pages.size(); p++) {
        if (line >= _pages[p].lineStart && line < _pages[p].lineEnd) { _currentPage = p; break; }
    }
    updatePageLines();
    Serial.printf("SYNC: перехід — розділ %d, рядок %d, сторінка %d (%lu мс)\n", spine, line, _currentPage, millis() - t0);
    return true;
}

bool BookReader::syncPull() {
    int id = sync_book_id(_filepath);
    if (id < 0) return false;
    progress("Синхронізую позицію", -1, false);
    RemotePos r = sync_pull(id);
    sync_wifi_off();
    return applyRemotePos(r);
}

bool BookReader::applyRemotePos(const RemotePos& r) {
    if (!r.ok || r.quote.length() == 0 || r.t <= _syncT + 3) return false;   // нового немає або це наш запис
    bool moved = false;
    if (sync_squash(r.quote) != sync_squash(_syncQuote)) {
        moved = jumpToQuote(r.spine, r.quote);
        Serial.printf("SYNC: позиція з «%s» новіша — %s\n", r.src.c_str(), moved ? "перейшов" : "не знайшов");
    }
    _syncT = r.t;
    _syncQuote = r.quote;
    saveProgress();
    return moved;
}

void BookReader::syncPush() {
    int id = sync_book_id(_filepath);
    if (id < 0) return;
    String q = pageQuote();
    // Лише якщо людина гортала: інакше верх сторінки (раніше за мітку Кіри чи телефона) відкинув би їх назад
    if (!_userMoved || sync_squash(q).length() < 16 || sync_squash(q) == sync_squash(_syncQuote)) return;
    double t = sync_push(id, q, getApproxBookPercent() / 100.0f);
    sync_wifi_off();
    if (t > 0) {
        _syncT = t;
        _syncQuote = q;
        _userMoved = false;
        saveProgress();
    }
}
