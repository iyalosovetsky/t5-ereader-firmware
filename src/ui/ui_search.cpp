#include "ui_search.h"
#include "ui_focus.h"
#include "../display.h"
#include "../collate.h"
#include "config.h"
#include <algorithm>

extern void drawHeader(const char* title, bool showBattery);

static const int W = PORTRAIT_W;
static const int H = PORTRAIT_H;
static const int CRUMB_H = 44;                 // рядок «де я»
static const int TOP = HEADER_HEIGHT + CRUMB_H;
static const int BOTTOM = H - FOOTER_HEIGHT;
static const int ROW_H = 104;                  // рядок книжки в списку
static const int NAV_H = 56;                   // «‹ Назад  1 / 3  Далі ›»
static const int MAX_TILES = 8;

struct Node { int lo, hi, depth; String label; };
struct Tile { int lo, hi, depth; String label; String who; };   // who — автор, якщо плитка ділить його назви

static std::vector<BookInfo>* _books = nullptr;
static std::vector<int> _items;                // індекси в *_books, за ключем
static bool _byAuthor = false;
static int _optX[3] = {0, 0, 0};                 // межі варіантів «назва», «автор» у заголовку (для дотику)
static String _scope;                          // назва вкладки бібліотеки
static std::vector<Node> _path;                // від кореня
static std::vector<Tile> _tiles;               // плитки поточного вузла (порожньо — список книжок)
static int _leafScroll = 0;
static String _msg;

// Ключ пошуку: за назвою — назва; за автором — автор, а далі назва (один автор з десятками книжок —
// Стругацькі, Азимов — ділиться далі за назвами, а не лишається списком на 14 сторінок)
static int keyLen() { return _byAuthor ? COLLATE_KEY_LEN * 2 : COLLATE_KEY_LEN; }
static uint16_t code(int item, int pos) {
    const BookInfo& b = (*_books)[_items[item]];
    if (!_byAuthor) return b.titleKey.c[pos];
    return pos < COLLATE_KEY_LEN ? b.authorKey.c[pos] : b.titleKey.c[pos - COLLATE_KEY_LEN];
}

static int rowsFit(bool withNav) {
    return (BOTTOM - TOP - 8 - (withNav ? NAV_H : 0)) / ROW_H;
}

static void sortItems() {
    std::stable_sort(_items.begin(), _items.end(), [](int a, int b) {
        const BookInfo& x = (*_books)[a];
        const BookInfo& y = (*_books)[b];
        int c = _byAuthor ? collate_cmp(x.authorKey, y.authorKey) : 0;
        if (c == 0) c = collate_cmp(x.titleKey, y.titleKey);
        return c < 0;
    });
}

// Нижній регістр для літер після першої («Ка», «Кл»): String::toLowerCase не вміє кирилицю
static String lowerUtf8(const String& s) {
    String o;
    const char* p = s.c_str();
    while (*p) {
        uint8_t c = (uint8_t)*p;
        if (c < 0x80) { o += (char)tolower(c); p++; continue; }
        if ((c & 0xE0) == 0xC0 && p[1]) {
            uint16_t cp = ((c & 0x1F) << 6) | ((uint8_t)p[1] & 0x3F);
            if (cp >= 0x410 && cp <= 0x42F) cp += 0x20;
            else if (cp >= 0x400 && cp <= 0x40F) cp += 0x50;
            else if (cp == 0x490) cp = 0x491;
            o += (char)(0xC0 | (cp >> 6));
            o += (char)(0x80 | (cp & 0x3F));
            p += 2;
            continue;
        }
        o += (char)c;
        p++;
    }
    return o;
}

static String charLabel(uint16_t code, bool first) {
    String l = collate_label(code);
    if (l == "·") return first ? String("·") : String(" ");
    return first ? l : lowerUtf8(l);
}

// Одиниця поділу: книжки [lo, hi), що різняться символом на позиції depth (підпис — символи 0..depth)
struct Unit { int lo, hi, depth; };

static String unitLabel(const Unit& u) {
    String s;
    int from = 0;
    if (_byAuthor && u.depth >= COLLATE_KEY_LEN) from = COLLATE_KEY_LEN;   // уже в межах одного автора — назва
    for (int i = from; i <= u.depth && i < keyLen() && code(u.lo, i); i++) s += charLabel(code(u.lo, i), i == from);
    s.trim();
    return s;
}

// [lo, hi) — на групи за символом на позиції d; одна група — глибше. false — ключі однакові до кінця.
static bool splitRange(int lo, int hi, int d, std::vector<Unit>& out) {
    std::vector<Unit> g;
    while (d < keyLen()) {
        g.clear();
        int s = lo;
        for (int i = lo + 1; i <= hi; i++)
            if (i == hi || code(i, d) != code(s, d)) { g.push_back({s, i, d}); s = i; }
        if (g.size() > 1) break;
        d++;
    }
    if (g.size() <= 1) return false;
    out.insert(out.end(), g.begin(), g.end());
    return true;
}

// Плитки вузла: групи за першим символом, що відрізняє книжки; поки плиток менше 8, найбільша група
// дробиться на наступну літеру («К» 31 → «Ка», «Ке», «Кл»…); якщо одиниць більше 8 — сусідні зливаються
// в плитки рівні за кількістю книжок («А–В»). Цифри/латиниця/кирилиця не змішуються, якщо плиток вистачає.
static void buildTiles() {
    _tiles.clear();
    _leafScroll = 0;
    const Node& n = _path.back();
    int count = n.hi - n.lo;
    if (count <= rowsFit(false)) return;                // мало — одразу список
    std::vector<Unit> units;
    if (!splitRange(n.lo, n.hi, n.depth, units)) return; // однакові ключі (той самий автор) — список зі сторінками
    std::vector<bool> fixedU(units.size(), false);
    // дробити найбільшу, поки вона більша за восьму частину (до 16 одиниць), тоді злити в ≤8 рівних плиток
    int target = std::max(rowsFit(false), (count + MAX_TILES - 1) / MAX_TILES);
    while ((int)units.size() < MAX_TILES * 2) {
        int best = -1;
        for (int u = 0; u < (int)units.size(); u++) {
            int sz = units[u].hi - units[u].lo;
            if (!fixedU[u] && sz > target && (best < 0 || sz > units[best].hi - units[best].lo)) best = u;
        }
        if (best < 0) break;
        std::vector<Unit> sub;
        if (!splitRange(units[best].lo, units[best].hi, units[best].depth + 1, sub)) { fixedU[best] = true; continue; }
        units.erase(units.begin() + best);
        fixedU.erase(fixedU.begin() + best);
        units.insert(units.begin() + best, sub.begin(), sub.end());
        fixedU.insert(fixedU.begin() + best, sub.size(), false);
    }
    int T = std::min<int>(MAX_TILES, units.size());
    auto clsOf = [&](const Unit& u) {
        int p = _byAuthor && u.depth >= COLLATE_KEY_LEN ? COLLATE_KEY_LEN : 0;
        return collate_class(code(u.lo, p));
    };
    std::vector<std::pair<int, int>> cls;               // [перша одиниця, кінець) одного класу
    for (int g = 0; g < (int)units.size();) {
        int e = g + 1;
        while (e < (int)units.size() && clsOf(units[e]) == clsOf(units[g])) e++;
        cls.push_back({g, e});
        g = e;
    }
    if ((int)cls.size() > T) cls = {{0, (int)units.size()}};
    std::vector<int> share(cls.size(), 1);
    int left = T - (int)cls.size();
    while (left > 0) {                                  // найбільша частка книжок на плитку — отримує ще одну
        int best = -1;
        float bestLoad = 0;
        for (size_t c = 0; c < cls.size(); c++) {
            if (share[c] >= cls[c].second - cls[c].first) continue;
            int books = units[cls[c].second - 1].hi - units[cls[c].first].lo;
            float load = (float)books / share[c];
            if (load > bestLoad) { bestLoad = load; best = (int)c; }
        }
        if (best < 0) break;
        share[best]++;
        left--;
    }
    for (size_t c = 0; c < cls.size(); c++) {
        int g = cls[c].first, gEnd = cls[c].second, parts = share[c];
        for (int p = 0; p < parts && g < gEnd; p++) {
            int remainingParts = parts - p;
            float target = (float)(units[gEnd - 1].hi - units[g].lo) / remainingParts;
            int startG = g, sum = 0;
            while (g < gEnd) {
                int sz = units[g].hi - units[g].lo;
                if (g > startG && (sum + sz / 2.0f > target || gEnd - g < remainingParts)) break;
                sum += sz;
                g++;
                if (sum >= target) break;
            }
            if (p == parts - 1) g = gEnd;                 // остання плитка класу — усе, що лишилось
            const Unit& a = units[startG];
            const Unit& b = units[g - 1];
            int depth = a.depth;
            for (int u = startG; u < g; u++) depth = std::min(depth, units[u].depth);
            String label, who;
            bool titleLevel = _byAuthor && a.depth >= COLLATE_KEY_LEN && b.depth >= COLLATE_KEY_LEN;
            if (n.depth == 0 && clsOf(a) == COLL_SYMBOL && a.depth == 0) label = "0–9 #";   // цифри й символи
            else {
                auto lab = [&](const Unit& u) {           // частина-назва серед авторів — у лапках
                    String l = unitLabel(u);
                    return (_byAuthor && !titleLevel && u.depth >= COLLATE_KEY_LEN) ? "«" + l + "»" : l;
                };
                label = startG == g - 1 ? lab(a) : lab(a) + "–" + lab(b);
            }
            if (titleLevel) {                             // назви одного автора: «А–Д» і хто
                label = "«" + label + "»";
                who = (*_books)[_items[a.lo]].authorSort;
                int comma = who.indexOf(',');
                if (comma > 0) who = who.substring(0, comma);
            }
            _tiles.push_back({a.lo, b.hi, depth, label, who});
        }
    }
}

void ui_search_open(std::vector<BookInfo>& books, const std::vector<int>& filtered, bool byAuthor, const char* scope) {
    _books = &books;
    _byAuthor = byAuthor;
    _scope = scope ? scope : "";
    _msg = "";
    ui_search_rebuild(filtered);
}

void ui_search_rebuild(const std::vector<int>& filtered) {
    if (!_books) return;
    _items = filtered;
    sortItems();
    _path.clear();
    _path.push_back({0, (int)_items.size(), 0, String("")});
    buildTiles();
}

void ui_search_set_message(const String& m) { _msg = m; }

static String fit(String s, int maxW) {
    while (s.length() > 3 && display_text_width(s.c_str()) > maxW) s = text_shorten(s);
    return s;
}

static String bookLine(const BookInfo& b, bool author) {
    String s = author ? b.author : b.title;
    s.trim();
    return s;
}

static const char* FOOT[3] = {"‹ Вгору", "Початок", "Бібліотека"};

static void drawFooter() {
    display_set_font_size(2);
    int y = BOTTOM;
    display_draw_filled_rect(0, y, W, FOOTER_HEIGHT, 13);
    display_draw_hline(0, y, W, 8);
    for (int i = 0; i < 3; i++) {
        int x0 = i * W / 3, x1 = (i + 1) * W / 3;
        if (i > 0) display_draw_filled_rect(x0 - 1, y + 4, 2, FOOTER_HEIGHT - 8, 8);
        bool dim = i < 2 && _path.size() <= 1;
        int tw = display_text_width(FOOT[i]);
        display_draw_text((x0 + x1 - tw) / 2, y + FOOTER_HEIGHT - 12, FOOT[i], dim ? 11 : 3);
    }
}

static void drawCrumb() {
    display_draw_filled_rect(0, HEADER_HEIGHT, W, CRUMB_H, 14);
    display_set_font_size(1);
    String c = _scope;
    for (size_t i = 1; i < _path.size(); i++) c += String(" › ") + _path[i].label;
    const Node& n = _path.back();
    char cnt[24];
    snprintf(cnt, sizeof cnt, "%d кн.", n.hi - n.lo);
    int cw = display_text_width(cnt);
    c = fit(c, W - MARGIN_X * 2 - cw - 16);
    display_draw_text(MARGIN_X, HEADER_HEIGHT + CRUMB_H - 14, c.c_str(), 4);
    display_draw_text(W - MARGIN_X - cw, HEADER_HEIGHT + CRUMB_H - 14, cnt, 6);
    display_draw_hline(0, HEADER_HEIGHT + CRUMB_H, W, 10);
    display_set_font_size(2);
}

static void tileGeom(int i, int n, int& x, int& y, int& w, int& h) {
    int cols = 2, rows = (n + 1) / 2;
    int gap = 14;
    int areaTop = TOP + 12, areaH = BOTTOM - areaTop - 12;
    w = (W - MARGIN_X * 2 - gap) / cols;
    h = (areaH - gap * (rows - 1)) / rows;
    x = MARGIN_X + (i % cols) * (w + gap);
    y = areaTop + (i / cols) * (h + gap);
}

static void drawTiles() {
    int n = (int)_tiles.size();
    for (int i = 0; i < n; i++) {
        const Tile& t = _tiles[i];
        int x, y, w, h;
        tileGeom(i, n, x, y, w, h);
        display_draw_rect(x, y, w, h, 0);
        display_draw_rect(x + 1, y + 1, w - 2, h - 2, 0);
        // підпис (великий) — у верхній частині, під ним кількість, унизу — перша й остання книжка плитки
        display_set_font_size(4);
        if (display_text_width(t.label.c_str()) > w - 24) display_set_font_size(2);
        String lab = fit(t.label, w - 24);
        bool samples = h >= 150;
        int labY = samples ? y + h * 33 / 100 + 14 : y + h / 2 + 2;
        display_draw_text(x + (w - display_text_width(lab.c_str())) / 2, labY, lab.c_str(), 0);
        display_set_font_size(1);
        char cnt[24];
        snprintf(cnt, sizeof cnt, "%d кн.", t.hi - t.lo);
        display_draw_text(x + (w - display_text_width(cnt)) / 2, labY + 34, cnt, 6);
        if (t.who.length()) {
            String wh = fit(t.who, w - 20);
            display_draw_text(x + (w - display_text_width(wh.c_str())) / 2, y + 30, wh.c_str(), 6);
        }
        if (samples) {
            display_draw_hline(x + 16, y + h - 62, w - 32, 13);
            bool byA = _byAuthor && !t.who.length();          // у межах автора — назви
            String a = fit(bookLine((*_books)[_items[t.lo]], byA), w - 20);
            String b = fit(bookLine((*_books)[_items[t.hi - 1]], byA), w - 20);
            display_draw_text(x + (w - display_text_width(a.c_str())) / 2, y + h - 40, a.c_str(), 8);
            if (t.hi - t.lo > 1)
                display_draw_text(x + (w - display_text_width(b.c_str())) / 2, y + h - 14, b.c_str(), 8);
        }
        display_set_font_size(2);
        focus_add(x, y, w, h);
    }
}

static void drawList() {
    const Node& n = _path.back();
    int count = n.hi - n.lo;
    bool paged = count > rowsFit(false);
    int rows = rowsFit(paged);
    int y = TOP + 8;
    for (int i = n.lo + _leafScroll; i < n.hi && i < n.lo + _leafScroll + rows; i++) {
        const BookInfo& b = (*_books)[_items[i]];
        if (i > n.lo + _leafScroll) display_draw_hline(MARGIN_X, y - 4, W - MARGIN_X * 2, 12);
        int pct = library_percent(b);
        char right[16] = "";
        if (pct >= 0) snprintf(right, sizeof right, "%d%%", pct);
        int rw = right[0] ? display_text_width(right) + 12 : 0;
        String title = fit(b.title.length() ? b.title : String("(без назви)"), W - MARGIN_X * 2 - rw - 10);
        display_draw_text(MARGIN_X + 6, y + 36, title.c_str(), 0);
        if (right[0]) display_draw_text(W - MARGIN_X - rw + 12, y + 36, right, 4);
        display_set_font_size(1);
        const char* badge = "Calibre";                   // ще не на картці: тап — докачати й читати
        int bw = b.remote ? display_text_width(badge) + 16 : 0;
        String meta = b.author;
        meta.trim();
        meta = fit(meta, W - MARGIN_X * 2 - 10 - (bw ? bw + 12 : 0));
        display_draw_text(MARGIN_X + 6, y + 76, meta.c_str(), 8);
        if (b.remote) {
            display_draw_rect(W - MARGIN_X - bw, y + 54, bw, 30, 8);
            display_draw_text(W - MARGIN_X - bw + 8, y + 76, badge, 6);
        }
        display_set_font_size(2);
        focus_add(0, y, W, ROW_H - 8);
        y += ROW_H;
    }
    if (paged) {
        int pages = (count + rows - 1) / rows, page = _leafScroll / rows + 1;
        int ny = BOTTOM - NAV_H / 2 + 12;
        if (_leafScroll > 0) display_draw_text(MARGIN_X, ny, "‹ Назад", 4);
        if (_leafScroll + rows < count) display_draw_text(W - MARGIN_X - display_text_width("Далі ›"), ny, "Далі ›", 4);
        int fy = BOTTOM - NAV_H;
        focus_group(1);
        if (_leafScroll > 0) focus_add_at(0, fy, MARGIN_X + display_text_width("‹ Назад") + 10, NAV_H, MARGIN_X + 20, fy + NAV_H / 2, 0x100);
        if (_leafScroll + rows < count)
            focus_add_at(W - MARGIN_X - display_text_width("Далі ›") - 30, fy, display_text_width("Далі ›") + 30, NAV_H,
                         W - MARGIN_X - 20, fy + NAV_H / 2, 0x101);
        char pg[20];
        snprintf(pg, sizeof pg, "%d / %d", page, pages);
        display_draw_text((W - display_text_width(pg)) / 2, ny, pg, 6);
    }
}

void ui_search_draw() {
    display_set_font_size(2);
    display_fill_screen(15);
    drawHeader("Пошук:", false);
    {   // обидва режими праворуч від «Пошук:»: поточний — у дужках і білий, інший — сірий; дотик обирає
        const char* opt[2] = {"назва", "автор"};
        int y = HEADER_HEIGHT - 18;
        int x = MARGIN_X + display_text_width("Пошук:") + 24;
        for (int i = 0; i < 2; i++) {
            bool cur = (i == 1) == _byAuthor;
            String t = cur ? String("[ ") + opt[i] + " ]" : String("  ") + opt[i] + "  ";
            int w = display_text_width(t.c_str());
            display_draw_text(x, y, t.c_str(), cur ? 15 : 12);
            _optX[i] = x;
            _optX[i + 1] = x + w;
            x += w + 20;
        }
    }
    drawCrumb();
    {   // рівень плиток (пройшли вглиб чи вгору, інший режим) — позначка на першому елементі
        const Node& n = _path.back();
        focus_context((uint32_t)_byAuthor ^ ((uint32_t)_path.size() << 1) ^ ((uint32_t)n.lo << 6) ^ ((uint32_t)n.hi << 19));
    }
    if (_items.empty()) {
        const char* m = "У цьому списку книжок немає";
        display_draw_text((W - display_text_width(m)) / 2, H / 2, m, 6);
    } else if (_tiles.empty()) {
        drawList();
    } else {
        drawTiles();
    }
    if (_msg.length()) {
        int by = BOTTOM - 46;
        display_draw_filled_rect(0, by, W, 44, 0);
        String m = fit(_msg, W - 20);
        display_draw_text((W - display_text_width(m.c_str())) / 2, by + 31, m.c_str(), 15);
        _msg = "";
    }
    drawFooter();
    focus_group(2);
    for (int i = 0; i < 3; i++) {                     // кнопки внизу (крім неактивних на корені), тоді назва / автор
        if (i < 2 && _path.size() <= 1) continue;
        focus_add(i * W / 3, BOTTOM, W / 3, FOOTER_HEIGHT, 0x200 + i);
    }
    focus_group(3);
    for (int i = 0; i < 2; i++) focus_add(_optX[i] - 16, 0, _optX[i + 1] - _optX[i] + 16, HEADER_HEIGHT, 0x300 + i);
    display_update_medium();
}

bool ui_search_up() {
    if (_path.size() <= 1) return false;
    _path.pop_back();
    buildTiles();
    // пройдені вузли з однією плиткою не лишаємо: вони б одразу повели вниз
    return true;
}

bool ui_search_turn(int delta) {
    if (!_tiles.empty() || _path.empty()) return false;
    const Node& n = _path.back();
    int count = n.hi - n.lo;
    int rows = rowsFit(count > rowsFit(false));
    if (count <= rows) return false;
    int was = _leafScroll;
    if (delta > 0 && _leafScroll + rows < count) _leafScroll += rows;
    if (delta < 0) _leafScroll = std::max(0, _leafScroll - rows);
    return _leafScroll != was;
}

AppState ui_search_touch(int x, int y, int* openIndex) {
    *openIndex = -1;
    if (y < HEADER_HEIGHT) {                             // назва / автор: дотик по варіанту, решта заголовка — перемкнути
        bool want = x >= _optX[1] && x < _optX[2] + 20 ? true : (x >= _optX[0] - 20 && x < _optX[1] ? false : !_byAuthor);
        if (want == _byAuthor) return STATE_SEARCH;
        _byAuthor = want;
        std::vector<int> all(_items);
        ui_search_rebuild(all);
        return STATE_SEARCH;
    }
    if (y >= BOTTOM) {
        int i = x * 3 / W;
        if (i == 0) { ui_search_up(); return STATE_SEARCH; }
        if (i == 1) {
            while (_path.size() > 1) _path.pop_back();
            buildTiles();
            return STATE_SEARCH;
        }
        return STATE_LIBRARY;
    }
    if (y < TOP || _items.empty()) return STATE_SEARCH;
    if (!_tiles.empty()) {
        int n = (int)_tiles.size();
        for (int i = 0; i < n; i++) {
            int tx, ty, tw, th;
            tileGeom(i, n, tx, ty, tw, th);
            if (x >= tx && x < tx + tw && y >= ty && y < ty + th) {
                const Tile& t = _tiles[i];
                _path.push_back({t.lo, t.hi, t.depth, t.label});
                buildTiles();
                return STATE_SEARCH;
            }
        }
        return STATE_SEARCH;
    }
    const Node& n = _path.back();
    int count = n.hi - n.lo;
    bool paged = count > rowsFit(false);
    int rows = rowsFit(paged);
    if (paged && y >= BOTTOM - NAV_H) {
        ui_search_turn(x < W / 2 ? -1 : 1);
        return STATE_SEARCH;
    }
    int r = (y - TOP - 8) / ROW_H;
    int i = n.lo + _leafScroll + r;
    if (r >= 0 && r < rows && i < n.hi) *openIndex = _items[i];
    return STATE_SEARCH;
}
