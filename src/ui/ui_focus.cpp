#include "ui_focus.h"
#include "../display.h"
#include <Arduino.h>
#include <vector>

struct FocusItem { int16_t x, y, w, h, tx, ty; uint32_t id; uint8_t group; };

static std::vector<FocusItem> _items;
static int _state = -1000;           // екран, для якого зібрано елементи
static uint32_t _ctx = 0;            // рівень у межах екрана
static bool _ctxSet = false;
static int _idx = 0;
static uint8_t _group = 0;             // група для наступних focus_add (focus_group)
static uint32_t _focusId = 0;        // id вибраного (якщо в нього є id) — щоб знайти його після перемальовування
static bool _collecting = false;     // після focus_prepare, до першого повного кадру
static bool _visible = false;        // позначка зараз у кадрі й на екрані

// Позначка: трикутник ▶ 12×22 ліворуч в елементі, по вертикалі посередині; під ним — збережені пікселі
static const int MW = 12, MH = 22;
static int _mx = 0, _my = 0;
static uint8_t _under[MW * MH];

// Чи область MW×MH — лише тло (без тексту й ліній)
static bool cleanAt(int x, int y, uint8_t bg) {
    for (int j = 0; j < MH; j++)
        for (int i = 0; i < MW; i++) {
            int d = (int)display_get_pixel(x + i, y + j) - (int)bg;
            if (d > 1 || d < -1) return false;
        }
    return true;
}

// Місце для позначки: ліворуч в елементі (▶); якщо там текст (вузька кнопка «?») — найближче чисте
// місце праворуч, і тоді позначка дивиться вліво (◀), на сам елемент
static void markerPos(const FocusItem& it, int& mx, int& my, bool& left) {
    my = it.y + (it.h - MH) / 2;
    uint8_t bg = display_get_pixel(it.x + 4, my + MH / 2);
    left = false;
    mx = it.x + 6;
    if (cleanAt(mx, my, bg)) return;
    for (int sx = it.x + 8; sx + MW + 2 <= it.x + it.w; sx += 2)
        if (cleanAt(sx, my, bg)) { mx = sx; left = true; return; }
    mx = it.x + 6;                                    // чистого місця немає — як є
}

static void drawMarker(const FocusItem& it) {
    bool left;
    markerPos(it, _mx, _my, left);
    int sum = 0;
    for (int j = 0; j < MH; j++)
        for (int i = 0; i < MW; i++) {
            uint8_t v = display_get_pixel(_mx + i, _my + j);
            _under[j * MW + i] = v;
            sum += v;
        }
    uint8_t c = sum / (MW * MH) < 8 ? 15 : 0;     // на темному (заголовок, темні вкладки) — білий
    for (int j = 0; j < MH; j++) {
        int len = (j <= MH / 2 ? j : MH - 1 - j) * MW / (MH / 2) + 1;
        if (len > MW) len = MW;
        for (int i = 0; i < len; i++) display_draw_pixel(left ? _mx + MW - 1 - i : _mx + i, _my + j, c);
    }
}

static void eraseMarker() {
    for (int j = 0; j < MH; j++)
        for (int i = 0; i < MW; i++) display_draw_pixel(_mx + i, _my + j, _under[j * MW + i]);
}

void focus_prepare(int state) {
    if (state != _state) { _idx = 0; _focusId = 0; _ctxSet = false; }
    _state = state;
    _items.clear();
    _group = 0;
    _collecting = true;
}

void focus_restart() {
    _items.clear();
    _group = 0;
    _collecting = true;
}

void focus_group(int g) { _group = (uint8_t)g; }

void focus_context(uint32_t key) {
    if (_ctxSet && key != _ctx) { _idx = 0; _focusId = 0; }
    _ctx = key;
    _ctxSet = true;
}

void focus_add_at(int x, int y, int w, int h, int tapX, int tapY, uint32_t id) {
    if (!_collecting || w <= 0 || h <= 0) return;
    _items.push_back({(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h, (int16_t)tapX, (int16_t)tapY, id, _group});
}

void focus_add(int x, int y, int w, int h, uint32_t id) { focus_add_at(x, y, w, h, x + w / 2, y + h / 2, id); }

void focus_overlay() {
    if (!_collecting) { _visible = false; return; }   // кадр не від екрана з елементами (напр. «Відкриваю…»)
    _collecting = false;
    _visible = false;
    if (_items.empty()) return;
    if (_focusId) {                                   // той самий елемент після перемальовування («Далі >»)
        for (int i = 0; i < (int)_items.size(); i++)
            if (_items[i].id == _focusId) { _idx = i; break; }
    }
    if (_idx < 0 || _idx >= (int)_items.size()) _idx = 0;
    _focusId = _items[_idx].id;
    drawMarker(_items[_idx]);
    _visible = true;
}

int focus_count() { return (int)_items.size(); }
bool focus_visible() { return _visible; }

// Перенести позначку на елемент to (показати чи попросити перемалювати)
static int moveTo(int to);

// Наступний (dir=+1) чи попередній елемент тієї ж групи, по колу: лише пункти меню, лише плитки тощо
int focus_move(int dir) {
    int n = (int)_items.size();
    if (n == 0) return 0;
    if (_idx < 0 || _idx >= n) _idx = 0;
    uint8_t g = _items[_idx].group;
    int to = _idx;
    for (int k = 1; k <= n; k++) {
        int i = ((_idx + dir * k) % n + n) % n;
        if (_items[i].group == g) { to = i; break; }
    }
    return moveTo(to);
}

// Перший елемент наступної групи (групи — в порядку, як їх назвав екран), по колу
int focus_next_group() {
    int n = (int)_items.size();
    if (n == 0) return 0;
    if (_idx < 0 || _idx >= n) _idx = 0;
    uint8_t g = _items[_idx].group;
    int i = _idx;
    while (i < n && _items[i].group == g) i++;          // кінець поточного блоку
    int to = -1;
    for (int k = 0; k < n; k++) {                      // перший елемент з іншою групою далі по колу
        int j = (i + k) % n;
        if (_items[j].group != g) {
            uint8_t ng = _items[j].group;              // і найперший елемент цієї групи
            for (int m = 0; m < n; m++) if (_items[m].group == ng) { to = m; break; }
            break;
        }
    }
    if (to < 0) to = _idx;                             // одна група на екрані
    return moveTo(to);
}

static int moveTo(int to) {
    int was = _idx;
    _idx = to;
    _focusId = _items[_idx].id;
    if (!_visible) return 2;
    if (_idx == was) return 1;
    int ox = _mx, oy = _my;
    eraseMarker();
    drawMarker(_items[_idx]);
    // Оновити лише дві крихітні області (або одну, якщо вони поруч)
    int x0 = min(ox, _mx), y0 = min(oy, _my), x1 = max(ox, _mx) + MW, y1 = max(oy, _my) + MH;
    if ((x1 - x0) * (y1 - y0) <= 6 * MW * MH * 4) {
        display_update_reader_body(x0, y0, x1 - x0, y1 - y0);
    } else {
        display_update_reader_body(ox, oy, MW, MH);
        display_update_reader_body(_mx, _my, MW, MH);
    }
    return 1;
}

bool focus_target(int& x, int& y) {
    if (_items.empty() || _idx < 0 || _idx >= (int)_items.size()) return false;
    x = _items[_idx].tx;
    y = _items[_idx].ty;
    return true;
}
