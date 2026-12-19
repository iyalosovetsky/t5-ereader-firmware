#pragma once
#include <vector>
#include "../library.h"
#include "state.h"

// Пошук плитками («бінарний пошук» за абеткою): 4–8 плиток на екрані (цифри й символи, A–Z, А…Я, далі
// дрібніше: «Ка–Ке»…), тап — усередину; коли книжок мало — список, тап по книжці — читати (з Calibre — докачати).
// Працює над поточною вкладкою бібліотеки (ВСІ, НА КАРТЦІ, НОВІ…), за назвою або за автором.

void ui_search_open(std::vector<BookInfo>& books, const std::vector<int>& filtered, bool byAuthor, const char* scope);
void ui_search_rebuild(const std::vector<int>& filtered);   // спільний список змінився (оновився перелік Calibre)
void ui_search_draw();
// Тап: STATE_SEARCH — лишаємось; STATE_LIBRARY — вийти; *openIndex >= 0 — відкрити books[*openIndex]
AppState ui_search_touch(int x, int y, int* openIndex);
bool ui_search_turn(int delta);       // кнопки: сторінка списку
bool ui_search_up();                  // на рівень вище; false — уже нагорі
void ui_search_set_message(const String& m);   // рядок над нижньою панеллю (помилка завантаження)
