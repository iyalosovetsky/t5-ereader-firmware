#include "opds_store.h"
#include "ui/ui_focus.h"
#include "config.h"
#include "display.h"
#include "settings.h"
#include "sync.h"
#include "debug_console.h"
#include <ArduinoJson.h>
#include <WiFi.h>
#include <SD.h>

static OpdsStoreState _state;
static OpdsClient _client;
static std::vector<OpdsServer> _servers;
static bool _needsLibraryRefresh = false;

// Layout constants (portrait 540x960)
static const int W = PORTRAIT_W;
static const int H = PORTRAIT_H;
static const int STORE_HEADER_H = 66;
static const int SERVER_TAB_H = 50;
static const int ENTRY_CARD_H = 100;
static const int STORE_FOOTER_H = 50;
static const int MARGIN = 30;
static const int FONT_H = 50;
static const int ENTRIES_PER_PAGE = 7;

// ─── Category browsing (Gutenberg) ──────────────────────────────────
// Since the device has no text keyboard, we offer genre quick-links
// that search Gutenberg's OPDS endpoint with predefined query terms.
struct CategoryDef {
    const char* label;
    const char* query;   // URL-encoded search term
};

static const CategoryDef GUTENBERG_CATEGORIES[] = {
    {"Пригоди",  "adventure"},
    {"Фентезі",    "fantasy"},
    {"Детективи",    "mystery"},
    {"Романтика",    "romance"},
    {"Фантастика",     "science+fiction"},
    {"Історія",    "history"},
    {"Поезія",     "poetry"},
    {"Дитячі",   "children"},
};
static const int NUM_CATEGORIES = sizeof(GUTENBERG_CATEGORIES) / sizeof(GUTENBERG_CATEGORIES[0]);
static const int CATEGORY_ROW_H = 42;
static int _categoryScroll = 0;           // first visible category index
static const int CATEGORIES_VISIBLE = 4;  // how many fit on screen at once
static bool _fetchPending = false;         // каталог вибраного сервера — після першого малювання
static bool _showCategories = false;       // toggled by "Огляд" button

static bool isGutenbergServer() {
    if (_state.serverIndex < 0 || _state.serverIndex >= (int)_servers.size()) return false;
    return _servers[_state.serverIndex].baseUrl.indexOf("gutenberg.org") >= 0;
}

static String gutenbergSearchUrl(const char* query) {
    return String("https://www.gutenberg.org/ebooks/search.opds/?query=") + query + "&sort_order=downloads";
}

void opds_store_init() {
    _servers = opds_load_servers();
    _state.scrollOffset = 0;
    _state.serverIndex = 0;
    _state.statusMsg = "";
    _state.downloading = false;
    _state.downloadPct = 0;
    _state.entries.clear();
    _state.navStack.clear();
    _state.currentUrl = "";
    _needsLibraryRefresh = false;
    _showCategories = false;
    _categoryScroll = 0;

    // Find first server with a URL
    for (int i = 0; i < (int)_servers.size(); i++) {
        if (_servers[i].baseUrl.length() > 0) {
            _state.serverIndex = i;
            break;
        }
    }
    // Відкрити його каталог одразу: спершу намалювати «Завантаження…», тоді мережа (opds_store_draw)
    _state.statusMsg = "Завантаження…";
    _fetchPending = true;
}

OpdsStoreState& opds_store_state() { return _state; }
bool opds_store_needs_library_refresh() { return _needsLibraryRefresh; }
void opds_store_clear_refresh_flag() { _needsLibraryRefresh = false; }

// Чи вже є ця книжка на пристрої: назва (й автор, якщо відомий) з кешу бібліотеки, без регістру й розділових
// знаків — ім'я файлу давньої копії буває зовсім інше («9789669485502_artemida.epub»)
static bool bookOnDevice(const String& title, const String& author = "", String* pathOut = nullptr) {
    String t = sync_squash(title), a = sync_squash(author);
    if (!t.length()) return false;
    File f = SD.open("/books/.library_cache.json", FILE_READ);
    if (!f) return false;
    DynamicJsonDocument doc(65536);
    bool found = false;
    if (deserializeJson(doc, f) == DeserializationError::Ok) {
        for (JsonObject o : doc.as<JsonArray>()) {
            if (sync_squash(o["title"] | "") != t) continue;
            String oa = sync_squash(o["author"] | "");
            if (a.length() && oa.length() && oa != a) continue;
            if (SD.exists(o["path"] | "")) {
                found = true;
                if (pathOut) *pathOut = o["path"] | "";
                break;
            }
        }
    }
    f.close();
    return found;
}

// Generate a safe filename from title
static String safeFilename(const String& title) {
    String name = title;
    name.trim();
    // Replace problematic chars
    for (int i = 0; i < (int)name.length(); i++) {
        char c = name[i];
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|') {
            name.setCharAt(i, '_');
        }
    }
    // Truncate to reasonable length — by whole UTF-8 characters (Cyrillic is 2 bytes)
    if (name.length() > 80) {
        int n = 80;
        while (n > 0 && ((uint8_t)name[n] & 0xC0) == 0x80) n--;
        name = name.substring(0, n);
        name.trim();
    }
    return name + ".epub";
}

// Fetch catalog for current server
static void fetchCurrentCatalog() {
    if (_state.serverIndex < 0 || _state.serverIndex >= (int)_servers.size()) {
        _state.statusMsg = "Сервер не вибрано";
        return;
    }

    const OpdsServer& server = _servers[_state.serverIndex];
    if (server.baseUrl.length() == 0) {
        _state.statusMsg = "Не задано адресу сервера";
        _state.entries.clear();
        return;
    }

    String url = _state.currentUrl.length() > 0 ? _state.currentUrl : server.baseUrl;
    Serial.printf("OPDS: каталог %s (Wi-Fi %d)\n", url.c_str(), (int)WiFi.status());
    _state.statusMsg = "Завантаження…";
    _state.entries.clear();
    _state.scrollOffset = 0;

    // Connect WiFi if needed
    if (WiFi.status() != WL_CONNECTED) {
        const Settings& s = settings_get();
        wd_beat("opds:wifi-begin");
        sync_wait_idle();                // фонова позиція книжки ще тримає Wi-Fi
        WiFi.mode(WIFI_STA);
        WiFi.begin(s.wifiSSID.c_str(), s.wifiPass.c_str());
        wd_beat("opds:wifi-wait");
        unsigned long start = millis();
        while (WiFi.status() != WL_CONNECTED && millis() - start < 15000) {
            delay(250);
        }
        if (WiFi.status() != WL_CONNECTED) {
            Serial.printf("OPDS: Wi-Fi «%s» не під'єдналось (стан %d)\n", s.wifiSSID.c_str(), (int)WiFi.status());
            _state.statusMsg = "Немає Wi-Fi";
            return;
        }
    }

    wd_beat("opds:fetch");
    _state.entries = _client.fetchCatalog(url, server.username, server.password);
    wd_beat("opds:fetch-done");
    Serial.printf("OPDS: %d записів, помилка «%s»\n", (int)_state.entries.size(), _client.getLastError().c_str());

    if (_state.entries.empty()) {
        String err = _client.getLastError();
        _state.statusMsg = err.length() > 0 ? err : "Нічого не знайдено";
    } else {
        _state.statusMsg = "";
    }
}

// ─── Drawing ────────────────────────────────────────────────────────

static void drawStore() {
    focus_restart();                    // каталог малює себе й поза головним циклом (після завантаження списку)
    wd_beat("store:begin");
    display_set_font_size(2);
    display_fill_screen(15);

    // Header
    display_draw_filled_rect(0, 0, W, STORE_HEADER_H, 2);
    display_draw_text(MARGIN, STORE_HEADER_H - 18, "Каталог", 15);

    // Browse button (Gutenberg only) and Back button in header
    int headerBtnX = W - MARGIN;
    const char* backBtn = "< Назад";
    int bw = display_text_width(backBtn);
    headerBtnX -= bw;
    display_draw_text(headerBtnX, STORE_HEADER_H - 18, backBtn, 15);

    if (isGutenbergServer()) {
        const char* browseBtn = _showCategories ? "[Жанри]" : "Жанри";
        int brw = display_text_width(browseBtn);
        headerBtnX -= brw + 20;
        display_draw_text(headerBtnX, STORE_HEADER_H - 18, browseBtn, _showCategories ? 12 : 15);
    }

    display_draw_hline(0, STORE_HEADER_H, W, 0);

    // Server tabs
    int tabY = STORE_HEADER_H;
    display_draw_filled_rect(0, tabY, W, SERVER_TAB_H, 14);
    int tabX = MARGIN;
    struct R { int x, y, w, h; };
    std::vector<R> later;                           // кнопки (ui_focus): вкладки й жанри — після записів і низу
    for (int i = 0; i < (int)_servers.size(); i++) {
        String label = _servers[i].name;
        while (label.length() > 3 && display_text_width(label.c_str()) > 190) label = text_shorten(label);
        int tw = display_text_width(label.c_str());
        later.push_back({tabX - 4, tabY + 4, tw + 8, SERVER_TAB_H - 8});

        if (i == _state.serverIndex) {
            display_draw_filled_rect(tabX - 4, tabY + 4, tw + 8, SERVER_TAB_H - 8, 15);
            display_draw_text(tabX, tabY + SERVER_TAB_H - 12, label.c_str(), 0);
        } else {
            display_draw_text(tabX, tabY + SERVER_TAB_H - 12, label.c_str(), 6);
        }
        tabX += tw + 24;
    }
    display_draw_hline(0, tabY + SERVER_TAB_H, W, 10);

    int contentY = STORE_HEADER_H + SERVER_TAB_H;

    // Category row (Gutenberg genre picker)
    if (_showCategories && isGutenbergServer()) {
        int catY = contentY;
        display_draw_filled_rect(0, catY, W, CATEGORY_ROW_H, 13);

        // Draw visible categories
        int catX = MARGIN;
        int endIdx = min(_categoryScroll + CATEGORIES_VISIBLE, NUM_CATEGORIES);

        // Left arrow if scrollable
        if (_categoryScroll > 0) {
            display_draw_text(4, catY + CATEGORY_ROW_H - 10, "<", 3);
        }

        display_set_font_size(1);
        for (int i = _categoryScroll; i < endIdx; i++) {
            const char* label = GUTENBERG_CATEGORIES[i].label;
            int tw = display_text_width(label);
            display_draw_filled_rect(catX, catY + 6, tw + 12, CATEGORY_ROW_H - 12, 15);
            display_draw_rect(catX, catY + 6, tw + 12, CATEGORY_ROW_H - 12, 8);
            display_draw_text(catX + 6, catY + CATEGORY_ROW_H - 12, label, 0);
            later.push_back({catX, catY + 6, tw + 12, CATEGORY_ROW_H - 12});
            catX += tw + 20;
        }
        display_set_font_size(2);

        // Right arrow if more
        if (endIdx < NUM_CATEGORIES) {
            display_draw_text(W - MARGIN + 4, catY + CATEGORY_ROW_H - 10, ">", 3);
        }

        display_draw_hline(0, catY + CATEGORY_ROW_H, W, 10);
        contentY += CATEGORY_ROW_H;
    }

    // Download progress overlay
    if (_state.downloading) {
        int cy = H / 2 - 40;
        const char* msg = "Завантажую…";
        int mw = display_text_width(msg);
        display_draw_text((W - mw) / 2, cy, msg, 0);

        // Progress bar
        int barX = MARGIN + 20;
        int barW = W - barX * 2;
        int barY = cy + 30;
        int barH = 16;
        display_draw_rect(barX, barY, barW, barH, 0);
        int fillW = (barW - 4) * _state.downloadPct / 100;
        if (fillW > 0) {
            display_draw_filled_rect(barX + 2, barY + 2, fillW, barH - 4, 0);
        }

        char pctStr[16];
        snprintf(pctStr, sizeof(pctStr), "%d%%", _state.downloadPct);
        int pw = display_text_width(pctStr);
        display_draw_text((W - pw) / 2, barY + barH + 20, pctStr, 0);

        display_update_fast();
        return;
    }

    // Status message: порожній список — посередині; інакше — смужкою над нижньою панеллю, не поверх книжок
    if (_state.statusMsg.length() > 0 && _state.entries.empty()) {
        int cy = H / 2 - 20;
        int sw = display_text_width(_state.statusMsg.c_str());
        display_draw_text((W - sw) / 2, cy, _state.statusMsg.c_str(), 4);
        display_draw_hline(0, H - STORE_FOOTER_H, W, 8);
        display_update_fast();
        return;
    }

    // Entry list
    int y = contentY + 6;
    int entriesPerPage = max(1, (H - contentY - STORE_FOOTER_H - 6) / ENTRY_CARD_H);
    int endIdx = min(_state.scrollOffset + entriesPerPage, (int)_state.entries.size());

    for (int i = _state.scrollOffset; i < endIdx; i++) {
        const OpdsEntry& e = _state.entries[i];

        // Title
        display_set_font_size(2);
        String title = e.title;
        int btnW = 0;

        if (e.isNavigation) {
            btnW = display_text_width(">") + 10;
        } else {
            btnW = display_text_width("[ ВЗЯТИ ]") + 10;
        }

        int maxTitleW = W - MARGIN * 2 - btnW;
        while (title.length() > 3 && display_text_width(title.c_str()) > maxTitleW) {
            title = text_shorten(title);
        }
        display_draw_text(MARGIN, y + FONT_H - 12, title.c_str(), 0);

        // Author line (smaller font)
        display_set_font_size(1);
        if (e.author.length() > 0) {
            String author = e.author;
            int maxAuthorW = W - MARGIN * 2 - btnW;
            while (author.length() > 3 && display_text_width(author.c_str()) > maxAuthorW) {
                author = text_shorten(author);
            }
            display_draw_text(MARGIN, y + FONT_H + 18, author.c_str(), 6);
        }
        display_set_font_size(2);

        // Action button
        if (e.isNavigation) {
            display_draw_text(W - MARGIN - display_text_width(">"), y + FONT_H - 12, ">", 3);
        } else {
            wd_beat("store:onDevice");
            bool onDevice = bookOnDevice(e.title, e.author);
            wd_beat("store:entry");
            const char* btn = onDevice ? "Є" : "[ ВЗЯТИ ]";
            int btnTw = display_text_width(btn);
            display_draw_text(W - MARGIN - btnTw, y + FONT_H - 12, btn, onDevice ? 8 : 3);
        }

        display_draw_hline(MARGIN, y + ENTRY_CARD_H - 4, W - MARGIN * 2, 13);
        focus_add(0, y, W, ENTRY_CARD_H - 6);
        y += ENTRY_CARD_H;
    }

    // Footer with pagination
    int footerY = H - STORE_FOOTER_H;
    display_draw_filled_rect(0, footerY, W, STORE_FOOTER_H, 13);
    display_draw_hline(0, footerY, W, 8);

    if (!_state.entries.empty()) {
        // Nav stack back
        if (!_state.navStack.empty()) {
            display_draw_text(MARGIN, footerY + STORE_FOOTER_H - 12, "< Назад", 3);
        }

        // Page info
        int curPage = _state.scrollOffset / max(1, entriesPerPage) + 1;
        int totalPg = ((int)_state.entries.size() + entriesPerPage - 1) / entriesPerPage;
        char pageInfo[32];
        snprintf(pageInfo, sizeof(pageInfo), "%d / %d", curPage, totalPg);
        int piw = display_text_width(pageInfo);
        display_draw_text(W / 2 - piw / 2, footerY + STORE_FOOTER_H - 12, pageInfo, 6);

        // Next page link
        String nextUrl = _client.getNextPageUrl();
        bool hasMorePages = (_state.scrollOffset + entriesPerPage < (int)_state.entries.size());
        if (hasMorePages || nextUrl.length() > 0) {
            const char* next = "Далі >";
            int nw = display_text_width(next);
            display_draw_text(W - MARGIN - nw, footerY + STORE_FOOTER_H - 12, next, 3);
        }
    }

    {   // кнопки: низ («< Назад» за рівнем, «Далі >»), заголовок («< Назад» — вихід, «Жанри»), вкладки, жанри
        focus_context((uint32_t)_state.navStack.size() * 64 + _state.serverIndex * 2 + (_showCategories ? 1 : 0));
        focus_group(1);
        if (!_state.entries.empty() && !_state.navStack.empty())
            focus_add(0, footerY, W / 3, STORE_FOOTER_H, 0x100);
        if (!_state.entries.empty() &&
            (_state.scrollOffset + entriesPerPage < (int)_state.entries.size() || _client.getNextPageUrl().length() > 0))
            focus_add(W * 2 / 3 + 1, footerY, W / 3 - 1, STORE_FOOTER_H, 0x101);
        focus_group(2);
        int bw = display_text_width("< Назад");
        focus_add_at(W - MARGIN - bw - 10, 0, bw + 10 + MARGIN, STORE_HEADER_H, W - MARGIN - bw / 2, STORE_HEADER_H / 2, 0x200);
        if (isGutenbergServer()) {
            const char* browseBtn = _showCategories ? "[Жанри]" : "Жанри";
            int brw = display_text_width(browseBtn);
            int bx = W - MARGIN - bw - 20 - brw;
            focus_add(bx - 10, 0, brw + 20, STORE_HEADER_H, 0x201);
        }
        focus_group(3);
        for (size_t i = 0; i < later.size(); i++) focus_add(later[i].x, later[i].y, later[i].w, later[i].h, 0x300 + i);
    }

    if (_state.statusMsg.length() > 0 && !_state.entries.empty()) {
        int by = H - STORE_FOOTER_H - 46;
        display_draw_filled_rect(0, by, W, 44, 0);
        String m = _state.statusMsg;
        while (m.length() > 3 && display_text_width(m.c_str()) > W - 20) m = text_shorten(m);
        int sw = display_text_width(m.c_str());
        display_draw_text((W - sw) / 2, by + 31, m.c_str(), 15);
    }
    wd_beat("store:update");
    display_update_fast();
    wd_beat("store:done");
}

void opds_store_draw() {
    drawStore();
    if (_fetchPending) {               // щойно відкрили каталог: «Завантаження…» уже на екрані
        _fetchPending = false;
        fetchCurrentCatalog();
        drawStore();
    }
}

// ─── Кнопки IO21/BOOT: гортання списку ─────────────────────────────

bool opds_store_turn(int delta) {
    if (_state.downloading || _state.entries.empty()) return false;
    int contentY = STORE_HEADER_H + SERVER_TAB_H;
    if (_showCategories && isGutenbergServer()) contentY += CATEGORY_ROW_H;
    int perPage = max(1, (H - contentY - STORE_FOOTER_H - 6) / ENTRY_CARD_H);   // як у drawStore
    if (delta > 0) {
        if (_state.scrollOffset + perPage < (int)_state.entries.size()) {
            _state.scrollOffset += perPage;
            return true;
        }
        String nextUrl = _client.getNextPageUrl();      // остання сторінка списку — наступна сторінка сервера
        if (nextUrl.length() > 0) {
            _state.currentUrl = nextUrl;
            fetchCurrentCatalog();
            return true;
        }
        return false;
    }
    if (_state.scrollOffset > 0) {
        _state.scrollOffset = max(0, _state.scrollOffset - perPage);
        return true;
    }
    return false;
}

// ─── Touch handling ─────────────────────────────────────────────────

void opds_store_handle_touch(int x, int y) {
    // If downloading, ignore touches
    if (_state.downloading) return;

    // Header: Back button (right side) and Genres button (Gutenberg)
    if (y < STORE_HEADER_H) {
        // Back button is always rightmost
        const char* backBtn = "< Назад";
        int bw = display_text_width(backBtn);
        if (x > W - MARGIN - bw - 10) {
            _state.statusMsg = "__BACK__";
            return;
        }
        // Genres toggle (Gutenberg only)
        if (isGutenbergServer() && x > W / 3) {
            _showCategories = !_showCategories;
            _categoryScroll = 0;
            return;  // redraw will show/hide category row
        }
        return;
    }

    // Server tabs
    int tabY = STORE_HEADER_H;
    if (y >= tabY && y < tabY + SERVER_TAB_H) {
        int tabX = MARGIN;
        for (int i = 0; i < (int)_servers.size(); i++) {
            String label = _servers[i].name;
            while (label.length() > 3 && display_text_width(label.c_str()) > 190) label = text_shorten(label);
            int tw = display_text_width(label.c_str());
            if (x >= tabX - 4 && x < tabX + tw + 20) {
                _state.serverIndex = i;      // та сама вкладка — оновити каталог
                _state.currentUrl = "";
                _state.navStack.clear();
                _showCategories = false;
                fetchCurrentCatalog();
                return;
            }
            tabX += tw + 24;
        }
        return;
    }

    // Category row touch handling
    int contentY = STORE_HEADER_H + SERVER_TAB_H;
    if (_showCategories && isGutenbergServer()) {
        if (y >= contentY && y < contentY + CATEGORY_ROW_H) {
            // Left/right scroll arrows
            if (x < MARGIN && _categoryScroll > 0) {
                _categoryScroll = max(0, _categoryScroll - CATEGORIES_VISIBLE);
                return;
            }
            if (x > W - MARGIN && _categoryScroll + CATEGORIES_VISIBLE < NUM_CATEGORIES) {
                _categoryScroll += CATEGORIES_VISIBLE;
                if (_categoryScroll >= NUM_CATEGORIES) _categoryScroll = max(0, NUM_CATEGORIES - CATEGORIES_VISIBLE);
                return;
            }

            // Category button taps
            display_set_font_size(1);
            int catX = MARGIN;
            int endCat = min(_categoryScroll + CATEGORIES_VISIBLE, NUM_CATEGORIES);
            for (int i = _categoryScroll; i < endCat; i++) {
                const char* label = GUTENBERG_CATEGORIES[i].label;
                int tw = display_text_width(label);
                if (x >= catX && x < catX + tw + 12) {
                    // Navigate to this genre search
                    _state.navStack.push_back(_state.currentUrl);
                    _state.currentUrl = gutenbergSearchUrl(GUTENBERG_CATEGORIES[i].query);
                    display_set_font_size(2);
                    fetchCurrentCatalog();
                    return;
                }
                catX += tw + 20;
            }
            display_set_font_size(2);
            return;
        }
        contentY += CATEGORY_ROW_H;
    }

    // Compute dynamic entries per page (matches draw code)
    int entriesPerPage = max(1, (H - contentY - STORE_FOOTER_H - 6) / ENTRY_CARD_H);

    // Footer
    int footerY = H - STORE_FOOTER_H;
    if (y >= footerY) {
        if (x < W / 3 && !_state.navStack.empty()) {
            // Navigate back
            _state.currentUrl = _state.navStack.back();
            _state.navStack.pop_back();
            fetchCurrentCatalog();
            return;
        }
        if (x > W * 2 / 3) {
            // Next page
            if (_state.scrollOffset + entriesPerPage < (int)_state.entries.size()) {
                _state.scrollOffset += entriesPerPage;
            } else {
                // Try OPDS next page
                String nextUrl = _client.getNextPageUrl();
                if (nextUrl.length() > 0) {
                    _state.currentUrl = nextUrl;
                    fetchCurrentCatalog();
                }
            }
            return;
        }
        if (x < W / 3 && _state.scrollOffset > 0) {
            _state.scrollOffset -= entriesPerPage;
            if (_state.scrollOffset < 0) _state.scrollOffset = 0;
            return;
        }
        return;
    }

    // Entry taps
    contentY += 6;
    if (y > contentY) {
        int entryIdx = _state.scrollOffset + (y - contentY) / ENTRY_CARD_H;
        if (entryIdx >= 0 && entryIdx < (int)_state.entries.size()) {
            const OpdsEntry& e = _state.entries[entryIdx];

            if (e.isNavigation) {
                // Navigate into subcatalog
                _state.navStack.push_back(_state.currentUrl);
                _state.currentUrl = e.navUrl;
                fetchCurrentCatalog();
            } else if (e.acquisitionUrl.length() > 0) {
                // Download EPUB
                String filename = safeFilename(e.title);
                // Домашня бібліотека: номер книжки в Calibre — на початку імені файлу,
                // за ним синхронізується позиція (sync_book_id)
                int bi = e.acquisitionUrl.indexOf("/t5/book/");
                if (bi >= 0) {
                    int id = e.acquisitionUrl.substring(bi + 9).toInt();
                    if (id > 0) filename = String(id) + " " + filename;
                }
                String targetPath = String(BOOKS_DIR) + "/" + filename;

                // Уже є на картці (цей файл чи та сама книжка під іншим ім'ям) — просто відкрити її
                String have;
                if (SD.exists(targetPath)) have = targetPath;
                else bookOnDevice(e.title, e.author, &have);
                if (have.length()) {
                    Serial.printf("STORE: «%s» уже є — відкриваю %s\n", e.title.c_str(), have.c_str());
                    _state.openPath = have;
                    return;
                }

                _state.downloading = true;
                _state.downloadPct = 0;

                // Draw initial download screen
                opds_store_draw();

                const OpdsServer& server = _servers[_state.serverIndex];
                bool ok = _client.downloadEpub(
                    e.acquisitionUrl, targetPath,
                    server.username, server.password,
                    [](int pct) {
                        _state.downloadPct = pct;
                        wd_beat("download");
                        if (pct % 10 == 0) {
                            // Redraw progress
                            opds_store_draw();
                        }
                    }
                );

                _state.downloading = false;
                if (ok) {
                    _state.statusMsg = "Завантажено: " + e.title;
                    _needsLibraryRefresh = true;
                    _state.openPath = targetPath;          // і одразу відкрити
                } else {
                    _state.statusMsg = "Помилка: " + _client.getLastError();
                }
            }
        }
    }
}
