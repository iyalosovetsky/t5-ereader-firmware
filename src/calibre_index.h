#pragma once
#include <Arduino.h>
#include <functional>
#include <vector>
#include "library.h"

// Перелік домашньої бібліотеки Calibre (calibre-reader /t5/index) на картці (/books/.calibre_index.json).
// Бібліотека плати — спільний список: книжки з картки + книжки з Calibre, яких на картці ще немає.

void calibre_index_load();                       // з картки (на старті, перед першим library_scan)
void calibre_index_merge(std::vector<BookInfo>& books);   // прибрати старі записи Calibre і додати з переліку
bool calibre_index_refresh(bool force = false);  // почати фонове оновлення (не частіше ніж раз на 10 хв)
bool calibre_index_poll(std::vector<BookInfo>& books);    // оновлення готове: true — перелік змінився (books злито)
uint32_t calibre_index_now();                    // час сервера при останньому оновленні (годинника на платі немає)
int calibre_index_count();

// Докачати книжку з Calibre на картку («/books/<id> Назва.epub»); onProgress — 0..100
// onProgress: 0..100 — завантаження; від'ємне (-1 - відсоток) — перевірка CRC записів книжки
bool calibre_download(const BookInfo& b, String& outPath, String& err, std::function<void(int)> onProgress);
