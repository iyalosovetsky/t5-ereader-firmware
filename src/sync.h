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
void sync_squash_append(String& out, const char* p, size_t len);   // те саме, дописати до out         // лише літери й цифри, малими (ё → е) — для порівняння цитат
