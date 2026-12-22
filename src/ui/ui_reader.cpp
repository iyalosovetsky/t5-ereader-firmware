#include "ui_reader.h"
#include "ui_focus.h"
#include "ui_status.h"
#include "../display.h"
#include "../settings.h"
#include "../battery.h"
#include "../inline_image.h"
#include "../debug_trace.h"
#include "../reader.h"
#include "../sync.h"
#include <SD.h>
#include "config.h"

// ─── Layout constants (matching main.cpp) ───────────────────────────
// Розмір екрана — логічний: книжкова 540×960 або альбомна 960×540 (налаштування «Читати»)
#define W (display_width())
#define H (display_height())
static const int FONT_H = 50;  // UI font height (medium FiraSans advance_y)

// Touch zones for reader (portrait)
#define TOUCH_LEFT  (W / 3)
#define TOUCH_RIGHT (W * 2 / 3)

// Menu/list item height
static const int MENU_ITEM_H = FONT_H + 24;

// Menu item Y positions for touch detection
static const int MENU_START_Y = 280;  // dropped ~8mm to avoid overlapping header
#define LIST_NAV_Y (H - FOOTER_HEIGHT - FONT_H - 8)

static bool s_gotoPercentMode = false;
static int s_gotoValue = 1;

static String formatRemainingTime(uint32_t ms) {
    if (ms == 0) return "";   // ще не знаємо темпу читання
    uint32_t minutes = (ms + 59999UL) / 60000UL;
    if (minutes < 1) minutes = 1;
    if (minutes >= 60) {
        uint32_t hours = minutes / 60;
        uint32_t mins = minutes % 60;
        char buf[24];
        snprintf(buf, sizeof(buf), "~%lu год %lu хв", (unsigned long)hours, (unsigned long)mins);
        return String(buf);
    }
    char buf[16];
    snprintf(buf, sizeof(buf), "~%lu хв", (unsigned long)minutes);
    return String(buf);
}

static void adjustGotoValue(BookReader& reader, int delta) {
    if (s_gotoPercentMode) {
        s_gotoValue += delta;
        if (s_gotoValue < 0) s_gotoValue = 0;
        if (s_gotoValue > 100) s_gotoValue = 100;
    } else {
        s_gotoValue += delta;
        int maxPage = reader.getApproxBookPageCount();
        if (s_gotoValue < 1) s_gotoValue = 1;
        if (s_gotoValue > maxPage) s_gotoValue = maxPage;
    }
}

// ─── Shared helpers (declared in main.cpp, linked) ──────────────────
static int s_headerRight = PORTRAIT_W - 30;   // правий край годинника в заголовку (за полями шрифту)
int ui_reader_header_right() { return s_headerRight; }

extern void drawHeader(const char* title, bool showBattery);
extern void drawBottomBar(const char* label);

// ─── Callbacks into main.cpp state ──────────────────────────────────
extern void setNeedsRedraw(bool val);

// ═══════════════════════════════════════════════════════════════════
// Reader screen
// ═══════════════════════════════════════════════════════════════════

void ui_reader_draw(BookReader& reader, ReaderRefreshState& refresh) {
    debug_trace_mark("ui_reader_draw:start", String(reader.getCurrentChapter()) + ":" + String(reader.getCurrentPage()));
    const Settings& s = settings_get();
    debug_trace_mark("ui_reader_draw:got_settings");
    int level = s.fontSizeLevel;
    if (level < 0) level = 0;
    if (level >= FONT_SIZE_LEVEL_COUNT) level = FONT_SIZE_LEVEL_COUNT - 1;
    display_set_font(level, s.serifFont);
    debug_trace_mark("ui_reader_draw:after_set_font", String(level));
    int marginX = FONT_MARGIN_X_VALUES[level];
    uint8_t spacingLevel = s.lineSpacingLevel;
    if (spacingLevel >= LINE_SPACING_LEVEL_COUNT) spacingLevel = 2;

    display_fill_screen(15);
    debug_trace_mark("ui_reader_draw:after_fill_screen");

    // Minimal header — anchored to HEADER_HEIGHT (без рамок — немає)
    if (!s.fullscreen) {
        int headerBaseline = HEADER_HEIGHT - 18;

        String title = reader.getTitle();
        // Truncate title by pixel width to fit with battery and bookmark indicator
        String headerStr;
        if (reader.isCurrentPageBookmarked()) {
            headerStr = "* ";
        }

        int maxTitleW = W - marginX * 2;
        maxTitleW -= ui_status_width(2) + 16;  // годинник і батарея праворуч
        if (headerStr.length() > 0) maxTitleW -= display_text_width(headerStr.c_str());

        while (title.length() > 3 &&
               display_text_width(title.c_str()) > maxTitleW) {
            title = text_shorten(title);
        }
        headerStr += title;

        display_draw_text(marginX, headerBaseline, headerStr.c_str(), 10);

        ui_status_draw(W - marginX, headerBaseline, false, 2);
        s_headerRight = W - marginX;

        display_draw_hline(marginX, HEADER_HEIGHT - 4, W - marginX * 2, 13);
    }
    debug_trace_mark("ui_reader_draw:after_header");

    // Page text — body top must be below header divider + font ascender.
    // Use the active reader font metrics here, not the fixed UI font height,
    // or pagination and on-screen drawing drift apart and body text can spill
    // into the footer/progress bar.
    const auto& lines = reader.getPageLines();
    debug_trace_mark("ui_reader_draw:got_lines", String(lines.size()));
    int bodyTop = s.fullscreen ? FULLSCREEN_STRIP + MARGIN_Y : HEADER_HEIGHT + MARGIN_Y;  // top edge of body area
    int fontAscender = display_font_ascender();
    int bodyFontH = display_font_height();
    int lineHeight = (bodyFontH * LINE_SPACING_PCT[spacingLevel] + 99) / 100;
    if (lineHeight < bodyFontH) lineHeight = bodyFontH;
    int lineSpacing = lineHeight - bodyFontH;
    int lineH = bodyFontH + lineSpacing;
    int y = bodyTop + fontAscender;  // first baseline
    int bodyBottom = s.fullscreen ? H - 2 : H - FOOTER_HEIGHT - 2;  // minimal guard above the footer area

    if (lines.empty()) {
        display_draw_text(marginX, y, "[Сторінка недоступна]", 6);
    } else {
        for (size_t i = 0; i < lines.size(); i++) {
            const auto& line = lines[i];
            if (y > bodyBottom) break;

            if (inline_image_is_marker(line)) {
                String imgPath;
                int imgW = 0, imgH = 0, imgLines = 1;
                if (inline_image_parse_enriched(line, imgPath, imgW, imgH, imgLines)) {
                    imgLines = max(1, imgLines);
                    int safeW = max(1, min(imgW, W - marginX * 2));
                    int safeH = max(1, min(imgH, bodyBottom - (y - fontAscender)));
                    int imgX = marginX + (W - marginX * 2 - safeW) / 2;
                    int imgY = y - fontAscender;
                    debug_trace_mark("ui_reader_draw:inline_image_render", imgPath);
                    if (!inline_image_render(imgPath, imgX, imgY, imgW, imgH)) {
                        debug_trace_mark("ui_reader_draw:inline_image_render_failed", imgPath);
                        display_draw_rect(imgX, imgY, safeW, min(safeH, lineH), 10);
                        display_draw_text(marginX, y, "[зображення недоступне]", 8);
                    }
                    y += max(lineH, imgLines * lineH);
                    while (i + 1 < lines.size() && inline_image_is_continuation(lines[i + 1])) i++;
                } else {
                    display_draw_text(marginX, y, "[зображення недоступне]", 8);
                    y += lineH;
                }
            } else if (inline_image_is_continuation(line)) {
                // Continuation markers reserve wrapped image height and are
                // skipped after the image marker renders. If one is stranded,
                // advance one line so malformed caches remain navigable.
                y += lineH;
            } else {
                display_draw_text(marginX, y, line.c_str(), 0);
                y += lineH;
            }
        }
    }
    debug_trace_mark("ui_reader_draw:after_body");

    // Без рамок: лише значок батареї в правому верхньому куті, де стояла батарея в заголовку (без відсотків і годинника)
    if (s.fullscreen) {
        const int bw = 24, bh = 11;
        int bx = W - marginX - bw - 3, by = 6;
        int pct = battery_shown_percent();
        if (pct < 0) pct = 50;                          // заряджається, а з якого заряду — невідомо
        display_draw_rect(bx, by, bw, bh, 6);
        display_draw_filled_rect(bx + bw, by + 3, 3, bh - 6, 6);
        int fill = (bw - 4) * constrain(pct, 0, 100) / 100;
        if (fill > 0) display_draw_filled_rect(bx + 2, by + 2, fill, bh - 4, 6);
    }

    // Progress bar
    int barY = H - FOOTER_HEIGHT;
    if (!s.fullscreen) {
    int totalPages = reader.getTotalPages();
    int curPage = reader.getCurrentPage();
    float progress = (totalPages > 1) ? (float)curPage / (totalPages - 1) : 1.0f;
    int barW = W - marginX * 2;
    int filledW = (int)(barW * progress);

    display_draw_filled_rect(marginX, barY, barW, PROGRESS_BAR_H, 12);
    if (filledW > 0)
        display_draw_filled_rect(marginX, barY, filledW, PROGRESS_BAR_H, 0);

    // Footer text
    if (s.showPageNumbers) {
        int footY = barY + PROGRESS_BAR_H + FONT_H - 6;
        char chInfo[32];
        snprintf(chInfo, sizeof(chInfo), "Розд. %d/%d",
                 reader.getCurrentChapter() + 1, reader.getTotalChapters());
        display_draw_text(marginX, footY, chInfo, 8);
        int leftEnd = marginX + display_text_width(chInfo);

        char pgInfo[32];
        snprintf(pgInfo, sizeof(pgInfo), "%d / %d", curPage + 1, totalPages);
        int pw = display_text_width(pgInfo);
        display_draw_text(W - marginX - pw, footY, pgInfo, 8);

        // відсоток книжки — посередині між написами; великий шрифт і «Розд. 14/26» — не влазить, то без нього
        char pctStr[8];
        snprintf(pctStr, sizeof(pctStr), "%d%%", reader.getApproxBookPercent());
        int pctW = display_text_width(pctStr);
        int gap = (W - marginX - pw) - leftEnd;
        if (gap >= pctW + 24) display_draw_text(leftEnd + (gap - pctW) / 2, footY, pctStr, 6);
    }
    }   // !fullscreen
    debug_trace_mark("ui_reader_draw:after_footer");

    // Reader uses a CrossPoint-style hybrid: fast localized cleanup for the
    // reading body on ordinary page turns, with periodic stronger body-only
    // cleanup to keep ghosting from accumulating.
    debug_trace_mark("ui_reader_draw:before_refresh");
    if (refresh.forceFullRefresh) {
        // Full refresh to cleanly replace sleep image on wake resume
        display_update();
        refresh.forceFullRefresh = false;
        refresh.pageTurnsSinceFull = 0;
    } else if (refresh.fastRefresh) {
        int refreshInterval = settings_get().refreshEveryPages;
        if (refreshInterval < 1) refreshInterval = 4;
        bool strongCleanup = (refresh.pageTurnsSinceFull + 1 >= refreshInterval);

        if (strongCleanup) {
            display_update_medium();
            refresh.pageTurnsSinceFull = 0;
        } else {
            display_update_fast();
            refresh.pageTurnsSinceFull++;
        }
    } else if (refresh.chapterJump) {
        display_update_fast();
        refresh.pageTurnsSinceFull = 0;
        refresh.chapterJump = false;
    } else {
        display_update_fast();
        refresh.pageTurnsSinceFull = 0;
    }
    setNeedsRedraw(false);
    debug_trace_mark("ui_reader_draw:done");
}

// ═══════════════════════════════════════════════════════════════════
// Reader touch
// ═══════════════════════════════════════════════════════════════════

// Геометрія сторінки змінилась (поворот, без рамок): розкласти наново й лишитись на сторінці з тим самим текстом
static void relayoutKeepingPage(BookReader& reader, ReaderRefreshState& refresh) {
    settings_save();
    int ch = reader.getCurrentChapter(), pg = reader.getCurrentPage();
    String top = reader.pageQuote();
    reader.recalculateLayout();
    reader.jumpToChapter(ch);
    reader.restorePage(pg);
    if (!reader.pageStartsWith(top)) reader.restoreByQuote(top);
    refresh.fastRefresh = false;
    refresh.chapterJump = true;               // інша геометрія — повне оновлення панелі
    setNeedsRedraw(true);
}

// Зона «без рамок»: нижня смуга посередині (книжкова — 120 px, альбомна — 100 px)
static bool inFullscreenZone(int x, int y) {
    return x >= TOUCH_LEFT && x <= TOUCH_RIGHT && y >= H - max(100, H / 8);
}

// Повернути: книжкова ↔ альбомна (та з двох, що вмикали востаннє); сторінка — за текстом
static void toggleOrientation(BookReader& reader, ReaderRefreshState& refresh) {
    Settings& st = settings_get();
    if (st.readerOrientation) { st.lastLandscape = st.readerOrientation; st.readerOrientation = 0; }
    else st.readerOrientation = st.lastLandscape ? st.lastLandscape : 1;
    Serial.printf("READER: поворот → %d\n", st.readerOrientation);
    relayoutKeepingPage(reader, refresh);
}

// Зона «Повернути»: верхня смуга посередині, такої ж висоти
static bool inRotateZone(int x, int y) {
    return x >= TOUCH_LEFT && x <= TOUCH_RIGHT && y < max(100, H / 8);
}

AppState ui_reader_touch(int x, int y, bool isLongPress,
                         BookReader& reader, ReaderRefreshState& refresh) {
    // Тап унизу посередині — сховати / повернути заголовок і нижній рядок (більше тексту на сторінці)
    if (!isLongPress && inFullscreenZone(x, y)) {
        Settings& st = settings_get();
        st.fullscreen = !st.fullscreen;
        relayoutKeepingPage(reader, refresh);
        return STATE_READER;
    }

    // Тап угорі посередині — повернути книжкова ↔ альбомна
    if (!isLongPress && inRotateZone(x, y)) {
        toggleOrientation(reader, refresh);
        return STATE_READER;
    }

    // Long-press center zone → add bookmark
    if (isLongPress && x >= TOUCH_LEFT && x <= TOUCH_RIGHT) {
        reader.addBookmark();
        refresh.fastRefresh = false;
        setNeedsRedraw(true);
        return STATE_READER;
    }

    // Left zone → prev page
    if (x < TOUCH_LEFT) {
        if (reader.prevPage()) {
            // Use medium refresh for chapter transitions (heavier processing)
            refresh.fastRefresh = !reader.didChapterChange();
            if (reader.didChapterChange()) refresh.chapterJump = true;
            setNeedsRedraw(true);
        }
        return STATE_READER;
    }

    // Right zone → next page
    if (x > TOUCH_RIGHT) {
        if (reader.nextPage()) {
            refresh.fastRefresh = !reader.didChapterChange();
            if (reader.didChapterChange()) refresh.chapterJump = true;
            setNeedsRedraw(true);
        }
        return STATE_READER;
    }

    // Center short tap → show menu
    refresh.fastRefresh = false;
    setNeedsRedraw(true);
    return STATE_MENU;
}

// ═══════════════════════════════════════════════════════════════════
// Menu overlay
// ═══════════════════════════════════════════════════════════════════

// Де стоїть i-й пункт меню: x — лівий край комірки (текст із відступом 30), y — базова лінія, cw — ширина комірки
static void menuItemPos(int i, int& x, int& y, int& cw) {
    int cols = W > H ? 3 : 1;
    cw = (W - MARGIN_X * 2) / cols;
    x = MARGIN_X + (i % cols) * cw;
    y = MENU_START_Y + 40 + (i / cols) * MENU_ITEM_H;
}

// Коротко про файл книжки: формат, розмір, звідки (номер у Calibre) і відколи на картці. Рахується раз на книжку.
static String fileInfoLine(const String& path) {
    static String forPath, line;
    if (path == forPath) return line;
    forPath = path;
    line = "";
    int dot = path.lastIndexOf('.');
    String ext = dot >= 0 ? path.substring(dot + 1) : String("");
    ext.toUpperCase();
    if (ext.length()) line = ext;
    File f = SD.open(path, FILE_READ);
    if (f) {
        size_t sz = f.size();
        time_t mt = f.getLastWrite();
        f.close();
        char b[24];
        if (sz >= 1024 * 1024) snprintf(b, sizeof b, "%.1f МБ", sz / 1048576.0f);
        else snprintf(b, sizeof b, "%u КБ", (unsigned)((sz + 1023) / 1024));
        for (char* c = b; *c; c++) if (*c == '.') *c = ',';
        line += String(line.length() ? " · " : "") + b;
        int id = sync_book_id(path);
        if (id > 0) line += String(" · Calibre №") + id;
        struct tm t;
        localtime_r(&mt, &t);
        if (t.tm_year + 1900 >= 2024) {                // коли книжка з'явилась на картці (останній запис файлу)
            snprintf(b, sizeof b, "%02d.%02d.%04d", t.tm_mday, t.tm_mon + 1, t.tm_year + 1900);
            line += String(" · з ") + b;
        }
    }
    return line;
}

void ui_reader_menu_draw(BookReader& reader) {
    display_fill_screen(15);

    {   // угорі дрібно — про файл
        display_push_font();
        display_set_font_size(1);
        String fi = fileInfoLine(reader.getFilepath());
        while (fi.length() > 3 && display_text_width(fi.c_str()) > W - MARGIN_X * 2) fi = text_shorten(fi);
        display_draw_text((W - display_text_width(fi.c_str())) / 2, 36, fi.c_str(), 8);
        display_pop_font();
    }

    // Title — truncate by pixel width to fit screen
    String title = reader.getTitle();
    int maxMenuTitleW = W - MARGIN_X * 2;
    while (title.length() > 3 &&
           display_text_width(title.c_str()) > maxMenuTitleW) {
        title = text_shorten(title);
    }
    String titleLine = title;
    if (reader.getAuthor().length() > 0) {
        titleLine = reader.getAuthor() + " • " + title;
    }
    while (titleLine.length() > 3 && display_text_width(titleLine.c_str()) > maxMenuTitleW) {
        titleLine = text_shorten(titleLine);
    }
    int tw = display_text_width(titleLine.c_str());
    display_draw_text((W - tw) / 2, 80, titleLine.c_str(), 0);

    // Progress info — use compact format to fit 540px width
    char progStr[64];
    snprintf(progStr, sizeof(progStr), "Розд. %d/%d  Стор. %d/%d",
             reader.getCurrentChapter() + 1, reader.getTotalChapters(),
             reader.getCurrentPage() + 1, reader.getTotalPages());
    int pw = display_text_width(progStr);
    display_draw_text((W - pw) / 2, 130, progStr, 6);

    // Статистика й оцінки — дрібнішим шрифтом: рядки через 30 px, шрифт меню (35 px) налазив рядок на рядок
    display_push_font();
    display_set_font_size(1);
    // Reading statistics line
    reader.updateReadingTime();
    uint32_t totalSec = reader.getTotalReadingTimeSec();
    uint32_t totalPages = reader.getTotalPagesRead();
    if (totalSec > 0 || totalPages > 0) {
        char statsStr[64];
        if (totalSec >= 3600) {
            snprintf(statsStr, sizeof(statsStr), "Читаю %d год %d хв, %d стор.",
                     (int)(totalSec / 3600), (int)((totalSec % 3600) / 60), (int)totalPages);
        } else {
            snprintf(statsStr, sizeof(statsStr), "Читаю %d хв, %d стор.",
                     (int)(totalSec / 60), (int)totalPages);
        }
        int sw = display_text_width(statsStr);
        display_draw_text((W - sw) / 2, 162, statsStr, 8);
    }

    // Далі рядки підряд, без порожніх (поки темп читання не відомий, «До кінця книжки» немає)
    int ly = 190;
    String chRem = formatRemainingTime(reader.getEstimatedChapterRemainingMs());
    String chapterEta = chRem.length() ? String("До кінця розділу ") + chRem : String("Оцінюю темп читання…");
    display_draw_text((W - display_text_width(chapterEta.c_str())) / 2, ly, chapterEta.c_str(), 8);
    ly += 28;

    String bkRem = formatRemainingTime(reader.getEstimatedBookRemainingMs());
    if (bkRem.length()) {
        String bookEta = String("До кінця книжки ") + bkRem;
        display_draw_text((W - display_text_width(bookEta.c_str())) / 2, ly, bookEta.c_str(), 8);
        ly += 28;
    }

    String bat = battery_status_line();             // заряд і на скільки днів вистачить (за реальним темпом розряду)
    display_draw_text((W - display_text_width(bat.c_str())) / 2, ly, bat.c_str(), 8);
    display_pop_font();

    display_draw_hline(MARGIN_X, 262, W - MARGIN_X * 2, 10);

    // Пункти меню: книжкова — стовпчиком, альбомна — трьома колонками (висоти 540 на стовпчик не вистачає)
    char bmLabel[32];
    snprintf(bmLabel, sizeof(bmLabel), "Закладки (%d)", reader.getBookmarks().size());
    const char* items[8];
    int n = 0;
    if (reader.hasNavigationHistory()) items[n++] = "Назад";
    items[n++] = "Перейти…";
    items[n++] = "Зміст";
    items[n++] = bmLabel;
    items[n++] = "Налаштування";
    items[n++] = "Бібліотека";
    items[n++] = "Довідка";
    items[n++] = "Повернути";
    for (int i = 0; i < n; i++) {
        int x, y, cw;
        menuItemPos(i, x, y, cw);
        int tx = W > H ? x + (cw - display_text_width(items[i])) / 2 : x + 30;   // альбомна — посередині комірки
        display_draw_text(tx, y, items[i], 0);
        display_draw_hline(x, y + 18, cw - (W > H ? 16 : 0), 12);
        focus_add(x - (W > H ? 0 : MARGIN_X), y - FONT_H, cw + (W > H ? 0 : MARGIN_X), MENU_ITEM_H);
    }

    // Hint at bottom
    const char* hint = "Торкніться поза меню";
    int hw = display_text_width(hint);
    bool land = W > H;
    if (reader.isCurrentPageBookmarked()) {
        const char* mark = "Ця сторінка в закладках";
        int mw = display_text_width(mark);
        if (land) display_draw_text(MARGIN_X, H - 14, mark, 6);
        else display_draw_text((W - mw) / 2, H - 60, mark, 6);
    }
    if (land) display_draw_text(W - MARGIN_X - hw, H - 14, hint, 10);
    else display_draw_text((W - hw) / 2, H - 22, hint, 10);

    display_update_fast();
    setNeedsRedraw(false);
}

AppState ui_reader_menu_touch(int x, int y, BookReader& reader,
                              ReaderRefreshState& refresh) {
    // Text is drawn at baseline Y — visible glyphs extend ~FONT_H above baseline.
    // Shift touch zone up so it aligns with what the user sees.
    int rowCount = reader.hasNavigationHistory() ? 8 : 7;
    int row = -1;
    for (int i = 0; i < rowCount; i++) {
        int ix, iy, cw;
        menuItemPos(i, ix, iy, cw);
        bool inX = W <= H || (x >= ix && x < ix + cw);   // книжкова: увесь рядок, як і раніше
        if (inX && y >= iy - FONT_H && y < iy - FONT_H + MENU_ITEM_H) { row = i; break; }
    }

    if (row >= 0) {
        refresh.fastRefresh = false;
        int base = 0;
        if (reader.hasNavigationHistory()) {
            if (row == 0) {
                reader.goBackInHistory();
                setNeedsRedraw(true);
                return STATE_READER;
            }
            base = 1;
        }
        int action = row - base;
        switch (action) {
            case 0: // Go to
                s_gotoPercentMode = false;
                s_gotoValue = reader.getApproxBookPage();
                setNeedsRedraw(true);
                return STATE_GOTO;
            case 1: // Table of Contents
                setNeedsRedraw(true);
                return STATE_TOC;
            case 2: // Bookmarks
                setNeedsRedraw(true);
                return STATE_BOOKMARKS;
            case 3: // Settings
                setNeedsRedraw(true);
                return STATE_SETTINGS;
            case 4: // Library
                reader.saveProgress();
                reader.closeBook();
                setNeedsRedraw(true);
                return STATE_LIBRARY;
            case 5: // Довідка
                setNeedsRedraw(true);
                return STATE_HELP;
            case 6: // Повернути
                toggleOrientation(reader, refresh);
                return STATE_READER;
        }
    }

    // Tap outside menu items → back to reader
    refresh.fastRefresh = false;
    setNeedsRedraw(true);
    return STATE_READER;
}

void ui_reader_goto_draw(BookReader& reader) {
    display_fill_screen(15);
    drawHeader("Перейти…", true);

    // Книжкова — стовпчиком; альбомна (висота 540) — щільніше, «Відсоток» і «Перейти» в одному рядку
    bool land = W > H;
    int ySub = land ? 110 : 130, yVal = land ? 180 : 220, yBtn = land ? 262 : 320, yMode = land ? 370 : 420;
    String subtitle = s_gotoPercentMode ? "Відсоток" : "Приблизна сторінка";
    int sw = display_text_width(subtitle.c_str());
    display_draw_text((W - sw) / 2, ySub, subtitle.c_str(), 8);

    char valueBuf[32];
    if (s_gotoPercentMode) {
        snprintf(valueBuf, sizeof(valueBuf), "%d%%", s_gotoValue);
    } else {
        snprintf(valueBuf, sizeof(valueBuf), "%d / %d", s_gotoValue, reader.getApproxBookPageCount());
    }
    int vw = display_text_width(valueBuf);
    display_draw_text((W - vw) / 2, yVal, valueBuf, 0);

    const char* lbl[4] = {"-10", "-1", "+1", "+10"};
    for (int i = 0; i < 4; i++) {                         // кожна кнопка — посередині своєї чверті (там і дотик)
        int lw = display_text_width(lbl[i]);
        display_draw_text(W * (2 * i + 1) / 8 - lw / 2, yBtn, lbl[i], 3);
    }
    display_draw_hline(MARGIN_X, yBtn + 20, W - MARGIN_X * 2, 12);

    const char* modeLbl = s_gotoPercentMode ? "[ Відсоток ]" : "[ Сторінка ]";
    int mw = display_text_width(modeLbl);
    const char* goLbl = "[ Перейти ]";
    int gw = display_text_width(goLbl);
    if (land) {
        display_draw_text(W / 4 - mw / 2, yMode, modeLbl, 6);
        display_draw_text(W * 3 / 4 - gw / 2, yMode, goLbl, 4);
    } else {
        display_draw_text((W - mw) / 2, yMode, modeLbl, 6);
        display_draw_text((W - gw) / 2, 520, goLbl, 4);
    }

    drawBottomBar("[ До читання ]");
    for (int i = 0; i < 4; i++) {                         // кнопки: -10 -1 +1 +10, «Перейти», режим, «До читання»
        int cx = W * (2 * i + 1) / 8;
        focus_add_at(cx - W / 8 + 4, yBtn - FONT_H + 6, W / 4 - 8, FONT_H + 8, cx, land ? 255 : 315, 0x10 + i);
    }
    focus_group(1);
    if (land) {
        focus_add_at(W / 2, yMode - FONT_H + 6, W / 2, FONT_H + 8, W * 3 / 4, 365, 0x20);
        focus_add_at(0, yMode - FONT_H + 6, W / 2, FONT_H + 8, W / 4, 365, 0x21);
    } else {
        focus_add_at(MARGIN_X, 520 - FONT_H + 6, W - MARGIN_X * 2, FONT_H + 8, W / 2, 520, 0x20);
        focus_add_at(MARGIN_X, yMode - FONT_H + 6, W - MARGIN_X * 2, FONT_H + 8, W / 2, 415, 0x21);
    }
    focus_group(2);
    focus_add(0, H - FOOTER_HEIGHT, W, FOOTER_HEIGHT, 0x30);
    display_update();
    setNeedsRedraw(false);
}

AppState ui_reader_goto_touch(int x, int y, BookReader& reader,
                              ReaderRefreshState& refresh) {
    if (y > H - FOOTER_HEIGHT) {
        refresh.fastRefresh = false;
        setNeedsRedraw(true);
        return STATE_READER;
    }

    bool land = W > H;
    if (land ? (y >= 210 && y <= 300) : (y >= 280 && y <= 350)) {
        if (x < W / 4) adjustGotoValue(reader, -10);
        else if (x < W / 2) adjustGotoValue(reader, -1);
        else if (x < (W * 3) / 4) adjustGotoValue(reader, 1);
        else adjustGotoValue(reader, 10);
        setNeedsRedraw(true);
        return STATE_GOTO;
    }

    if (land ? (y >= 320 && y <= 410 && x < W / 2) : (y >= 380 && y <= 450)) {
        s_gotoPercentMode = !s_gotoPercentMode;
        s_gotoValue = s_gotoPercentMode ? reader.getApproxBookPercent() : reader.getApproxBookPage();
        setNeedsRedraw(true);
        return STATE_GOTO;
    }

    if (land ? (y >= 320 && y <= 410 && x >= W / 2) : (y >= 480 && y <= 560)) {
        bool jumped = s_gotoPercentMode
            ? reader.jumpToBookProgressPercent(s_gotoValue, true)
            : reader.jumpToApproxBookPage(s_gotoValue, true);
        refresh.fastRefresh = false;
        refresh.chapterJump = jumped;
        refresh.pageTurnsSinceFull = 0;
        setNeedsRedraw(true);
        return STATE_READER;
    }

    return STATE_GOTO;
}

// ═══════════════════════════════════════════════════════════════════
// TOC screen
// ═══════════════════════════════════════════════════════════════════

// Пункт змісту, у якому зараз читаємо: останній, що починається не пізніше поточного розділу
// (розділ-файл буває без власного пункту — тоді це пункт частини, до якої він належить)
static int tocCurrentEntry(BookReader& reader) {
    int cur = reader.getCurrentChapter(), best = -1, bestCh = -1;
    for (int i = 0; i < reader.getTocCount(); i++) {
        int ch = reader.getTocChapterIndex(i);
        if (ch >= 0 && ch <= cur && ch >= bestCh) { best = i; bestCh = ch; }
    }
    return best;
}

// Скільки рядків списку (зміст, закладки) на сторінці: коли все не влазить, під «‹ 1–5 з 16 Далі ›» — окремий рядок
// (в альбомній 5-й пункт налазив на навігацію)
static int listRows(int total) {
    const int top = HEADER_HEIGHT + MARGIN_Y;
    int rows = (H - top - FOOTER_HEIGHT - MARGIN_Y) / MENU_ITEM_H;
    if (total > rows) rows = max(1, (LIST_NAV_Y - 36 + 8 - top) / MENU_ITEM_H);
    return rows;
}

void ui_reader_toc_open(BookReader& reader, int& tocScroll) {
    int maxVisible = listRows(reader.getTocCount());
    int cur = tocCurrentEntry(reader);
    tocScroll = (cur > 0 && maxVisible > 0) ? (cur / maxVisible) * maxVisible : 0;
}

// Кнопки (ui_focus): «< Назад» / «Далі >» списку, тоді нижня «[ До читання ]»
static void listNavFocus(bool prev, bool next) {
    int ny = LIST_NAV_Y;
    focus_group(1);
    if (prev) focus_add_at(0, ny - FONT_H + 8, MARGIN_X + display_text_width("< Назад") + 10, FONT_H, MARGIN_X + 20, ny, 0x100);
    if (next) focus_add_at(W - MARGIN_X - display_text_width("Далі >") - 30, ny - FONT_H + 8, display_text_width("Далі >") + 30,
                           FONT_H, W - MARGIN_X - 20, ny, 0x101);
    focus_group(2);
    focus_add(0, H - FOOTER_HEIGHT, W, FOOTER_HEIGHT, 0x200);
}

void ui_reader_toc_draw(BookReader& reader, int& tocScroll) {
    display_fill_screen(15);
    drawHeader("Зміст", true);

    int y = HEADER_HEIGHT + MARGIN_Y;
    int totalEntries = reader.getTocCount();
    int maxVisible = listRows(totalEntries);
    int currentEntry = tocCurrentEntry(reader);

    for (int i = tocScroll; i < totalEntries && i < tocScroll + maxVisible; i++) {
        int tocChapter = reader.getTocChapterIndex(i);
        // Highlight current chapter
        if (i == currentEntry) {
            display_draw_filled_rect(0, y - 8, W, MENU_ITEM_H, 14);
            display_draw_text(MARGIN_X, y + FONT_H - 8, ">", 0);
        }

        String chTitle = reader.getTocLabel(i);
        chTitle.trim();
        if (chTitle.length() == 0 || chTitle.equalsIgnoreCase("unknown")) {
            if (tocChapter >= 0) {
                chTitle = reader.getChapterTitle(tocChapter);
                chTitle.trim();
            }
        }
        if (chTitle.length() == 0 || chTitle.equalsIgnoreCase("unknown")) {
            if (tocChapter >= 0) {
                chTitle = String("Розділ ") + String(tocChapter + 1);
            } else {
                chTitle = String("Частина ") + String(i + 1);
            }
        }

        char prefix[20];
        if (tocChapter >= 0) {
            snprintf(prefix, sizeof(prefix), "%d. ", tocChapter + 1);
        } else {
            snprintf(prefix, sizeof(prefix), "%d. ", i + 1);
        }
        int prefixW = display_text_width(prefix);
        int maxTitleW = W - MARGIN_X * 2 - 30 - prefixW;
        // Truncate by pixel width
        while (chTitle.length() > 3 &&
               display_text_width(chTitle.c_str()) > maxTitleW) {
            chTitle = text_shorten(chTitle);
        }

        char label[160];
        snprintf(label, sizeof(label), "%s%s", prefix, chTitle.c_str());
        display_draw_text(MARGIN_X + 30, y + FONT_H - 8, label, (i == currentEntry) ? 0 : 3);

        display_draw_hline(MARGIN_X, y + MENU_ITEM_H - 4, W - MARGIN_X * 2, 13);
        focus_add(0, y - 8, MARGIN_X + 30, MENU_ITEM_H);   // вузько: позначка ліворуч від «>» поточного розділу
        y += MENU_ITEM_H;
    }

    // Scroll indicator
    if (totalEntries > maxVisible) {
        char info[32];
        snprintf(info, sizeof(info), "%d–%d з %d",
                 tocScroll + 1,
                 min(tocScroll + maxVisible, totalEntries),
                 totalEntries);
        int iw = display_text_width(info);
        if (tocScroll > 0) {
            display_draw_text(MARGIN_X, LIST_NAV_Y, "< Назад", 3);
        }
        display_draw_text(W / 2 - iw / 2, LIST_NAV_Y, info, 8);
        if (tocScroll + maxVisible < totalEntries) {
            const char* next = "Далі >";
            int nw = display_text_width(next);
            display_draw_text(W - MARGIN_X - nw, LIST_NAV_Y, next, 3);
        }
    }

    drawBottomBar("[ До читання ]");
    listNavFocus(totalEntries > maxVisible && tocScroll > 0, totalEntries > maxVisible && tocScroll + maxVisible < totalEntries);
    display_update();  // full refresh — clears ghost bleed
    setNeedsRedraw(false);
}

AppState ui_reader_toc_touch(int x, int y, BookReader& reader,
                             int& tocScroll, ReaderRefreshState& refresh) {
    // Footer → back to reader
    if (y > H - FOOTER_HEIGHT) {
        refresh.fastRefresh = false;
        setNeedsRedraw(true);
        return STATE_READER;
    }

    int listY = HEADER_HEIGHT + MARGIN_Y;
    int totalEntries = reader.getTocCount();
    int maxVisible = listRows(totalEntries);

    if (totalEntries > maxVisible && y >= LIST_NAV_Y - 8 && y < H - FOOTER_HEIGHT) {
        if (x < W / 3 && tocScroll > 0) {
            tocScroll = max(0, tocScroll - maxVisible);
            setNeedsRedraw(true);
            return STATE_TOC;
        }
        if (x > (W * 2) / 3 && tocScroll + maxVisible < totalEntries) {
            tocScroll = min(max(0, totalEntries - maxVisible), tocScroll + maxVisible);
            setNeedsRedraw(true);
            return STATE_TOC;
        }
    }

    if (y > listY) {
        int idx = tocScroll + (y - listY) / MENU_ITEM_H;
        if (idx >= 0 && idx < totalEntries) {
            int chapterIndex = reader.getTocChapterIndex(idx);
            if (chapterIndex < 0) return STATE_TOC;

            // Show a "Loading..." screen immediately so the user knows the device
            // is working. jumpToChapter can take several seconds on large chapters
            // (ZIP decompression + HTML strip + text wrap). Without this, the TOC
            // screen stays visible while the CPU works, then the EPD goes blank for
            // the 6-cycle clear, making it look like a freeze/wedge.
            display_fill_screen(15);
            const char* loadMsg = "Завантажую розділ…";
            int loadW = display_text_width(loadMsg);
            display_draw_text((W - loadW) / 2, H / 2, loadMsg, 6);
            display_update_fast();

            refresh.fastRefresh = false;
            refresh.chapterJump = true;
            refresh.pageTurnsSinceFull = 0;
            reader.jumpToChapter(chapterIndex, true);

            setNeedsRedraw(true);
            return STATE_READER;
        }
    }

    return STATE_TOC;
}

// ═══════════════════════════════════════════════════════════════════
// Bookmarks screen
// ═══════════════════════════════════════════════════════════════════

void ui_reader_bookmarks_draw(BookReader& reader, int& bmScroll) {
    display_fill_screen(15);
    drawHeader("Закладки", true);

    const auto& bmarks = reader.getBookmarks();
    int y = HEADER_HEIGHT + MARGIN_Y;

    if (bmarks.empty()) {
        int cy = H / 2 - 30;
        const char* msg = "Закладок ще немає";
        int mw = display_text_width(msg);
        display_draw_text((W - mw) / 2, cy, msg, 6);

        const char* hint = "Довго тримайте центр, щоб додати";
        int hw = display_text_width(hint);
        display_draw_text((W - hw) / 2, cy + FONT_H + 8, hint, 8);
    } else {
        int maxVisible = listRows((int)bmarks.size());

        for (int i = bmScroll; i < (int)bmarks.size() && i < bmScroll + maxVisible; i++) {
            String label = String(i + 1) + ". " + bmarks[i].label;
            while (label.length() > 6 && display_text_width(label.c_str()) > W - MARGIN_X * 2 - 40) {
                label = text_shorten(label);
            }
            display_draw_text(MARGIN_X, y + FONT_H - 8, label.c_str(), 0);

            // Show "x" on right to hint at delete (tap right side)
            display_draw_text(W - MARGIN_X - 20, y + FONT_H - 8, "x", 8);
            focus_group(0);
            focus_add_at(0, y - 8, W - 90, MENU_ITEM_H, W / 2, y - 8 + MENU_ITEM_H / 2);
            focus_group(1);
            focus_add_at(W - MARGIN_X - 46, y - 8, 46, MENU_ITEM_H, W - 40, y - 8 + MENU_ITEM_H / 2);

            display_draw_hline(MARGIN_X, y + MENU_ITEM_H - 4, W - MARGIN_X * 2, 13);
            y += MENU_ITEM_H;
        }

        if ((int)bmarks.size() > maxVisible) {
            char info[32];
            snprintf(info, sizeof(info), "%d–%d з %d",
                     bmScroll + 1,
                     min(bmScroll + maxVisible, (int)bmarks.size()),
                     (int)bmarks.size());
            int iw = display_text_width(info);
            if (bmScroll > 0) {
                display_draw_text(MARGIN_X, LIST_NAV_Y, "< Назад", 3);
            }
            display_draw_text(W / 2 - iw / 2, LIST_NAV_Y, info, 8);
            if (bmScroll + maxVisible < (int)bmarks.size()) {
                const char* next = "Далі >";
                int nw = display_text_width(next);
                display_draw_text(W - MARGIN_X - nw, LIST_NAV_Y, next, 3);
            }
        }
    }

    drawBottomBar("[ До читання ]");
    {
        int n = (int)bmarks.size(), mv = n ? listRows(n) : 0;
        listNavFocus(n > mv && bmScroll > 0, n > mv && bmScroll + mv < n);
    }
    display_update();  // full refresh — clears ghost bleed
    setNeedsRedraw(false);
}

AppState ui_reader_bookmarks_touch(int x, int y, BookReader& reader,
                                   int& bmScroll, ReaderRefreshState& refresh) {
    // Footer → back
    if (y > H - FOOTER_HEIGHT) {
        refresh.fastRefresh = false;
        setNeedsRedraw(true);
        return STATE_READER;
    }

    const auto& bmarks = reader.getBookmarks();
    if (bmarks.empty()) return STATE_BOOKMARKS;

    int listY = HEADER_HEIGHT + MARGIN_Y;
    int maxVisible = listRows((int)bmarks.size());

    if ((int)bmarks.size() > maxVisible && y >= LIST_NAV_Y - 8 && y < H - FOOTER_HEIGHT) {
        if (x < W / 3 && bmScroll > 0) {
            bmScroll = max(0, bmScroll - maxVisible);
            setNeedsRedraw(true);
            return STATE_BOOKMARKS;
        }
        if (x > (W * 2) / 3 && bmScroll + maxVisible < (int)bmarks.size()) {
            bmScroll = min(max(0, (int)bmarks.size() - maxVisible), bmScroll + maxVisible);
            setNeedsRedraw(true);
            return STATE_BOOKMARKS;
        }
    }

    if (y > listY) {
        int idx = bmScroll + (y - listY) / MENU_ITEM_H;
        if (idx >= 0 && idx < (int)bmarks.size()) {
            if (x > W - 80) {
                // Tap on "x" → remove bookmark
                reader.removeBookmark(idx);
                setNeedsRedraw(true);
                return STATE_BOOKMARKS;
            } else {
                // Tap bookmark → jump to it
                // Show loading indicator immediately so the user knows the device
                // is working (ZIP decompression can take several seconds).
                display_fill_screen(15);
                const char* loadMsg = "Завантажую розділ…";
                int loadW = display_text_width(loadMsg);
                display_draw_text((W - loadW) / 2, H / 2, loadMsg, 6);
                display_update_fast();

                refresh.fastRefresh = false;
                refresh.chapterJump = true;
                refresh.pageTurnsSinceFull = 0;
                if (!reader.jumpToBookmark(idx)) {
                    Serial.println("Bookmark jump failed, staying in reader");
                }
                setNeedsRedraw(true);
                return STATE_READER;
            }
        }
    }

    return STATE_BOOKMARKS;
}

// ─── Гортання списків кнопками (ті самі кроки, що й «‹ ›» на екрані) ──────────
static bool listTurn(int total, int& scroll, int delta) {
    int maxVisible = listRows(total);
    if (maxVisible <= 0 || total <= maxVisible) return false;
    int was = scroll;
    if (delta > 0 && scroll + maxVisible < total) scroll = min(max(0, total - maxVisible), scroll + maxVisible);
    if (delta < 0 && scroll > 0) scroll = max(0, scroll - maxVisible);
    return scroll != was;
}

bool ui_reader_toc_turn(BookReader& reader, int& tocScroll, int delta) {
    return listTurn(reader.getTocCount(), tocScroll, delta);
}

bool ui_reader_bookmarks_turn(BookReader& reader, int& bmScroll, int delta) {
    return listTurn((int)reader.getBookmarks().size(), bmScroll, delta);
}
