#include "ui_help.h"
#include "ui_focus.h"
#include "../display.h"
#include "config.h"

extern void drawHeader(const char* title, bool showBattery);
extern void drawBottomBar(const char* label);

// ─── Розмітка ───────────────────────────────────────────────────────
static const int W = PORTRAIT_W;
static const int H = PORTRAIT_H;
static const int BODY_TOP = HEADER_HEIGHT + 24;
static const int NAV_H = 64;                          // рядок «‹ Назад   1 / 3   Далі ›» над нижньою смугою
static const int NAV_Y = H - FOOTER_HEIGHT - NAV_H;
static const int BULLET_INDENT = 34;

enum ItemKind { HEAD, BUL, TEXT, GAP, TAPS };
struct Item { ItemKind kind; const char* text; };
struct Page { const char* title; const Item* items; int count; };

static const Item PAGE_READ[] = {
    {TAPS, nullptr},
    {HEAD, "Торкання сторінки"},
    {BUL,  "ліворуч — попередня сторінка, праворуч — наступна"},
    {BUL,  "посередині — меню: Перейти, Зміст, Закладки, Налаштування, Бібліотека, Довідка"},
    {BUL,  "утримати посередині 1 с — закладка («x» у «Закладках» її прибирає)"},
    {BUL,  "угорі посередині — поворот: книжкова чи альбомна"},
    {BUL,  "унизу посередині — сховати заголовок і нижній рядок (більше тексту), ще раз — показати"},
};

static const Item PAGE_BUTTONS[] = {
    {HEAD, "У книжці"},
    {BUL,  "верхня (IO21) — попередня сторінка, двічі — меню книжки"},
    {BUL,  "нижня (BOOT, поряд з RST) — наступна сторінка"},
    {HEAD, "Меню, списки, плитки"},
    {BUL,  "нижня — позначка на наступний пункт того ж ряду: книжки, плитки, пункти меню (по колу)"},
    {BUL,  "верхня — вибрати позначений пункт, як дотиком"},
    {BUL,  "верхня двічі — до інших кнопок: «Далі», нижня смуга, вкладки"},
    {HEAD, "Утримати"},
    {BUL,  "верхню — заснути; натиснути — прокинутися"},
    {BUL,  "нижню — на рівень вище; з книжки — у бібліотеку"},
    {TEXT, "RST — перезапуск. Без дій читалка засинає сама (Налаштування › Сон через)."},
};

static const Item PAGE_LIBRARY[] = {
    {HEAD, "Бібліотека"},
    {BUL,  "усі книжки: з картки й з домашньої Calibre; «У CALIBRE» — ще не на картці, торкніться — завантажить і відкриє"},
    {BUL,  "ВСІ, НА КАРТЦІ, НОВІ, ЧИТАЮ, ПРОЧИТ. — які показувати; заголовок угорі — сортування"},
    {BUL,  "«Продовжити» — остання відкрита книжка"},
    {HEAD, "Пошук"},
    {BUL,  "плитки за абеткою (0–9, A–Z, А–В…): торкніться — дрібніше, аж до списку книжок"},
    {BUL,  "угорі — за назвою чи за автором; унизу «‹ Вгору» і «Початок»"},
    {HEAD, "Унизу"},
    {BUL,  "Пошук, Каталог, Налаштування, ? — ця довідка"},
};

static const Item PAGE_CATALOG[] = {
    {HEAD, "Каталог"},
    {BUL,  "книжки з домашньої бібліотеки Calibre та інших каталогів; торкніться книжки — завантажиться й відкриється"},
    {BUL,  "книжка з позначкою «Є» вже на картці — дотик її відкриває"},
    {BUL,  "велику книжку вперше відкриває довше: ділить на частини один раз («Готую книжку»)"},
    {HEAD, "Спільне місце читання"},
    {TEXT, "Книжка з домашньої бібліотеки відкривається там, де ви зупинилися в браузері "
           "чи в Кіри; місце відправляється, коли закриваєте книжку або засинаєте."},
    {HEAD, "Свої файли"},
    {TEXT, "Налаштування › Пристрій › Завантаження Wi-Fi вмикає сторінку http://t5.lan: "
           "там можна додати чи видалити .epub."},
};

static const Page PAGES[] = {
    {"Довідка: читання",   PAGE_READ,    sizeof(PAGE_READ) / sizeof(Item)},
    {"Довідка: кнопки",    PAGE_BUTTONS, sizeof(PAGE_BUTTONS) / sizeof(Item)},
    {"Довідка: бібліотека", PAGE_LIBRARY, sizeof(PAGE_LIBRARY) / sizeof(Item)},
    {"Довідка: каталог",   PAGE_CATALOG, sizeof(PAGE_CATALOG) / sizeof(Item)},
};
static const int PAGE_COUNT = sizeof(PAGES) / sizeof(Page);

static int s_page = 0;
static AppState s_from = STATE_LIBRARY;
static bool s_firstDraw = true;

void ui_help_open(AppState from) {
    s_from = from;
    s_page = 0;
    s_firstDraw = true;
}

AppState ui_help_return_state() { return s_from; }

// Перенос за словами; повертає базову лінію наступного рядка.
static int drawWrapped(int x, int y, int maxW, const char* text, uint8_t color, int lineH) {
    String rest = text;
    while (rest.length()) {
        int cut = rest.length();
        if (display_text_width(rest.c_str()) > maxW) {
            int lastFit = -1;
            for (int i = 0; i < (int)rest.length(); i++) {
                if (rest[i] != ' ') continue;
                if (display_text_width(rest.substring(0, i).c_str()) > maxW) break;
                lastFit = i;
            }
            cut = lastFit > 0 ? lastFit : rest.indexOf(' ');
            if (cut <= 0) cut = rest.length();
        }
        display_draw_text(x, y, rest.substring(0, cut).c_str(), color);
        y += lineH;
        rest = rest.substring(cut);
        rest.trim();
    }
    return y;
}

static void centerText(int cx, int y, const char* t, uint8_t color) {
    display_draw_text(cx - display_text_width(t) / 2, y, t, color);
}

// Схема сторінки книжки: три смуги дотику.
static int drawTapDiagram(int y) {
    const int bw = 360, bh = 190;
    const int bx = (W - bw) / 2;
    const int cw = bw / 3;
    display_draw_rect(bx, y, bw, bh, 0);
    display_draw_rect(bx + 1, y + 1, bw - 2, bh - 2, 0);
    display_draw_filled_rect(bx + cw + 2, y + 2, cw - 4, bh - 4, 13);      // середина — сіра: меню
    for (int i = 1; i < 3; i++) {
        for (int yy = y + 8; yy < y + bh - 8; yy += 14)                       // пунктирні межі смуг
            display_draw_vline(bx + cw * i, yy, 7, 4);
    }
    display_set_font_size(4);
    centerText(bx + cw / 2,          y + 84, "‹", 0);
    centerText(bx + cw * 5 / 2,      y + 84, "›", 0);
    display_set_font_size(1);
    centerText(bx + cw / 2,          y + 124, "назад", 0);
    centerText(bx + cw * 5 / 2,      y + 124, "далі", 0);
    for (int xx = bx + cw + 8; xx < bx + cw * 2 - 8; xx += 14)                 // угорі посередині — поворот
        display_draw_hline(xx, y + 42, 7, 4);
    display_set_font_size(1);
    centerText(bx + cw * 3 / 2,      y + 30, "поворот", 4);
    centerText(bx + cw * 3 / 2,      y + 84, "меню", 0);
    centerText(bx + cw * 3 / 2,      y + 130, "утримати:", 4);
    centerText(bx + cw * 3 / 2,      y + 158, "закладка", 4);
    display_set_font_size(2);
    return y + bh + 4;
}

void ui_help_draw() {
    const Page& p = PAGES[s_page];
    display_fill_screen(15);
    display_set_font_size(2);
    drawHeader(p.title, true);

    int y = BODY_TOP;
    const int left = MARGIN_X, maxW = W - MARGIN_X * 2;
    for (int i = 0; i < p.count; i++) {
        const Item& it = p.items[i];
        switch (it.kind) {
            case TAPS:
                y = drawTapDiagram(y + 6);
                break;
            case HEAD:
                display_set_font_size(2);
                y += 38;
                display_draw_text(left, y, it.text, 0);
                y += 12;
                display_draw_hline(left, y - 4, maxW, 10);
                display_set_font_size(1);
                y += 30;
                break;
            case BUL:
                display_set_font_size(1);
                display_draw_text(left + 8, y, "•", 0);
                y = drawWrapped(left + BULLET_INDENT, y, maxW - BULLET_INDENT, it.text, 0, 32) + 6;
                break;
            case TEXT:
                display_set_font_size(1);
                y = drawWrapped(left, y, maxW, it.text, 3, 32) + 6;
                break;
            case GAP:
                y += 6;
                break;
        }
        if (y > NAV_Y - 10) Serial.printf("HELP page %d overflows: y=%d\n", s_page + 1, y);
    }

    // навігація сторінками
    display_set_font_size(2);
    display_draw_hline(MARGIN_X, NAV_Y, W - MARGIN_X * 2, 12);
    int navBase = NAV_Y + NAV_H / 2 + 12;
    if (s_page > 0) display_draw_text(MARGIN_X, navBase, "‹ Назад", 4);
    if (s_page < PAGE_COUNT - 1) {
        const char* nx = "Далі ›";
        display_draw_text(W - MARGIN_X - display_text_width(nx), navBase, nx, 4);
    }
    char pg[12];
    snprintf(pg, sizeof pg, "%d / %d", s_page + 1, PAGE_COUNT);
    centerText(W / 2, navBase, pg, 6);
    drawBottomBar("[ Закрити ]");
    // кнопки: «Далі ›» (спершу — найчастіше), «‹ Назад», «Закрити»
    if (s_page < PAGE_COUNT - 1)
        focus_add_at(W - MARGIN_X - display_text_width("Далі ›") - 30, NAV_Y + 4, display_text_width("Далі ›") + 30, NAV_H - 8,
                     W - MARGIN_X - 20, NAV_Y + NAV_H / 2, 0x101);
    if (s_page > 0)
        focus_add_at(0, NAV_Y + 4, MARGIN_X + display_text_width("‹ Назад") + 10, NAV_H - 8, MARGIN_X + 20, NAV_Y + NAV_H / 2, 0x100);
    focus_group(1);
    focus_add(0, H - FOOTER_HEIGHT, W, FOOTER_HEIGHT, 0x200);

    if (s_firstDraw) {
        s_firstDraw = false;
        display_update_medium();
    } else {
        display_update_fast();
    }
}

bool ui_help_turn(int delta) {
    int np = s_page + delta;
    if (np < 0 || np >= PAGE_COUNT) return false;
    s_page = np;
    return true;
}

AppState ui_help_touch(int x, int y) {
    if (y > H - FOOTER_HEIGHT) return s_from;              // «Закрити»
    if (y < HEADER_HEIGHT) return STATE_HELP;
    ui_help_turn(x < W / 2 ? -1 : 1);                      // ліва половина — назад, права — далі
    return STATE_HELP;
}
