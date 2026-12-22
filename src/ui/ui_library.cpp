#include "ui_library.h"
#include "ui_focus.h"
#include "ui_status.h"
#include "../display.h"
#include "../settings.h"
#include "../battery.h"
#include "../cover_renderer.h"
#include "../opds_store.h"
#include "../reader.h"
#include "config.h"
#include <algorithm>

// Layout constants (matching main.cpp)
static const int W = PORTRAIT_W;
static const int H = PORTRAIT_H;
static const int FONT_H = 50;  // UI font height (medium FiraSans advance_y)
static const int BOOK_ITEM_H = FONT_H * 2 + 12;  // title + info + padding

// Вкладки спільного списку (картка + Calibre): порядок на екрані → фільтр
static const char* filterNames[] = {"ВСІ", "НА КАРТЦІ", "НОВІ", "ЧИТАЮ", "ПРОЧИТ."};
static const LibraryFilter TAB_FILTER[] = {FILTER_ALL, FILTER_LOCAL, FILTER_NEW, FILTER_READING, FILTER_FINISHED};
static const int NUM_FILTERS = 5;
static const int FILTER_TAB_H = 44;
static const char* librarySortNames[] = {"Назва", "Автор", "Нещодавні", "Розмір"};
static const int SD_FMT_BTN_Y = PORTRAIT_H / 2 + 60, SD_FMT_BTN_H = 70;   // кнопка «Форматувати…»

extern BookReader reader;
bool library_open_entry(int bookIndex);   // main.cpp: відкрити (книжку з Calibre — докачати); true — читаємо

const char* ui_library_filter_name(int filter) {
    for (int i = 0; i < NUM_FILTERS; i++) if (TAB_FILTER[i] == filter) return filterNames[i];
    return "";
}

// Вкладки: ширина — за підписом (меншим шрифтом, якщо не влазять), решта місця — порівну
static int tabFont() {
    display_set_font_size(2);
    int sum = 0;
    for (int i = 0; i < NUM_FILTERS; i++) sum += display_text_width(filterNames[i]);
    if (sum + NUM_FILTERS * 16 <= W) return 2;
    display_set_font_size(1);
    return 1;
}
static int tabEdge(int i) {             // ліва межа i-ї вкладки (i = NUM_FILTERS — правий край); шрифт — tabFont()
    int tw[NUM_FILTERS], sum = 0;
    for (int k = 0; k < NUM_FILTERS; k++) { tw[k] = display_text_width(filterNames[k]); sum += tw[k]; }
    int pad = max(0, (W - sum) / NUM_FILTERS);
    int x = 0;
    for (int k = 0; k < i && k < NUM_FILTERS; k++) x += tw[k] + pad;
    return i >= NUM_FILTERS ? W : x;
}

static String cleanMetadataText(String text) {
    text.trim();
    String normalized = text;
    normalized.toLowerCase();
    if (normalized == "null" || normalized == "(null)" || normalized == "undefined" ||
        normalized == "unknown" || normalized == "n/a" || normalized == "none") {
        return "";
    }
    return text;
}

static int bookProgressPercent(const BookInfo& book) {
    if (book.remote) return library_percent(book);
    if (!book.hasProgress || book.totalChapters <= 0) return -1;

    int chapter = book.progressChapter;
    if (chapter < 0) chapter = 0;
    if (chapter >= book.totalChapters) chapter = book.totalChapters - 1;

    int pct = (chapter * 100) / max(1, book.totalChapters);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return pct;
}

static void wrapPosterTitle(const String& title, int maxWidth, int maxLines, std::vector<String>& lines) {
    lines.clear();
    String remaining = title;
    while (remaining.length() > 0 && (int)lines.size() < maxLines) {
        int len = 1;
        String candidate = remaining.substring(0, len);
        while (len < (int)remaining.length() && display_text_width(candidate.c_str()) < maxWidth) {
            len++;
            candidate = remaining.substring(0, len);
        }
        if (len >= (int)remaining.length()) {
            lines.push_back(remaining);
            break;
        }
        while (len > 1 && remaining.charAt(len - 1) != ' ') len--;
        if (len == 1) len = remaining.length();
        lines.push_back(remaining.substring(0, len));
        remaining = remaining.substring(len);
        while (remaining.length() > 0 && remaining.charAt(0) == ' ') {
            remaining = remaining.substring(1);
        }
    }
}

static void drawHeader(const char* title, bool showBattery = true) {
    display_draw_filled_rect(0, 0, W, HEADER_HEIGHT, 2);
    display_draw_text(MARGIN_X, HEADER_HEIGHT - 18, title, 15);

    char sortStr[32];
    snprintf(sortStr, sizeof(sortStr), "%s", librarySortNames[min((int)settings_get().librarySortOrder, 3)]);
    int sortW = display_text_width(sortStr);
    int sortX = (W - sortW) / 2;
    if (sortX > MARGIN_X + 120) {
        display_draw_text(sortX, HEADER_HEIGHT - 18, sortStr, 12);
    }

    if (showBattery) ui_status_draw(W - MARGIN_X, HEADER_HEIGHT - 18, true, 1, true);   // біля батареї — дні роботи

    display_draw_hline(0, HEADER_HEIGHT, W, 0);
}

// Плитка без обкладинки: смужка «КНИЖКА», назва посередині, унизу автор (або ім'я файлу,
// якщо автора немає) і відсоток прочитаного. Усе вкладається в ширину плитки за пікселями.
static String fitWidth(String t, int maxW) {
    while (t.length() > 3 && display_text_width(t.c_str()) > maxW) t = text_shorten(t);
    return t;
}

static void drawPosterTextTile(const BookInfo& book, int x, int y, int w, int h) {
    display_draw_filled_rect(x, y, w, h, 15);
    display_draw_rect(x, y, w, h, 8);

    display_set_font_size(1);
    display_draw_filled_rect(x + 10, y + 10, w - 20, 32, 13);
    const char* band = book.remote ? "У CALIBRE" : "КНИЖКА";
    display_draw_text(x + (w - display_text_width(band)) / 2, y + 34, band, 6);

    // низ плитки: рядок автора й рядок відсотка
    String bottom = book.author;
    if (bottom.length() == 0) {
        bottom = book.filepath;
        int ls = bottom.lastIndexOf('/');
        if (ls >= 0) bottom = bottom.substring(ls + 1);
    }
    bottom = fitWidth(bottom, w - 24);
    const int bottomY = y + h - 46;
    display_draw_text(x + (w - display_text_width(bottom.c_str())) / 2, bottomY, bottom.c_str(), 6);
    if (library_percent(book) >= 0) {
        int pct = library_percent(book);
        char pctStr[10];
        snprintf(pctStr, sizeof(pctStr), "%d%%", pct);
        display_draw_text(x + 14, y + h - 14, pctStr, 4);
    }

    // назва — посередині між смужкою й автором
    display_set_font_size(2);
    std::vector<String> titleLines;
    wrapPosterTitle(book.title, w - 24, 3, titleLines);
    const int lineStep = 40;
    const int areaTop = y + 50, areaBottom = bottomY - 34;
    int total = (int)titleLines.size() * lineStep;
    int ty = areaTop + max(0, (areaBottom - areaTop - total) / 2) + 30;   // +30 — від верху рядка до базової лінії
    for (const auto& line : titleLines) {
        String l = fitWidth(line, w - 24);
        display_draw_text(x + (w - display_text_width(l.c_str())) / 2, ty, l.c_str(), 0);
        ty += lineStep;
    }
}

static void drawPosterNoCoverTile(const BookInfo& book, int x, int y, int w, int h) {
    drawPosterTextTile(book, x, y, w, h);
}

static void drawDefaultPoster(BookInfo& book, int x, int y, int w, int h) {
    if (settings_get().posterShowCovers) {
        if (book.posterCoverFailed) {
            drawPosterNoCoverTile(book, x, y, w, h);
            return;
        }

        if (cover_can_render_poster(book) && cover_render_poster(book, x, y, w, h)) {
            return;
        }

        if (book.hasCover && book.coverPath.length() > 0) {
            book.posterCoverFailed = true;
            Serial.printf("Poster fallback: %s will use covers-off rendering (cover unavailable or failed: %s)\n",
                          book.filepath.c_str(), book.coverPath.c_str());
        }
        drawPosterNoCoverTile(book, x, y, w, h);
        return;
    }

    drawPosterTextTile(book, x, y, w, h);
}

static void drawFilterTabs(int activeFilter) {
    int tabY = HEADER_HEIGHT;
    display_draw_filled_rect(0, tabY, W, FILTER_TAB_H, 14);
    tabFont();
    for (int i = 0; i < NUM_FILTERS; i++) {
        int tx = tabEdge(i), tabW = tabEdge(i + 1) - tx;
        bool active = TAB_FILTER[i] == activeFilter;
        if (active) {
            display_draw_filled_rect(tx + 2, tabY + 2, tabW - 4, FILTER_TAB_H - 4, 15);
            display_draw_hline(tx + 2, tabY + FILTER_TAB_H - 2, tabW - 4, 0);
        }
        int tw = display_text_width(filterNames[i]);
        display_draw_text(tx + (tabW - tw) / 2, tabY + FILTER_TAB_H - 10, filterNames[i], active ? 0 : 6);
    }
    display_set_font_size(2);
    display_draw_hline(0, tabY + FILTER_TAB_H, W, 10);
}

// Нижня смуга з трьох кнопок: ширина кожної — за підписом, решта місця ділиться порівну.
static const int NFOOT = 4;
static const char* FOOTER_LABELS[NFOOT] = {"Пошук", "Каталог", "Налаштування", "?"};
static int footerEdge(int i) {          // ліва межа i-ї кнопки (i=NFOOT — правий край)
    int tw[NFOOT], sum = 0;
    for (int k = 0; k < NFOOT; k++) { tw[k] = display_text_width(FOOTER_LABELS[k]); sum += tw[k]; }
    int pad = max(0, (W - sum) / NFOOT);
    int x = 0;
    for (int k = 0; k < i && k < NFOOT; k++) x += tw[k] + pad;
    return i >= NFOOT ? W : x;
}

static void drawBottomBar3() {
    display_set_font_size(2);
    int barY = H - FOOTER_HEIGHT;
    display_draw_filled_rect(0, barY, W, FOOTER_HEIGHT, 13);
    display_draw_hline(0, barY, W, 8);
    for (int i = 0; i < NFOOT; i++) {
        int x0 = footerEdge(i), x1 = footerEdge(i + 1);
        if (i > 0) display_draw_filled_rect(x0 - 1, barY + 4, 2, FOOTER_HEIGHT - 8, 8);
        int tw = display_text_width(FOOTER_LABELS[i]);
        display_draw_text((x0 + x1 - tw) / 2, barY + FOOTER_HEIGHT - 12, FOOTER_LABELS[i], 3);
    }
}

// Верх списку книжок (під смугою «Продовжити», якщо вона є) — однаково для малювання, дотиків і гортання
int ui_library_list_top(const std::vector<BookInfo>& books, int filter) {
    int y = HEADER_HEIGHT + FILTER_TAB_H + MARGIN_Y;
    if (library_find_current_book(books) >= 0 && (filter == FILTER_ALL || filter == FILTER_LOCAL))
        y += FONT_H + 16 + MARGIN_Y + 16;
    return y;
}

// Скільки книжок на сторінці (список чи обкладинки по дві)
int ui_library_per_page(const std::vector<BookInfo>& books, int filter) {
    int top = ui_library_list_top(books, filter);
    if (settings_get().libraryViewMode == 1) return max(1, (H - top - FOOTER_HEIGHT - MARGIN_Y) / (310 + 14)) * 2;
    return max(1, (H - top - FOOTER_HEIGHT - MARGIN_Y) / BOOK_ITEM_H);
}

void ui_library_draw(
    std::vector<BookInfo>& books,
    int& scroll,
    int filter,
    const std::vector<int>& filteredIndices,
    bool& firstDraw
) {
    display_set_font_size(2);
    display_fill_screen(15);
    drawHeader("Бібліотека");
    drawFilterTabs(filter);

    const Settings& s = settings_get();
    const auto& visibleIdx = filteredIndices;
    int numVisible = (int)visibleIdx.size();
    focus_context(filter * 16 + s.libraryViewMode);   // інша вкладка чи вигляд — позначка на першому елементі

    if (books.empty() && !library_sd_mounted()) {      // картка не прочиталась — main пробує ще раз кожні 3 с
        SdStatus st = library_sd_status();
        const char* l1 = st == SD_STATUS_NO_CARD ? "SD-картку не знайдено"
                       : st == SD_STATUS_NO_FS   ? "Картка без файлової системи"
                       :                           "SD-картка не читається";
        const char* l2 = st == SD_STATUS_NO_CARD ? "Вставте картку."
                       : st == SD_STATUS_NO_FS   ? "Нова, exFAT або пошкоджена."
                       :                           "Перевірте, чи вставлена картка.";
        int cy = H / 2 - 60;
        display_draw_text((W - display_text_width(l1)) / 2, cy, l1, 0);
        cy += FONT_H + 4;
        display_draw_text((W - display_text_width(l2)) / 2, cy, l2, 6);
        cy += FONT_H + 4;
        if (st == SD_STATUS_NO_FS) {
            const char* b = "Форматувати…";
            int bw = display_text_width(b) + 60;
            display_draw_rect((W - bw) / 2, SD_FMT_BTN_Y, bw, SD_FMT_BTN_H, 0);
            display_draw_rect((W - bw) / 2 + 1, SD_FMT_BTN_Y + 1, bw - 2, SD_FMT_BTN_H - 2, 0);
            display_draw_text((W - display_text_width(b)) / 2, SD_FMT_BTN_Y + SD_FMT_BTN_H / 2 + 12, b, 0);
            focus_add((W - bw) / 2, SD_FMT_BTN_Y, bw, SD_FMT_BTN_H, 0x500);
        } else {
            const char* l3 = "Пробую ще раз сама…";
            display_draw_text((W - display_text_width(l3)) / 2, cy, l3, 6);
        }
    } else if (books.empty()) {
        int cy = H / 2 - 60;
        const char* line1 = "Книжок немає";
        int w1 = display_text_width(line1);
        display_draw_text((W - w1) / 2, cy, line1, 0);

        cy += FONT_H + 10;
        const char* line2 = "Покладіть файли .epub";
        int w2 = display_text_width(line2);
        display_draw_text((W - w2) / 2, cy, line2, 6);

        cy += FONT_H + 4;
        const char* line3 = "у /books/ на SD-картці";
        int w3 = display_text_width(line3);
        display_draw_text((W - w3) / 2, cy, line3, 6);

        cy += FONT_H + 4;
        const char* line4 = "або Налаштування > Wi-Fi";
        int w4 = display_text_width(line4);
        display_draw_text((W - w4) / 2, cy, line4, 6);
    } else if (numVisible == 0) {
        int cy = H / 2 - 20;
        const char* msg = "У цьому списку книжок немає";
        int mw = display_text_width(msg);
        display_draw_text((W - mw) / 2, cy, msg, 6);
    } else if (s.libraryViewMode == 1) {
        int y = HEADER_HEIGHT + FILTER_TAB_H + MARGIN_Y;

        int currentIdx = library_find_current_book(books);
        if (currentIdx >= 0 && (filter == FILTER_ALL || filter == FILTER_LOCAL)) {
            int bannerH = FONT_H + 16;
            int bannerY = y + bannerH / 2 + 2;  // Vertically centered baseline
            display_draw_filled_rect(0, y, W, bannerH, 14);
            display_draw_text(MARGIN_X, bannerY, "Продовжити:", 4);

            String contTitle = books[currentIdx].title;
            int labelW = display_text_width("Продовжити: ");
            int maxTitleW = W - MARGIN_X * 2 - labelW;
            while (contTitle.length() > 3 && display_text_width(contTitle.c_str()) > maxTitleW) {
                contTitle = text_shorten(contTitle);
            }
            display_draw_text(MARGIN_X + labelW, bannerY, contTitle.c_str(), 0);
            display_draw_hline(0, y + bannerH, W, 10);
            focus_add(0, y, W, bannerH);
            y += bannerH + MARGIN_Y + 16;  // Extra padding before book grid
        }

        const int cols = 2;
        const int gap = 18;
        int posterW = (W - MARGIN_X * 2 - gap) / cols;
        int posterH = 310;
        int rowsVisible = max(1, (H - y - FOOTER_HEIGHT - MARGIN_Y) / (posterH + 14));
        int cardsPerPage = rowsVisible * cols;

        for (int vi = scroll; vi < numVisible && vi < scroll + cardsPerPage; vi++) {
            int bi = visibleIdx[vi];
            int rel = vi - scroll;
            int row = rel / cols;
            int col = rel % cols;
            int px = MARGIN_X + col * (posterW + gap);
            int py = y + row * (posterH + 14);
            drawDefaultPoster(books[bi], px, py, posterW, posterH);
            focus_add(px, py, posterW, posterH);
        }

        int itemsOnPage = min(numVisible - scroll, cardsPerPage);
        int rowsOnPage = (itemsOnPage + cols - 1) / cols;
        int contentBottom = y + (rowsOnPage > 0 ? (rowsOnPage - 1) * (posterH + 14) + posterH : y);
        int footerTop = H - FOOTER_HEIGHT;
        int pageInfoY = (contentBottom + footerTop) / 2 + FONT_H / 4;

        if (numVisible > cardsPerPage) {
            bool hasPrev = (scroll > 0);
            bool hasNext = (scroll + cardsPerPage < numVisible);

            if (hasPrev) display_draw_text(MARGIN_X, pageInfoY, "< Назад", 4);
            if (hasNext) {
                const char* nextLbl = "Далі >";
                int nw = display_text_width(nextLbl);
                display_draw_text(W - MARGIN_X - nw, pageInfoY, nextLbl, 4);
            }
            focus_group(1);
            if (hasPrev) focus_add_at(0, pageInfoY - FONT_H + 8, MARGIN_X + display_text_width("< Назад") + 8, FONT_H,
                                      MARGIN_X + 20, pageInfoY - 10, 0x100);
            if (hasNext) focus_add_at(W - MARGIN_X - display_text_width("Далі >") - 30, pageInfoY - FONT_H + 8,
                                      display_text_width("Далі >") + 30, FONT_H, W - MARGIN_X - 20, pageInfoY - 10, 0x101);

            int totalPages = (numVisible + cardsPerPage - 1) / cardsPerPage;
            int curPage = scroll / max(1, cardsPerPage) + 1;
            char pageStr[32];
            snprintf(pageStr, sizeof(pageStr), "%d / %d", curPage, totalPages);
            int pw = display_text_width(pageStr);
            display_draw_text((W - pw) / 2, pageInfoY, pageStr, 4);
        }
    } else {
        int y = HEADER_HEIGHT + FILTER_TAB_H + MARGIN_Y;

        int currentIdx = library_find_current_book(books);
        if (currentIdx >= 0 && (filter == FILTER_ALL || filter == FILTER_LOCAL)) {
            int bannerH = FONT_H + 16;
            int bannerY = y + bannerH / 2 + 2;  // Vertically centered baseline
            display_draw_filled_rect(0, y, W, bannerH, 14);
            display_draw_text(MARGIN_X, bannerY, "Продовжити:", 4);

            String contTitle = books[currentIdx].title;
            int labelW = display_text_width("Продовжити: ");
            int maxTitleW = W - MARGIN_X * 2 - labelW;
            while (contTitle.length() > 3 && display_text_width(contTitle.c_str()) > maxTitleW) {
                contTitle = text_shorten(contTitle);
            }
            display_draw_text(MARGIN_X + labelW, bannerY, contTitle.c_str(), 0);
            display_draw_hline(0, y + bannerH, W, 10);
            focus_add(0, y, W, bannerH);
            y += bannerH + MARGIN_Y + 16;  // Extra padding before book list
        }

        int maxVis = max(1, (H - y - FOOTER_HEIGHT - MARGIN_Y) / BOOK_ITEM_H);
        const int rowX = MARGIN_X;
        const int rowW = W - MARGIN_X * 2;
        const int titleBaselineY = 34;
        const int metaBaselineY = 82;
        const int progressBoxW = 72;

        for (int vi = scroll; vi < numVisible && vi < scroll + maxVis; vi++) {
            int bi = visibleIdx[vi];
            const BookInfo& book = books[bi];
            int itemY = y + (vi - scroll) * BOOK_ITEM_H;

            if (vi > scroll) {
                display_draw_hline(rowX, itemY - 6, rowW, 12);
            }

            int pct = bookProgressPercent(book);
            int titleMaxW = rowW - 24;
            if (pct >= 0) titleMaxW -= progressBoxW;

            String title = book.title;
            title.trim();
            if (title.length() == 0) title = book.filepath;
            while (title.length() > 3 && display_text_width(title.c_str()) > titleMaxW) {
                title = text_shorten(title);
            }
            display_draw_text(rowX + 10, itemY + titleBaselineY, title.c_str(), 0);

            if (pct >= 0) {
                char pctStr[10];
                snprintf(pctStr, sizeof(pctStr), "%d%%", pct);
                int pw = display_text_width(pctStr);
                display_draw_text(rowX + rowW - pw - 10, itemY + titleBaselineY, pctStr, 4);
            }

            String info = cleanMetadataText(book.author);
            if (info.length() == 0 && book.totalChapters > 0) {
                info = String(book.totalChapters) + (book.totalChapters == 1 ? " розділ" : " розд.");
            }
            if (info.length() == 0 && book.fileSize > 0) {
                info = String((int)((book.fileSize + 1023) / 1024)) + " КБ";
            }
            int metaMaxW = rowW - 20;
            while (info.length() > 3 && display_text_width(info.c_str()) > metaMaxW) {
                info = text_shorten(info);
            }
            if (book.remote) info += info.length() ? " · у Calibre" : "у Calibre";
            while (info.length() > 3 && display_text_width(info.c_str()) > metaMaxW) info = text_shorten(info);
            if (info.length() > 0) display_draw_text(rowX + 10, itemY + metaBaselineY, info.c_str(), 8);
            focus_add(rowX - MARGIN_X, itemY - 4, rowW + MARGIN_X, BOOK_ITEM_H - 8);
        }

        int contentBottom = y + min(numVisible - scroll, maxVis) * BOOK_ITEM_H;
        int pageControlY = (contentBottom + (H - FOOTER_HEIGHT)) / 2 - FONT_H / 2;

        if (numVisible > maxVis) {
            bool hasPrev = (scroll > 0);
            bool hasNext = (scroll + maxVis < numVisible);

            if (hasPrev) display_draw_text(MARGIN_X, pageControlY, "< Назад", 4);
            if (hasNext) {
                const char* nextLbl = "Далі >";
                int nw = display_text_width(nextLbl);
                display_draw_text(W - MARGIN_X - nw, pageControlY, nextLbl, 4);
            }
            focus_group(1);
            if (hasPrev) focus_add_at(0, pageControlY - FONT_H + 8, MARGIN_X + display_text_width("< Назад") + 8, FONT_H,
                                      MARGIN_X + 20, pageControlY + 6, 0x100);
            if (hasNext) focus_add_at(W - MARGIN_X - display_text_width("Далі >") - 30, pageControlY - FONT_H + 8,
                                      display_text_width("Далі >") + 30, FONT_H, W - MARGIN_X - 20, pageControlY + 6, 0x101);

            int totalPages = (numVisible + maxVis - 1) / maxVis;
            int curPage = scroll / max(1, maxVis) + 1;
            char pageStr[32];
            snprintf(pageStr, sizeof(pageStr), "%d / %d", curPage, totalPages);
            int pw = display_text_width(pageStr);
            display_draw_text((W - pw) / 2, pageControlY, pageStr, 4);
        }
    }

    drawBottomBar3();
    focus_group(2);
    for (int i = 0; i < NFOOT; i++) {                  // кнопки: нижня смуга, тоді сортування в заголовку й вкладки
        int x0 = footerEdge(i), x1 = footerEdge(i + 1);
        focus_add(x0, H - FOOTER_HEIGHT, x1 - x0, FOOTER_HEIGHT, 0x200 + i);
    }
    focus_group(3);
    focus_add(0, 0, W, HEADER_HEIGHT, 0x300);
    tabFont();
    focus_group(4);
    for (int i = 0; i < NUM_FILTERS; i++) focus_add(tabEdge(i), HEADER_HEIGHT, tabEdge(i + 1) - tabEdge(i), FILTER_TAB_H, 0x400 + i);
    display_set_font_size(2);

    // Pre-cache next page covers in poster view mode
    if (settings_get().libraryViewMode == 1 && !books.empty()) {
        const int cols = 2;
        const int gap = 18;
        int posterH = 310;
        int posterW = (W - MARGIN_X * 2 - gap) / cols;
        int rowsVisible = max(1, (H - HEADER_HEIGHT - FILTER_TAB_H - FOOTER_HEIGHT - MARGIN_Y) / (posterH + 14));
        int cardsPerPage = rowsVisible * cols;
        cover_precache_page(books, filteredIndices, scroll, cardsPerPage);
    }

    if (firstDraw) {
        firstDraw = false;
        display_update();
    } else {
        display_update_medium();
    }
}

AppState ui_library_touch(
    int x, int y,
    std::vector<BookInfo>& books,
    int& scroll,
    int& filter,
    std::vector<int>& filteredIndices
) {
    if (books.empty() && library_sd_status() == SD_STATUS_NO_FS &&
        y >= SD_FMT_BTN_Y - 10 && y <= SD_FMT_BTN_Y + SD_FMT_BTN_H + 10) {
        return STATE_SD_FORMAT;
    }

    if (y > H - FOOTER_HEIGHT) {
        display_set_font_size(2);          // межі кнопок рахуються тим самим шрифтом, що й малювались
        if (x < footerEdge(1)) return STATE_SEARCH;
        if (x < footerEdge(2)) {
            opds_store_init();
            return STATE_OPDS_BROWSE;
        }
        if (x >= footerEdge(3)) return STATE_HELP;
        return STATE_SETTINGS;
    }

    if (y < HEADER_HEIGHT) {
        Settings& s = settings_get();
        s.librarySortOrder = (s.librarySortOrder + 1) % 4;
        library_sort(books);
        filteredIndices = library_filter(books, (LibraryFilter)filter);
        scroll = 0;
        settings_save();
        return STATE_LIBRARY;
    }

    if (y >= HEADER_HEIGHT && y < HEADER_HEIGHT + FILTER_TAB_H) {
        tabFont();
        int pos = 0;
        while (pos < NUM_FILTERS - 1 && x >= tabEdge(pos + 1)) pos++;
        display_set_font_size(2);
        int newFilter = TAB_FILTER[pos];
        if (newFilter != filter) {
            filter = newFilter;
            scroll = 0;
            filteredIndices = library_filter(books, (LibraryFilter)filter);
        }
        return STATE_LIBRARY;
    }

    if (books.empty() || filteredIndices.empty()) return STATE_LIBRARY;

    const Settings& s = settings_get();
    int numVisible = (int)filteredIndices.size();

    int currentIdx = library_find_current_book(books);
    int listStartY = HEADER_HEIGHT + FILTER_TAB_H + MARGIN_Y;

    if (currentIdx >= 0 && (filter == FILTER_ALL || filter == FILTER_LOCAL)) {
        int bannerBottom = ui_library_list_top(books, filter);   // як у малюванні (було на 16 px вище — «Далі >» влучало в книжку)
        if (y > listStartY && y < bannerBottom) {
            Serial.printf("Continue reading: %s\n", books[currentIdx].filepath.c_str());
            return library_open_entry(currentIdx) ? STATE_READER : STATE_LIBRARY;
        }
        listStartY = bannerBottom;
    }

    if (s.libraryViewMode == 1) {
        const int cols = 2;
        const int gap = 18;
        int posterW = (W - MARGIN_X * 2 - gap) / cols;
        int posterH = 310;
        int rowsVisible = max(1, (H - listStartY - FOOTER_HEIGHT - MARGIN_Y) / (posterH + 14));
        int cardsPerPage = rowsVisible * cols;

        if (y > listStartY) {
            int relY = y - listStartY;
            int row = relY / (posterH + 14);
            int rowOffset = relY % (posterH + 14);
            if (row < rowsVisible && rowOffset < posterH) {
                for (int col = 0; col < cols; col++) {
                    int px = MARGIN_X + col * (posterW + gap);
                    if (x >= px && x < px + posterW) {
                        int vi = scroll + row * cols + col;
                        if (vi >= 0 && vi < numVisible && vi < scroll + cardsPerPage) {
                            int bi = filteredIndices[vi];
                            return library_open_entry(bi) ? STATE_READER : STATE_LIBRARY;
                        }
                    }
                }
            }
        }

        int itemsOnPage = min(numVisible - scroll, cardsPerPage);
        int rowsOnPage = (itemsOnPage + cols - 1) / cols;
        int contentBottom = listStartY + (rowsOnPage > 0 ? (rowsOnPage - 1) * (posterH + 14) + posterH : 0);
        int pageControlY = (contentBottom + (H - FOOTER_HEIGHT)) / 2 - FONT_H / 2;

        // Зона «< Назад» / «Далі >» — від низу обкладинок (pageControlY — базова лінія напису, літери вище за неї)
        if (numVisible > cardsPerPage && y >= max(contentBottom + 4, pageControlY - FONT_H - 8) && y <= H - FOOTER_HEIGHT) {
            if (x < W / 3 && scroll > 0) {
                scroll -= cardsPerPage;
                if (scroll < 0) scroll = 0;
            } else if (x > W * 2 / 3 && scroll + cardsPerPage < numVisible) {
                scroll += cardsPerPage;
                if (scroll >= numVisible) scroll = max(0, numVisible - cardsPerPage);
            }
        }
    } else {
        int maxVis = (H - listStartY - FOOTER_HEIGHT - MARGIN_Y) / BOOK_ITEM_H;

        int contentBottom = listStartY + min(numVisible - scroll, maxVis) * BOOK_ITEM_H;
        int pageControlY = (contentBottom + (H - FOOTER_HEIGHT)) / 2 - FONT_H / 2;

        // Зона «< Назад» / «Далі >» — від низу списку (pageControlY — базова лінія напису, літери вище за неї)
        if (numVisible > maxVis && y >= max(contentBottom, pageControlY - FONT_H - 8) && y <= H - FOOTER_HEIGHT) {
            if (x < W / 3 && scroll > 0) {
                scroll -= maxVis;
                if (scroll < 0) scroll = 0;
                return STATE_LIBRARY;
            } else if (x > W * 2 / 3 && scroll + maxVis < numVisible) {
                scroll += maxVis;
                if (scroll >= numVisible) scroll = max(0, numVisible - maxVis);
                return STATE_LIBRARY;
            }
        }

        if (y > listStartY) {
            int vi = scroll + (y - listStartY) / BOOK_ITEM_H;
            if (vi >= 0 && vi < numVisible && vi < scroll + maxVis) {
                int bi = filteredIndices[vi];
                if (library_open_entry(bi)) return STATE_READER;
            }
        }
    }

    return STATE_LIBRARY;
}
