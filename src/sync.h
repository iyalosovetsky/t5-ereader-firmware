#pragma once
#include <Arduino.h>

// Спільна позиція з домашнім сервером (calibre-reader /t5/pos): браузер, Кіра й AlReaderX
// бачать, де зупинились на T5, і навпаки. Позиція — цитата з верху сторінки.

struct RemotePos {
    bool ok = false;
    double t = 0;          // час запису на сервері (с)
    String src;            // own (браузер або T5), kira, alreader
    String quote;
    float frac = 0;
    int spine = -1;        // розділ EPUB, де сервер знайшов цитату
};

int  sync_book_id(const String& filepath);   // "/books/123 Назва.epub" → 123, інакше -1
bool sync_wifi_on(unsigned long timeoutMs = 7000);
void sync_wifi_off();
RemotePos sync_pull(int bookId);
double sync_push(int bookId, const String& quote, float frac);   // час запису на сервері або 0
String sync_squash(const String& s);

// Позиція з сервера у фоні (окрема задача: Wi-Fi + HTTP), щоб книжка відкривалась одразу.
bool sync_pull_async(int bookId);              // false — уже йде інша або bookId < 0
bool sync_pull_take(int& bookId, RemotePos& out);   // true один раз, коли готово
bool sync_index_async();                       // перелік Calibre (/t5/index) у PSRAM — у фоні
bool sync_index_take(uint8_t*& buf, size_t& len);   // true один раз; buf (ps_malloc, звільнити free) або nullptr
// Малюнки Кіри (/t5/art): n випадкових карток у /sleep/kira_<назва>.png, решта kira_* — геть. Свої файли не чіпає.
bool sync_art_async(int n);
bool sync_art_take(int& fetched, int& kept);   // true один раз, коли готово
bool sync_busy();                              // фонова задача ще працює
bool sync_idle();                              // можна запускати нову (і результат попередньої забрано)
void sync_wait_idle(unsigned long maxMs = 15000);   // перед власним Wi-Fi: дочекатись фонової задачі
void sync_squash_append(String& out, const char* p, size_t len);   // те саме, дописати до out         // лише літери й цифри, малими (ё → е) — для порівняння цитат
