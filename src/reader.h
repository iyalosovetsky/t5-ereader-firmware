#pragma once

// Книжка «без рамок»: згори лишається лише смужка під маленький значок батареї (config.h не в git — тут)
#define FULLSCREEN_STRIP 14

#include <Arduino.h>
#include <vector>
#include <map>
#include "epub.h"
#include "sync.h"

// Параметри розкладки розділу на рядки — явно, щоб розкладати і з фонової задачі (наступний розділ, поки
// читаємо цей), не чіпаючи шрифт екрана й поля BookReader
struct LayoutParams {
    const void* font = nullptr;
    int maxWidth = 1, linesPerPage = 1, lineSpacing = 0, fontH = 0;
    String filepath;
    volatile bool* cancel = nullptr;     // фон: людина пішла в інший розділ чи книжку
    bool quiet = false;                  // без екрана «Розбиваю на рядки»
};
struct LayoutResult {
    std::vector<uint32_t> offsets;
    std::map<int, int> imageLines;
    int totalLines = 0;
};

struct PageRange {
    int lineStart;
    int lineEnd;  // exclusive
};

struct Bookmark {
    int chapter;
    int page;
    String label;
};

struct ReaderLocation {
    int chapter = 0;
    int page = 0;
};

// ChapterCache removed — wrapped lines are now stored on SD card
// to avoid heap exhaustion on chapters with 500+ lines.

// Етапи довгих операцій (розпакування, розбивка на рядки, синхронізація) для екрана «Відкриваю».
// canStart=false — показати, лише якщо екран уже на виду (швидкі етапи не мають його викликати).
typedef void (*ReaderProgressFn)(const char* stage, int pct, bool canStart);
void reader_set_progress(ReaderProgressFn fn);

class BookReader {
public:
    bool openBook(const char* filepath);
    void closeBook();
    // Стерти кеш усіх книжок (рядки розділів, частини великих документів, мініатюри обкладинок) — важіль
    // «Налаштування → Пристрій → Кеш книжок», коли щось закешувалось криво. Повертає кількість файлів.
    int clearAllCaches();

    const String& getTitle() const { return _title; }
    const String& getFilepath() const { return _filepath; }
    int  getCurrentPage() const { return _currentPage; }
    int  getTotalPages() const { return _totalPages; }
    int  getCurrentChapter() const { return _currentChapter; }
    int  getTotalChapters() const { return _parser.getChapterCount(); }
    int  getTocCount() const { return _parser.getTocCount(); }

    bool nextPage();
    bool prevPage();
    void jumpToChapter(int chapter, bool rememberHistory = false);
    void restorePage(int page);  // Set page within current chapter (clamped)
    void restoreLocation(int chapter, int page);
    bool jumpToBookProgressPercent(int percent, bool rememberHistory = false);
    bool jumpToApproxBookPage(int page, bool rememberHistory = false);
    bool didChapterChange() const { return _chapterChanged; }  // true if last page turn crossed a chapter boundary

    const std::vector<String>& getPageLines() const;

    void saveProgress();
    void loadProgress();

    // Pre-cache removed — lines stored on SD card now

    // Bookmarks
    void addBookmark();
    void removeBookmark(int idx);
    bool jumpToBookmark(int idx);
    const std::vector<Bookmark>& getBookmarks() const { return _bookmarks; }
    bool isCurrentPageBookmarked() const;
    bool hasNavigationHistory() const { return !_history.empty(); }
    bool goBackInHistory();

    // Chapter title access (delegates to parser)
    String getChapterTitle(int index);
    String getTocLabel(int index);
    int getTocChapterIndex(int index);
    const std::vector<SpineItem>& getSpine() const { return _parser.getSpine(); }

    // For font size changes
    void recalculateLayout();

    // Last-read ordering
    uint32_t getLastReadOrder() const { return _lastReadOrder; }

    // Reading statistics
    uint32_t getTotalReadingTimeSec() const { return _totalReadingTimeSec; }
    uint32_t getTotalPagesRead() const { return _totalPagesRead; }
    void updateReadingTime();  // Call periodically to accumulate session time
    uint32_t getAveragePageTimeMs() const { return _avgPageTimeMs; }
    uint32_t getEstimatedChapterRemainingMs() const;
    uint32_t getEstimatedBookRemainingMs() const;
    int getApproxBookPercent() const;

    // Спільна позиція з домашнім сервером (sync.cpp): цитата з верху сторінки
    String pageQuote() const;
    bool jumpToQuote(int spine, const String& quote);
    // Після перерозкладки (шрифт, нова версія розкладки) — на сторінку, що починається з цього тексту
    bool restoreByQuote(const String& quote);
    bool pageStartsWith(const String& quote) const;
    bool layoutRebuilt() const { return _layoutRebuilt; }
    bool syncPull();    // синхронно: новіша позиція з сервера → перейти
    bool applyRemotePos(const RemotePos& r);   // позиція, яку привезла фонова задача → перейти, якщо новіша
    bool takeSyncPending() { bool p = _syncPending; _syncPending = false; return p; }   // щойно відкрили
    bool userMoved() const { return _userMoved; }
    void syncPush();    // closeBook(), сон: верх сторінки → сервер
    int getApproxBookPage() const;
    int getApproxBookPageCount() const;
    const String& getAuthor() const { return _author; }

    // Parser access for inline image rendering
    EpubParser& getParser() { return _parser; }

    // Проактивно: поки читаємо розділ, наступний розкладається у фоні (рядки й картинки — у кеш на картці),
    // тож перехід на нього — з кешу, без «Розбиваю на рядки». main.cpp кличе, коли людина не торкається.
    void prefetchTick();
    void prefetchCancel();             // перед сном: зупинити й дочекатися
    void prefetchNextPage();           // рядки й картинки наступної сторінки — у пам'ять заздалегідь

private:
    EpubParser _parser;
    String _title;
    String _author;
    String _filepath;
    int _currentChapter = 0;
    int _currentPage = 0;
    int _totalPages = 0;
    int _totalLines = 0;

    // Lines are stored on SD card to avoid heap exhaustion.
    // _lineOffsets[i] = byte offset in the cache file for line i.
    std::vector<uint32_t> _lineOffsets;  // ~2KB for 500 lines vs ~28KB for Strings
    // Inline image marker lines: line index → lines it occupies (filled by wrapTextToFile,
    // so paginateLines() needs no SD reads — 22 732 lines took 13 s that way)
    std::map<int, int> _imageLines;
    double _syncT = 0;          // час на сервері останньої синхронізованої позиції
    String _syncQuote;          // її цитата
    String _topQuote;           // початок сторінки, на якій зупинились (progress top_q) — номер сторінки після перерозкладки бреше
    bool _layoutRebuilt = false; // розділ щойно розкладено наново (кешу рядків не було)
    bool _chapterFailed = false; // розділ не прочитався: не кешований, не цитата
    bool _chapterEmpty = false;  // розділ прочитався, але тексту в ньому немає — при гортанні пропускається
    void skipEmptyChapters(int dir);
    bool _userMoved = false;    // гортали після відкриття чи останньої синхронізації
    bool _syncPending = false;  // відкрили книжку з номером Calibre — main.cpp запустить фонову синхронізацію
    String lineCacheBase(int chapter);
    bool saveLineIndex(const String& idxPath);
    LayoutParams layoutParams(bool showProgress);
    int _prefetchBookChapter = -1;      // для якого розділу цієї книжки вже пробували (не рахувати шлях щоразу)
    String _prefetchBook;
    std::vector<String> _preLines;      // рядки наступної сторінки, прочитані заздалегідь
    int _prePage = -1;
    String _preCache;                   // файл кешу, з якого вони
    bool loadLineIndex(const String& idxPath);
    std::vector<PageRange> _pages;
    std::vector<String> _currentPageLines;
    String _lineCachePath;  // SD path for current chapter's line cache

    int _linesPerPage = 1;
    int _maxLineWidth = 1;
    int _lineSpacing = 4;

    // Chapter caching disabled — lines live on SD card now, not RAM.
    // Pre-caching is no longer needed since SD reads are fast.

    // Bookmarks
    std::vector<Bookmark> _bookmarks;
    std::vector<ReaderLocation> _history;

    // Last-read order (monotonic counter)
    uint32_t _lastReadOrder = 0;

    // Auto-save counter: save every N page turns
    int _pageTurnsSinceSave = 0;
    static const int SAVE_EVERY_N_TURNS = 5;
    bool _chapterChanged = false;

    // Reading statistics
    uint32_t _totalReadingTimeSec = 0;
    uint32_t _totalPagesRead = 0;
    unsigned long _sessionStartMs = 0;
    unsigned long _lastTimeUpdateMs = 0;
    unsigned long _pageShownAtMs = 0;
    std::vector<uint32_t> _recentPageTimesMs;
    uint32_t _avgPageTimeMs = 0;
    int _currentChapterWordCount = 0;

    void loadChapter(int chapter);
    void updatePageLines();
    void paginateLines();
    void wrapTextToFile(const String& text);  // write wrapped lines to SD cache
    String readLineFromCache(int lineIndex);   // read single line from SD cache
    void recordPageTurnTime();
    void notePageShown();
    void pushHistoryPoint();
};
