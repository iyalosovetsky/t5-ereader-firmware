#pragma once

#include <functional>
#include <Arduino.h>
#include <vector>

// Lightweight ZIP reader using ESP-IDF built-in zlib
struct ZipEntry {
    String name;
    uint32_t compressed_size;
    uint32_t uncompressed_size;
    uint32_t crc_32;
    uint32_t local_header_offset;
    uint16_t compression_method;  // 0=STORED, 8=DEFLATE
};

class ZipReader {
public:
    bool open(const char* path);
    void close();
    uint8_t* readFile(const char* name, size_t* out_size);
    bool reopen();                 // перевідкрити той самий файл (після збою картки)
    bool isOpen() const { return _f != nullptr; }
    bool extractFileTo(const char* name, const char* outPath, size_t* out_size);
    // Кожен запис: розпакувати й звірити CRC32 (після завантаження книжки). progress — 0..100 за байтами.
    bool verifyAll(String& bad, const std::function<void(int)>& progress = nullptr);
    bool getFileSignature(const char* name, uint32_t& outCrc32, uint32_t& compressedSize,
                          uint32_t& uncompressedSize, uint16_t& compressionMethod);
    bool fileExists(const char* name);

private:
    FILE* _f = nullptr;
    String _vfsPath;                 // для перевідкриття, якщо читання з картки зірвалось
    std::vector<ZipEntry> _entries;
    bool parseCentralDirectory();
    uint8_t* readEntry(const ZipEntry& entry, size_t* outSize, const char** why);
    bool streamEntry(const ZipEntry& entry, const std::function<bool(const uint8_t*, size_t)>& sink, const char** why);
};

// Прогрес розбору HTML розділу (0–100), для екрана «Відкриваю»
void epub_set_strip_progress(void (*fn)(int pct));

// EPUB parser
struct SpineItem {
    String id;
    String href;  // full path within ZIP
};

struct ManifestItem {
    String id;
    String href;        // full path within ZIP
    String mediaType;
    String properties;
};

struct TocEntry {
    String label;
    String href;
    int chapterIndex = -1;
};

class EpubParser {
public:
    String stripHtml(const char* html, size_t len);   // public for the debug console
    bool open(const char* filepath);
    void close();

    const String& getTitle() const { return _title; }
    const String& getAuthor() const { return _author; }
    int getChapterCount() const;          // розділи для читалки: частини великих документів (див. prepareSplit)
    String getChapterText(int index);
    bool lastReadFailed() const { return _readFailed; }
    bool archiveOpen() const { return _zip.isOpen(); }   // false — файл книжки не відкривається (картка відпала)   // останній getChapterText: "" через збій, а не порожній розділ
    String getChapterHtml(int index);
    String getChapterTitle(int index);
    int getTocCount() const { return _toc.size(); }
    String getTocLabel(int index) const;
    int getTocChapterIndex(int index) const;
    const std::vector<SpineItem>& getSpine() const { return _spine; }
    const std::vector<ManifestItem>& getManifest() const { return _manifest; }
    String getCoverImagePath() const { return _coverImagePath; }
    bool hasCoverImage() const { return _coverImagePath.length() > 0; }
    uint8_t* readAsset(const String& zipPath, size_t* outSize);
    bool extractAssetToFile(const String& zipPath, const String& outPath, size_t* outSize);
    String getAssetSignature(const String& zipPath);
    // Великі документи spine → частини (кеш /books/.textcache, один раз на книжку)
    bool needsSplit();
    bool prepareSplit();
    int spineOfChapter(int chapter) const;
    int firstChapterOfSpine(int spine) const;
    bool isSplitSpine(int spine) const;
    const String& bookKey() const { return _bookKey; }
    String resolveChapterAssetPath(int chapterIndex, const String& relativePath);

    // Chapter title cache access for progress JSON persistence
    const std::vector<String>& getChapterTitleCache() const { return _chapterTitleCache; }
    void setChapterTitleCache(const std::vector<String>& titles);

private:
    struct VChapter { int32_t spine; uint32_t off; uint32_t len; };   // len 0 — документ цілком
    std::vector<VChapter> _virt;
    bool _readFailed = false;
    mutable int _spineHint = 0;   // findSpineIndexForHref: звідки почати (зміст іде за порядком розділів)
    String _bookKey;
    String textCachePath(int spine) const;
    String vmapPath() const;
    bool loadVirtualChapters();
    String spineText(int spine);
    String spineHtml(int spine);
    String spineTitle(int spine);
    String spineAssetPath(int spine, const String& relativePath);
    ZipReader _zip;
    String _title;
    String _author;
    String _basePath;
    std::vector<SpineItem> _spine;
    std::vector<ManifestItem> _manifest;
    std::vector<TocEntry> _toc;
    String _coverImagePath;
    std::vector<String> _chapterTitleCache;

    bool parseContainer();
    bool parseContentOpf(const char* opfPath);
    bool parseNavigationDocument(const String& navPath);
    bool parseNcx(const String& ncxPath);
    void buildSpineFallbackToc();
    int findSpineIndexForHref(const String& href) const;
    String resolveRelativePath(const String& base, const String& relative) const;
};
