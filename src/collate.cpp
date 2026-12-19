#include "collate.h"

// Коди: 0 — кінець; 50 — пробіл/розділовий знак усередині; 60 — інший символ; 100–109 — цифри;
// 200–225 — латиниця; 300… — кирилиця в порядку CYR.
static const uint16_t CYR[] = {
    0x410, 0x411, 0x412, 0x413, 0x490, 0x414, 0x415, 0x401, 0x404, 0x416, 0x417, 0x418, 0x406, 0x407, 0x419,
    0x41A, 0x41B, 0x41C, 0x41D, 0x41E, 0x41F, 0x420, 0x421, 0x422, 0x423, 0x424, 0x425, 0x426, 0x427, 0x428,
    0x429, 0x42A, 0x42B, 0x42C, 0x42D, 0x42E, 0x42F,
};
static const int NCYR = sizeof(CYR) / sizeof(CYR[0]);

static uint32_t nextCp(const char*& p) {
    uint8_t c = (uint8_t)*p;
    if (!c) return 0;
    if (c < 0x80) { p++; return c; }
    int n = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 0;
    uint32_t cp = n == 1 ? (c & 0x1F) : n == 2 ? (c & 0x0F) : (c & 0x07);
    p++;
    for (int i = 0; i < n; i++) {
        if (((uint8_t)*p & 0xC0) != 0x80) return 0xFFFD;
        cp = (cp << 6) | ((uint8_t)*p & 0x3F);
        p++;
    }
    return n ? cp : 0xFFFD;
}

// Латиниця з діакритикою (Latin-1) — до базової літери
static char latinBase(uint32_t cp) {
    static const char* L1 = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    if (cp >= 0xC0 && cp <= 0xFF) {
        char b = L1[cp - 0xC0];
        return (b >= 'a' && b <= 'z') ? b - 32 : (b >= 'A' && b <= 'Z') ? b : 0;
    }
    return 0;
}

static uint16_t codeOf(uint32_t cp) {
    if (cp >= '0' && cp <= '9') return 100 + (cp - '0');
    if (cp >= 'a' && cp <= 'z') cp -= 32;
    if (cp >= 'A' && cp <= 'Z') return 200 + (cp - 'A');
    if (char b = latinBase(cp)) return 200 + (b - 'A');
    if (cp >= 0x430 && cp <= 0x44F) cp -= 0x20;           // а–я → А–Я
    else if (cp >= 0x450 && cp <= 0x45F) cp -= 0x50;      // ѐ–џ → Ѐ–Џ (ё, є, і, ї…)
    else if (cp == 0x491) cp = 0x490;                     // ґ
    for (int i = 0; i < NCYR; i++) if (CYR[i] == cp) return 300 + i;
    if (cp >= 0x400 && cp <= 0x4FF) return 300 + NCYR;     // інша кирилиця — у кінець
    if (cp == ' ' || cp == '\t' || cp == ',' || cp == '.' || cp == '-' || cp == ':' || cp == ';' ||
        cp == '!' || cp == '?' || cp == '\'' || cp == '"' || cp == '(' || cp == ')' || cp == '/' ||
        cp == 0xAB || cp == 0xBB || (cp >= 0x2010 && cp <= 0x2027)) return 50;
    return 60;
}

void collate_make(const String& s, CollKey& out) {
    const char* p = s.c_str();
    int n = 0;
    bool lastSep = true;                  // розділові знаки на початку — пропустити
    while (n < COLLATE_KEY_LEN) {
        uint32_t cp = nextCp(p);
        if (!cp) break;
        uint16_t c = codeOf(cp);
        if (c == 50) {
            if (lastSep) continue;
            lastSep = true;
        } else {
            lastSep = false;
        }
        out.c[n++] = c;
    }
    while (n > 0 && out.c[n - 1] == 50) n--;          // хвостові пробіли
    while (n < COLLATE_KEY_LEN) out.c[n++] = 0;
}

int collate_cmp(const CollKey& a, const CollKey& b) {
    for (int i = 0; i < COLLATE_KEY_LEN; i++)
        if (a.c[i] != b.c[i]) return a.c[i] < b.c[i] ? -1 : 1;
    return 0;
}

CollClass collate_class(uint16_t code) {
    if (code == 0) return COLL_END;
    if (code >= 300) return COLL_CYRILLIC;
    if (code >= 200) return COLL_LATIN;
    return COLL_SYMBOL;
}

String collate_label(uint16_t code) {
    if (code >= 100 && code <= 109) return String((char)('0' + code - 100));
    if (code >= 200 && code <= 225) return String((char)('A' + code - 200));
    if (code >= 300 && code < 300 + NCYR) {
        uint16_t cp = CYR[code - 300];
        char b[3] = {(char)(0xC0 | (cp >> 6)), (char)(0x80 | (cp & 0x3F)), 0};
        return String(b);
    }
    if (code == 50) return String("·");
    if (code == 0) return String("");
    return String("#");
}

String collate_author_sort(const String& author) {
    String a = author;
    int amp = a.indexOf(" & ");
    if (amp > 0) a = a.substring(0, amp);
    a.trim();
    if (a.indexOf(',') > 0) return a;     // уже «Прізвище, Ім'я»
    int sp = a.lastIndexOf(' ');
    if (sp <= 0) return a;
    return a.substring(sp + 1) + ", " + a.substring(0, sp);
}
