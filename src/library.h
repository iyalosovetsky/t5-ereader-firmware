#pragma once

#include <Arduino.h>
#include <vector>
#include "collate.h"

struct BookInfo {
    String title;
    String author;
    String filepath;
    int progressChapter = 0;   // last-read chapter index
    int progressPage = 0;      // last-read page index
    int totalChapters = 0;     // chapters in book
    bool hasProgress = false;  // true if a progress file exists
    uint32_t lastReadOrder = 0; // monotonic counter for "most recently read"
    size_t fileSize = 0;       // file size for cache validation
    bool hasCover = false;
    String coverPath;
    bool posterCoverFailed = false; // runtime-only fallback when poster rendering is broken
    // Спільний список: книжка з домашньої бібліотеки Calibre (calibre_index), якої ще немає на картці
    bool remote = false;            // лише в Calibre: filepath порожній, відкриття — докачати й читати
    int remoteId = -1;              // номер у Calibre (і для книжки на картці «<id> Назва.epub»)
    uint32_t added = 0;             // коли додано до Calibre (unix), для «НОВІ»
    float remoteFrac = -1;          // частка прочитаного за сервером (браузер, Кіра, телефон), -1 — невідомо
    String authorSort;              // «Прізвище, Ім'я»
    CollKey titleKey, authorKey;    // абеткові ключі (library_make_keys)
};

enum LibraryFilter {
    FILTER_ALL,
    FILTER_NEW,        // No progress file
    FILTER_READING,    // Has progress, not finished
    FILTER_FINISHED,   // Progress at last chapter
    FILTER_LOCAL,      // лише книжки на картці
};

enum SdStatus { SD_STATUS_OK, SD_STATUS_NO_CARD, SD_STATUS_NO_FS, SD_STATUS_ERROR };
bool library_init(int attempts = 3);   // змонтувати SD і створити теки застосунку
bool library_sd_mounted();
void library_sd_unmount();              // консоль: імітація «картка відпала»
SdStatus library_sd_status();           // чому не змонтувалась (після library_init)
bool library_sd_format(String& err);    // FAT32, лише картка без файлової системи; стирає все
void library_sd_fake_status(SdStatus st);   // консоль: показати екран для іншого стану
std::vector<BookInfo> library_scan();   // картка + перелік Calibre (calibre_index_merge), відсортовано
void library_make_keys(std::vector<BookInfo>& books);
int  library_percent(const BookInfo& b);   // -1 — невідомо; для книжки з Calibre — за сервером
void library_sort(std::vector<BookInfo>& books);
std::vector<int> library_filter(const std::vector<BookInfo>& books,
                                 LibraryFilter filter);

// Returns index of the most-recently-read book (with progress), or -1
bool library_load_progress(BookInfo& book);   // перечитати поступ однієї книжки з SD
int library_find_current_book(const std::vector<BookInfo>& books);
