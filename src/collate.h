#pragma once
#include <Arduino.h>

// Абетковий порядок для бібліотеки й пошуку плитками: спершу цифри й символи, тоді латиниця A–Z, тоді кирилиця
// за українською абеткою з російськими літерами на своїх місцях (А Б В Г Ґ Д Е Ё Є Ж З И І Ї Й … Щ Ъ Ы Ь Э Ю Я).
// Регістр не важить; розділові знаки на початку («Завтра», "1984", (Не)…) пропускаються.

static const int COLLATE_KEY_LEN = 14;

struct CollKey {
    uint16_t c[COLLATE_KEY_LEN];   // 0 — кінець
};

enum CollClass : uint8_t { COLL_END = 0, COLL_SYMBOL = 1, COLL_LATIN = 2, COLL_CYRILLIC = 3 };

void collate_make(const String& s, CollKey& out);
int collate_cmp(const CollKey& a, const CollKey& b);
CollClass collate_class(uint16_t code);
String collate_label(uint16_t code);            // літера для плитки: «А», «Q», «7», пробіл — «·»
// «Вейр, Енді» з «Енді Вейр»: прізвище першим (для автора без author_sort з Calibre)
String collate_author_sort(const String& author);
