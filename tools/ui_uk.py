#!/usr/bin/env python3
"""Український інтерфейс: точні заміни рядків у лапках (журнал Serial і службові рядки не чіпаються).
Запускати один раз; повторний запуск нічого не змінить."""
import re, sys
T = {
 "src/ui/ui_library.cpp": {
  "ALL": "ВСІ", "NEW": "НОВІ", "READING": "ЧИТАЮ", "DONE": "ПРОЧИТ.",
  "Title": "Назва", "Author": "Автор", "Recent": "Нещодавні", "Size": "Розмір",
  "Sort: %s": "%s", "BOOK": "КНИЖКА", "Library": "Бібліотека", "No books found": "Книжок немає",
  "Place .epub files in": "Покладіть файли .epub", "/books/ on the SD card": "у /books/ на SD-картці",
  "or use Settings > Upload": "або Налаштування > Wi-Fi", "No books match filter": "У цьому списку книжок немає",
  "Continue Reading:": "Продовжити:", "Continue Reading: ": "Продовжити: ",
  "< Prev": "< Назад", "Next >": "Далі >", " chapter": " розділ", " chapters": " розд.", " KB": " КБ",
  "[ Store ]": "[ Каталог ]", "[ Settings ]": "[ Налаштування ]",
 },
 "src/ui/ui_reader.cpp": {
  "~%luh %lum": "~%lu год %lu хв", "~%lu min": "~%lu хв",
  "[Page content unavailable]": "[Сторінка недоступна]", "[image unavailable]": "[зображення недоступне]",
  "Ch %d/%d": "Розд. %d/%d", "Ch %d/%d  Pg %d/%d": "Розд. %d/%d  Стор. %d/%d",
  "Chapter: ": "Розділ: ", " remaining": " лишилось", "Book: ": "Книжка: ",
  "Back": "Назад", "Go to...": "Перейти…", "Table of Contents": "Зміст", "Bookmarks (%d)": "Закладки (%d)",
  "Settings": "Налаштування", "Library": "Бібліотека", "Tap outside to resume": "Торкніться поза меню",
  "This page is bookmarked": "Ця сторінка в закладках", "Percentage": "Відсоток", "Approximate page": "Приблизна сторінка",
  "[ Percent ]": "[ Відсоток ]", "[ Page ]": "[ Сторінка ]", "[ Jump ]": "[ Перейти ]",
  "[ Back to Reading ]": "[ До читання ]", "Chapter ": "Розділ ", "Section ": "Частина ",
  "Loading chapter...": "Завантажую розділ…", "Bookmarks": "Закладки", "No bookmarks yet": "Закладок ще немає",
  "Long-press center to add": "Довго тримайте центр, щоб додати", "< Prev": "< Назад", "Next >": "Далі >",
 },
 "src/ui/ui_settings.cpp": {
  "Compact": "Щільно", "Normal": "Звичайно", "Relaxed": "Вільно", "Spacious": "Просторо", "Extra": "Дуже вільно",
  "List": "Список", "Poster": "Обкладинки", "Title": "Назва", "Author": "Автор", "Recent": "Нещодавні", "Size": "Розмір",
  "Settings: Reading": "Налаштування: читання", "Settings: Device": "Налаштування: пристрій",
  "Font Size": "Розмір шрифту", "Font Family": "Шрифт", "< Serif >": "< З засічками >", "< Sans >": "< Без засічок >",
  "Line Spacing": "Інтервал", "The quick brown fox jumps over the lazy dog": "Їжак і ґанок — щастя є!",
  "Sleep Timeout": "Сон через", "< %dm >": "< %d хв >", "Sleep Now": "Заснути зараз", "[ Sleep ]": "[ Заснути ]",
  "Cleanup Refresh": "Повне оновлення", "< %d pg >": "< %d стор. >", "Page Numbers": "Номери сторінок",
  "[ ON ]": "[ УВІМК ]", "[ OFF ]": "[ ВИМК ]", "Library View": "Вигляд бібліотеки", "Library Sort": "Сортування",
  "WiFi Upload": "Завантаження Wi-Fi", "[ Open ]": "[ Відкрити ]", "Poster Covers": "Обкладинки", "WiFi SSID": "Мережа Wi-Fi",
  "Battery Display": "Заряд батареї", "Firmware Update": "Оновлення", "[ Check ]": "[ Перевірити ]",
  "Reading": "Читання", "< Reading": "< Читання", "Device >": "Пристрій >", "Device": "Пристрій",
  "[ Reset Defaults ]": "[ Скинути ]", "Firmware: %s": "Прошивка: %s", "Firmware: v%s": "Прошивка: v%s", "[ Back ]": "[ Назад ]",
 },
 "src/ui/ui_update.cpp": {
  "Firmware Update": "Оновлення прошивки", "Checking for updates...": "Перевіряю оновлення…", "[ Cancel ]": "[ Скасувати ]",
  "Tap to install": "Торкніться, щоб встановити", "[ Back ]": "[ Назад ]", "Up to date (v%s)": "Остання версія (v%s)",
  "Downloading update...": "Завантажую оновлення…", "Update complete!": "Оновлено!", "Restarting...": "Перезапуск…",
  "Update failed": "Не вдалося оновити", "WiFi connect failed": "Немає з'єднання з Wi-Fi", "Try again later": "Спробуйте пізніше",
  "WiFi Upload": "Завантаження Wi-Fi", "WiFi connected": "Wi-Fi під'єднано", "Scan to open upload page": "Скануйте, щоб відкрити сторінку",
  "WiFi Error": "Помилка Wi-Fi", "Check WiFi settings": "Перевірте налаштування Wi-Fi", "Connecting to WiFi": "Під'єднуюсь до Wi-Fi",
  "Starting WiFi...": "Вмикаю Wi-Fi…", "Tap anywhere to return": "Торкніться, щоб повернутись",
 },
 "src/main.cpp": {
  "Waking...": "Прокидаюсь…", "Starting up...": "Запуск…", "SD Card Error!": "Помилка SD-картки!",
  "Insert SD card and restart": "Вставте SD-картку й перезапустіть",
 },
 "src/opds_store.cpp": {
  "Adventure": "Пригоди", "Fantasy": "Фентезі", "Mystery": "Детективи", "Romance": "Романтика", "Sci-Fi": "Фантастика",
  "History": "Історія", "Poetry": "Поезія", "Children": "Дитячі", "Browse": "Огляд",
  "No server selected": "Сервер не вибрано", "Server URL not set": "Не задано адресу сервера", "Loading...": "Завантаження…",
  "WiFi failed": "Немає Wi-Fi", "No entries found": "Нічого не знайдено", "Book Store": "Каталог", "< Back": "< Назад",
  "[Genres]": "[Жанри]", "Genres": "Жанри", "Downloading...": "Завантажую…", "[ GET ]": "[ ВЗЯТИ ]", "ON DEV": "Є",
  "Next >": "Далі >", "Already on device": "Уже є на пристрої", "Downloaded: ": "Завантажено: ", "Error: ": "Помилка: ",
 },
 "src/sleep_image.cpp": {"Sweet dreams...": "Солодких снів…"},
 "src/reader.cpp": {
  "[Could not load chapter text]\\n\\nThe chapter may be too large.": "[Не вдалося завантажити розділ]\\n\\nМожливо, він завеликий.",
  "[No readable text in this section]": "[У цьому розділі немає тексту]", "[SD read error]": "[Помилка читання SD]",
  "\\n\\n[Section truncated for device stability]": "\\n\\n[Далі розділ обрізано]", "[Image]": "[Зображення]",
  "Ch ": "Розд. ", ", Pg ": ", стор. ", "Ch": "Розд. ", " Pg": ", стор. ",
 },
}
SKIP = re.compile(r'Serial\.|debug_trace|log_[ewid]\(|ESP_LOG|==|startsWith|indexOf|doc\[|obj\[|_prefs\.')
total = 0
for path, table in T.items():
    out, n = [], 0
    for line in open(path, encoding="utf-8"):
        if not SKIP.search(line) and not line.lstrip().startswith("//"):
            def rep(m):
                global total
                t = m.group(1)
                if t in table:
                    return '"' + table[t] + '"'
                return m.group(0)
            new = re.sub(r'"((?:[^"\\]|\\.)*)"', rep, line)
            n += new != line; line = new
        out.append(line)
    open(path, "w", encoding="utf-8").writelines(out)
    print(f"{path}: {n} рядків змінено"); total += n
print("разом", total)
