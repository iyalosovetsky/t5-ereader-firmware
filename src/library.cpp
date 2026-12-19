#include "library.h"
#include "calibre_index.h"
#include "sleep_image.h"
#include "sync.h"
#include "config.h"
#include "epub.h"
#include "settings.h"
#include "storage_utils.h"
#include <SD.h>
#include <esp_heap_caps.h>
#include <SPI.h>
#include "sd_diskio.h"
#include "ff.h"
#include <esp_heap_caps.h>
#include <ArduinoJson.h>
#include <algorithm>

static bool _mounted = false;
static const char* CACHE_PATH = "/books/.library_cache.json";
static const char* CACHE_TMP_PATH = "/books/.library_cache.tmp";

static bool ensure_dir(const char* path, const char* label) {
    if (SD.exists(path)) {
        Serial.printf("Storage: %s ready: %s\n", label, path);
        return true;
    }

    Serial.printf("Storage: %s missing, creating: %s\n", label, path);
    if (SD.mkdir(path)) {
        Serial.printf("Storage: %s created: %s\n", label, path);
        return true;
    }

    Serial.printf("Storage: failed to create %s: %s\n", label, path);
    return false;
}

static bool _sdMounted = false;
static SdStatus _sdStatus = SD_STATUS_NO_CARD;
bool library_sd_mounted() { return _sdMounted; }
SdStatus library_sd_status() { return _sdMounted ? SD_STATUS_OK : _sdStatus; }
void library_sd_unmount() { SD.end(); _sdMounted = false; }
void library_sd_fake_status(SdStatus st) { _sdStatus = st; }

// Що з карткою, якщо вона не монтується: немає / читається, але без FAT (нова, exFAT, зіпсована) / помилка.
// Напряму через FatFs: SD.begin() причини не повертає.
static SdStatus sdProbe(int* fresOut = nullptr) {
    SD.end();
    SPI.end();
    SPI.begin(SD_SCLK, SD_MISO, SD_MOSI, SD_CS);
    uint8_t pdrv = sdcard_init(SD_CS, &SPI, 1000000);
    if (pdrv == 0xFF) return SD_STATUS_ERROR;
    char drv[3] = {(char)('0' + pdrv), ':', 0};
    FATFS* fs = (FATFS*)calloc(1, sizeof(FATFS));
    FRESULT r = fs ? f_mount(fs, drv, 1) : FR_NOT_ENOUGH_CORE;
    sdcard_type_t type = sdcard_type(pdrv);
    f_mount(NULL, drv, 0);
    free(fs);
    sdcard_uninit(pdrv);
    if (fresOut) *fresOut = (int)r;
    Serial.printf("SD probe: f_mount=%d, card type %d\n", (int)r, (int)type);
    if (r == FR_OK) return SD_STATUS_OK;
    if (type == CARD_NONE || r == FR_NOT_READY) return SD_STATUS_NO_CARD;
    if (r == FR_NO_FILESYSTEM) return SD_STATUS_NO_FS;
    return SD_STATUS_ERROR;
}

// Відформатувати у FAT32 — лише якщо перевірка щойно підтвердила, що файлової системи немає:
// картку з книжками (FAT читається) ця функція не чіпає ніколи.
bool library_sd_format(String& err) {
    if (_sdMounted) { err = "Картка працює — не форматую"; return false; }
    int fres = 0;
    SdStatus st = sdProbe(&fres);
    if (st != SD_STATUS_NO_FS) {
        _sdStatus = st;
        err = st == SD_STATUS_OK ? "На картці є файлова система — не форматую"
            : st == SD_STATUS_NO_CARD ? "Картку не знайдено" : "Картка не відповідає";
        return false;
    }
    SPI.begin(SD_SCLK, SD_MISO, SD_MOSI, SD_CS);
    uint8_t pdrv = sdcard_init(SD_CS, &SPI, 4000000);
    if (pdrv == 0xFF) { err = "Немає вільного диска FatFs"; return false; }
    char drv[3] = {(char)('0' + pdrv), ':', 0};
    UINT workLen = 32 * 1024;                               // більший буфер — швидше
    void* work = heap_caps_malloc(workLen, MALLOC_CAP_SPIRAM);
    if (!work) { workLen = 4096; work = malloc(workLen); }
    FRESULT r = FR_NOT_ENOUGH_CORE;
    if (work) {                                             // f_mkfs сам ініціалізує диск, монтувати не треба
        unsigned long t0 = millis();
        r = f_mkfs(drv, FM_FAT32, 0, work, workLen);
        if (r != FR_OK) r = f_mkfs(drv, FM_ANY, 0, work, workLen);
        Serial.printf("SD format: f_mkfs=%d за %lu мс\n", (int)r, millis() - t0);
        free(work);
    }
    sdcard_uninit(pdrv);
    if (r != FR_OK) { err = String("Не вдалося (код ") + (int)r + ")"; return false; }
    return true;
}

// Змонтувати картку. На холодному старті перша спроба інколи не вдається (2026-12-19: «Помилка SD-картки»
// після кількох вмикань поспіль, а після перезапуску все читалось) — тож кілька спроб, остання на 1 МГц.
static bool sdMount(int attempts) {
    // 20 МГц — у 5 разів швидше читання (розділи, картинки сторінок); не змонтувалась — 4 МГц, тоді 1 МГц
    static const uint32_t freq[] = {20000000, 4000000, 1000000};
    for (int i = 0; i < attempts; i++) {
        if (i > 0) delay(250);
        SD.end();
        SPI.end();
        SPI.begin(SD_SCLK, SD_MISO, SD_MOSI, SD_CS);
        if (SD.begin(SD_CS, SPI, freq[min(i, 2)])) {
            if (i > 0) Serial.printf("SD card mounted on attempt %d (%u Hz)\n", i + 1, (unsigned)freq[min(i, 2)]);
            return true;
        }
        Serial.printf("SD card mount failed (attempt %d, card type %d)\n", i + 1, (int)SD.cardType());
    }
    return false;
}

bool library_init(int attempts) {
    _sdMounted = sdMount(attempts);
    if (!_sdMounted) {
        _sdStatus = sdProbe();
        return false;
    }

    uint64_t cardSize = SD.cardSize() / (1024 * 1024);
    Serial.printf("SD card: %llu MB\n", cardSize);

    bool storageReady = true;
    storageReady &= ensure_dir(BOOKS_DIR, "books library");
    storageReady &= ensure_dir(PROGRESS_DIR, "reading progress cache");
    storageReady &= ensure_dir(LINE_CACHE_DIR, "line cache");
    storageReady &= ensure_dir(SLEEP_IMAGES_DIR, "sleep images");
    ensure_dir(SPLASH_IMAGES_DIR, "splash images");     // свої стартові картинки (порожньо — беремо з /sleep)

    if (!storageReady) {
        Serial.println("Storage: one or more app folders are unavailable; continuing with existing fallbacks");
    }

    _mounted = true;
    return true;
}

// ─── Metadata cache ─────────────────────────────────────────────────

struct CacheEntry {
    String path;
    size_t size;
    String title;
    String author;
    int chapters;
    bool hasCover;
    String coverPath;
};

static std::vector<CacheEntry> loadCache() {
    std::vector<CacheEntry> cache;
    File f = SD.open(CACHE_PATH, FILE_READ);
    if (!f) return cache;

    DynamicJsonDocument doc(65536);   // 8 КБ — це ~30 книжок, далі кеш не читався й кожен EPUB відкривався знову
    DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err) return cache;

    JsonArray arr = doc.as<JsonArray>();
    for (JsonObject obj : arr) {
        CacheEntry e;
        e.path     = obj["path"].as<String>();
        e.size     = obj["size"] | 0;
        e.title    = obj["title"].as<String>();
        e.author   = obj["author"].as<String>();
        e.chapters = obj["chapters"] | 0;
        e.hasCover = obj["hasCover"] | false;
        e.coverPath = obj["coverPath"].as<String>();
        cache.push_back(e);
    }
    Serial.printf("Cache: loaded %d entries\n", cache.size());
    return cache;
}

static void saveCache(const std::vector<CacheEntry>& cache) {
    DynamicJsonDocument doc(65536);
    JsonArray arr = doc.to<JsonArray>();
    for (const auto& e : cache) {
        JsonObject obj = arr.createNestedObject();
        obj["path"]     = e.path;
        obj["size"]     = e.size;
        obj["title"]    = e.title;
        obj["author"]   = e.author;
        obj["chapters"] = e.chapters;
        obj["hasCover"] = e.hasCover;
        obj["coverPath"] = e.coverPath;
    }
    String json;
    serializeJson(doc, json);
    if (storage_write_text_atomic(CACHE_PATH, CACHE_TMP_PATH, json)) {
        Serial.printf("Cache: saved %d entries\n", cache.size());
    } else {
        Serial.println("Cache: atomic save failed");
    }
}

static const CacheEntry* findCacheEntry(const std::vector<CacheEntry>& cache,
                                         const String& path, size_t fileSize) {
    for (const auto& e : cache) {
        if (e.path == path && e.size == fileSize) return &e;
    }
    return nullptr;
}

// ─── Directory scanning ─────────────────────────────────────────────

static void scanDir(File& dir, const char* path,
                    std::vector<BookInfo>& books,
                    const std::vector<CacheEntry>& cache,
                    std::vector<CacheEntry>& newCache) {
    File entry;
    while ((entry = dir.openNextFile()) && books.size() < MAX_BOOKS) {
        if (entry.isDirectory()) {
            // службові теки (.linecache з сотнями файлів кешу, .progress…) — не книжки: обхід їх займав секунди
            if (entry.name()[0] == '.') { entry.close(); continue; }
            String subpath = String(path) + "/" + entry.name();
            scanDir(entry, subpath.c_str(), books, cache, newCache);
        } else {
            String name = String(entry.name());
            name.toLowerCase();
            if (name.endsWith(".epub")) {
                BookInfo book;
                book.filepath = String(path) + "/" + entry.name();
                book.fileSize = entry.size();

                // Check cache first
                const CacheEntry* cached = findCacheEntry(cache, book.filepath, book.fileSize);
                if (cached) {
                    book.title = cached->title;
                    book.author = cached->author;
                    book.totalChapters = cached->chapters;
                    book.hasCover = cached->hasCover;
                    book.coverPath = cached->coverPath;
                    Serial.printf("Cache hit: %s\n", book.title.c_str());
                } else {
                    // Cache miss — open EPUB to extract metadata
                    EpubParser parser;
                    if (parser.open(book.filepath.c_str())) {
                        book.title = parser.getTitle();
                        book.author = parser.getAuthor();
                        book.totalChapters = parser.getChapterCount();
                        book.hasCover = parser.hasCoverImage();
                        book.coverPath = parser.getCoverImagePath();
                        parser.close();
                    } else {
                        book.title = entry.name();
                        int dot = book.title.lastIndexOf('.');
                        if (dot > 0) book.title = book.title.substring(0, dot);
                    }
                    Serial.printf("Cache miss: %s -> %s\n", book.title.c_str(), book.filepath.c_str());
                }

                // Add to new cache
                CacheEntry ce;
                ce.path = book.filepath;
                ce.size = book.fileSize;
                ce.title = book.title;
                ce.author = book.author;
                ce.chapters = book.totalChapters;
                ce.hasCover = book.hasCover;
                ce.coverPath = book.coverPath;
                newCache.push_back(ce);

                books.push_back(book);
            }
        }
        entry.close();
    }
}

// Прочитати збережений поступ однієї книжки (/books/.progress/<файл>.json).
bool library_load_progress(BookInfo& book) {
    String name = book.filepath;
    int ls = name.lastIndexOf('/');
    if (ls >= 0) name = name.substring(ls + 1);
    String progPath = String(PROGRESS_DIR) + "/" + name + ".json";

    File pf = SD.open(progPath, FILE_READ);
    if (!pf) return false;
    bool ok = false;
    DynamicJsonDocument doc(4096);   // закладки й цитата синхронізації не влазили в 512 — книжка ставала «новою»
    if (deserializeJson(doc, pf) == DeserializationError::Ok) {
        book.progressChapter = doc["chapter"] | 0;
        book.progressPage = doc["page"] | 0;
        book.totalChapters = doc["total_chapters"] | book.totalChapters;
        book.hasProgress = true;
        book.lastReadOrder = doc["last_read"] | (uint32_t)0;
        ok = true;
    }
    pf.close();
    return ok;
}

std::vector<BookInfo> library_scan() {
    std::vector<BookInfo> books;
    if (!_mounted) return books;

    unsigned long startMs = millis();

    // Load existing cache
    std::vector<CacheEntry> cache = loadCache();
    std::vector<CacheEntry> newCache;

    // Scan /books/ directory
    File booksDir = SD.open(BOOKS_DIR);
    if (booksDir) {
        scanDir(booksDir, BOOKS_DIR, books, cache, newCache);
        booksDir.close();
    }

    // Also scan root for epub files
    File root = SD.open("/");
    if (root) {
        File entry;
        while ((entry = root.openNextFile()) && books.size() < MAX_BOOKS) {
            if (!entry.isDirectory()) {
                String name = String(entry.name());
                name.toLowerCase();
                if (name.endsWith(".epub")) {
                    String filepath = String("/") + entry.name();
                    bool dupe = false;
                    for (const auto& b : books) {
                        if (b.filepath == filepath) { dupe = true; break; }
                    }
                    if (!dupe) {
                        BookInfo book;
                        book.filepath = filepath;
                        book.fileSize = entry.size();

                        const CacheEntry* cached = findCacheEntry(cache, book.filepath, book.fileSize);
                        if (cached) {
                            book.title = cached->title;
                            book.author = cached->author;
                            book.totalChapters = cached->chapters;
                            book.hasCover = cached->hasCover;
                            book.coverPath = cached->coverPath;
                        } else {
                            EpubParser parser;
                            if (parser.open(book.filepath.c_str())) {
                                book.title = parser.getTitle();
                                book.author = parser.getAuthor();
                                book.totalChapters = parser.getChapterCount();
                                book.hasCover = parser.hasCoverImage();
                                book.coverPath = parser.getCoverImagePath();
                                parser.close();
                            } else {
                                book.title = entry.name();
                                int dot = book.title.lastIndexOf('.');
                                if (dot > 0) book.title = book.title.substring(0, dot);
                            }
                        }

                        CacheEntry ce;
                        ce.path = book.filepath;
                        ce.size = book.fileSize;
                        ce.title = book.title;
                        ce.author = book.author;
                        ce.chapters = book.totalChapters;
                        ce.hasCover = book.hasCover;
                        ce.coverPath = book.coverPath;
                        newCache.push_back(ce);

                        books.push_back(book);
                    }
                }
            }
            entry.close();
        }
        root.close();
    }

    // Save updated cache (stale entries automatically pruned since we only
    // add entries for files that still exist on disk)
    saveCache(newCache);

    // Load saved reading progress for each book
    for (auto& book : books) library_load_progress(book);

    // Одна книжка — один запис: та сама назва й автор (без регістру й розділових знаків) у різних файлах
    // (давня копія й завантажена з домашньої бібліотеки «<id> Назва.epub»). Лишається з номером Calibre
    // (у неї синхронізація позиції), серед рівних — та, яку читали останньою. Файли не чіпаємо.
    {
        std::vector<BookInfo> uniq;
        for (auto& b : books) {
            String key = sync_squash(b.title) + "|" + sync_squash(b.author);
            int same = -1;
            if (sync_squash(b.title).length() > 0)
                for (int i = 0; i < (int)uniq.size(); i++)
                    if (sync_squash(uniq[i].title) + "|" + sync_squash(uniq[i].author) == key) { same = i; break; }
            if (same < 0) { uniq.push_back(b); continue; }
            BookInfo& o = uniq[same];
            // З номером Calibre — завжди (позицію бере з сервера; прогрес давньої копії лишається в її файлі),
            // інакше — та, яку читали останньою
            bool bId = sync_book_id(b.filepath) >= 0, oId = sync_book_id(o.filepath) >= 0;
            bool takeNew = bId != oId ? bId : b.lastReadOrder > o.lastReadOrder;
            Serial.printf("Library: дублікат «%s»: %s і %s — показую %s\n", b.title.c_str(), o.filepath.c_str(),
                          b.filepath.c_str(), takeNew ? b.filepath.c_str() : o.filepath.c_str());
            if (takeNew) o = b;
        }
        books.swap(uniq);
    }

    for (auto& b : books) b.remoteId = sync_book_id(b.filepath);
    calibre_index_merge(books);          // книжки з Calibre, яких немає на картці (+ частка з сервера)
    unsigned long elapsed = millis() - startMs;
    library_sort(books);
    Serial.printf("Library: %d books found in %lums\n", books.size(), elapsed);
    return books;
}

void library_make_keys(std::vector<BookInfo>& books) {
    heap_caps_malloc_extmem_enable(16);          // authorSort для сотень книжок — у PSRAM (див. calibre_index.cpp)
    for (auto& b : books) {
        collate_make(b.title, b.titleKey);
        if (b.authorSort.length() == 0) b.authorSort = collate_author_sort(b.author);
        collate_make(b.authorSort.length() ? b.authorSort : b.title, b.authorKey);
    }
    heap_caps_malloc_extmem_enable(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL);
}

int library_percent(const BookInfo& b) {
    if (b.hasProgress && b.totalChapters > 0) {
        int ch = max(0, min(b.progressChapter, b.totalChapters - 1));
        return min(100, ch * 100 / max(1, b.totalChapters));
    }
    if (b.remoteFrac >= 0) return min(100, (int)(b.remoteFrac * 100 + 0.5f));
    return -1;
}

// Абетково (collate): цифри й символи, A–Z, тоді українська абетка (Ґ, Є, І, Ї — на своїх місцях)
void library_sort(std::vector<BookInfo>& books) {
    library_make_keys(books);
    const uint8_t sortOrder = settings_get().librarySortOrder;
    std::stable_sort(books.begin(), books.end(), [sortOrder](const BookInfo& a, const BookInfo& b) {
        int t = collate_cmp(a.titleKey, b.titleKey);
        switch (sortOrder) {
            case 1: {
                int c = collate_cmp(a.authorKey, b.authorKey);
                return c != 0 ? c < 0 : t < 0;
            }
            case 2:
                if (a.lastReadOrder != b.lastReadOrder) return a.lastReadOrder > b.lastReadOrder;
                return t < 0;
            case 3:
                if (a.fileSize != b.fileSize) return a.fileSize > b.fileSize;
                return t < 0;
            case 0:
            default:
                return t < 0;
        }
    });
}

std::vector<int> library_filter(const std::vector<BookInfo>& books,
                                 LibraryFilter filter) {
    std::vector<int> indices;
    for (int i = 0; i < (int)books.size(); i++) {
        const BookInfo& b = books[i];
        switch (filter) {
            case FILTER_ALL:
                indices.push_back(i);
                break;
            case FILTER_NEW:
                // на картці — ще не відкривали; з Calibre — додані за останні 30 днів і не початі
                // (годинника на платі немає — «зараз» = час сервера, коли отримали перелік)
                if (b.remote ? (b.remoteFrac <= 0 && b.added && calibre_index_now() > b.added &&
                                calibre_index_now() - b.added < 30u * 86400u)
                             : !b.hasProgress) indices.push_back(i);
                break;
            case FILTER_READING:
                if (b.remote ? (b.remoteFrac > 0 && b.remoteFrac < 0.97f)
                             : (b.hasProgress && b.totalChapters > 0 && b.progressChapter < b.totalChapters - 1))
                    indices.push_back(i);
                break;
            case FILTER_FINISHED:
                if (b.remote ? b.remoteFrac >= 0.97f
                             : (b.hasProgress && b.totalChapters > 0 && b.progressChapter >= b.totalChapters - 1))
                    indices.push_back(i);
                break;
            case FILTER_LOCAL:
                if (!b.remote) indices.push_back(i);
                break;
        }
    }
    return indices;
}

int library_find_current_book(const std::vector<BookInfo>& books) {
    // Find the book with the highest lastReadOrder (most recently read)
    int bestIdx = -1;
    uint32_t bestOrder = 0;

    for (int i = 0; i < (int)books.size(); i++) {
        if (books[i].hasProgress) {
            if (books[i].lastReadOrder > bestOrder || bestIdx < 0) {
                bestOrder = books[i].lastReadOrder;
                bestIdx = i;
            }
        }
    }
    return bestIdx;
}
