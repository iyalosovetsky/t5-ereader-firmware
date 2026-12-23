#include "debug_console.h"
#include <Arduino.h>
#include <vector>
#include "display.h"
#include "touch.h"
#include "config.h"
#include <SD.h>
#include <soc/io_mux_reg.h>
#include <soc/gpio_struct.h>
#include "epub.h"
#include <esp_rom_crc.h>
#include <esp_heap_caps.h>
#include <soc/soc_memory_types.h>
#include "soc/usb_serial_jtag_struct.h"
#include "sd_diskio.h"
#include "ff.h"
#include "diskio.h"
#include "library.h"
#include "battery.h"
#include "settings.h"
#include "sync.h"
#include <Wire.h>

void debug_dump_page();
void debug_open(const String& path);   // main.cpp
void debug_sd_drop(int holdSec, int fakeStatus);   // main.cpp
void debug_jump(int spine, const String& quote);   // main.cpp
void debug_print_resets();   // main.cpp
void debug_deep_sleep(int sec);   // main.cpp
void debug_splash(bool on, bool sleepView = false);       // main.cpp
void debug_sleep_stat();       // main.cpp
bool usb_host_active();   // main.cpp: current reader page lines

extern "C" volatile uint32_t epd_i2s_timeouts, epd_rmt_timeouts, epd_task_fails, epd_frame_timeouts;

static String _line;
static int _btn = 0;
static int _boot = 0;

int debug_console_take_button() { int n = _btn; _btn = 0; return n; }
int debug_console_take_boot() { int n = _boot; _boot = 0; return n; }

static bool _passive = false;   // викликано з довгої операції: лише shot/state/heap

static void cmd(const String& c, int appState) {
    if (_passive && c != "shot" && c != "state" && c != "heap" && c.length()) { Serial.println("BUSY"); return; }
    int x = 0, y = 0, ms = 0, n = 0;
    if (c == "shot") {
        const uint8_t* fb = display_portrait_fb();
        const size_t len = PORTRAIT_W * PORTRAIT_H / 2;
        if (!fb) { Serial.println("ERR no framebuffer"); return; }
        Serial.printf("SHOT %d %d %u\n", display_width(), display_height(), (unsigned)len);
        for (size_t i = 0; i < len; i += 4096) Serial.write(fb + i, min((size_t)4096, len - i));
        Serial.print("\nEND\n");
    } else if (sscanf(c.c_str(), "tap %d %d", &x, &y) == 2) {
        touch_inject(x, y, 80); Serial.println("OK");
    } else if ((n = sscanf(c.c_str(), "hold %d %d %d", &x, &y, &ms)) >= 2) {
        touch_inject(x, y, n == 3 ? ms : 900); Serial.println("OK");
    } else if (c.startsWith("boot")) {           // boot [N] — N натискань кнопки BOOT (наступна сторінка)
        _boot = c.length() > 5 ? c.substring(5).toInt() : 1; Serial.println("OK");
    } else if (c.startsWith("btn")) {
        _btn = c.length() > 4 ? c.substring(4).toInt() : 1; Serial.println("OK");
    } else if (c.startsWith("dsleep")) {         // dsleep N — глибокий сон, як від кнопки, з пробудженням за N с
        Serial.println("OK"); Serial.flush();
        debug_deep_sleep(c.length() > 7 ? c.substring(7).toInt() : 20);
    } else if (c == "splash" || c == "unsplash") {   // стартовий екран лише в кадр — для знімка (shot)
        debug_splash(c == "splash");
    } else if (c == "sleepview") {                    // екран сну з годинником лише в кадр; назад — unsplash
        debug_splash(true, true);
    } else if (c == "page") {
        debug_dump_page();
        Serial.println("END");
    } else if (c == "usb") {
        uint32_t a = USB_SERIAL_JTAG.fram_num.sof_frame_index; delay(5);
        uint32_t b = USB_SERIAL_JTAG.fram_num.sof_frame_index;
        Serial.printf("USB frame %u -> %u active=%d\n", (unsigned)a, (unsigned)b, (int)usb_host_active());
    } else if (c.startsWith("crc ")) {           // crc /books/x.epub — CRC32 файлу на SD
        File f = SD.open(c.substring(4), FILE_READ);
        if (!f) { Serial.println("CRC ERR open"); return; }
        static uint8_t buf[4096]; uint32_t crc = 0; size_t total = 0; unsigned long t0 = millis();
        while (int n = f.read(buf, sizeof buf)) { crc = esp_rom_crc32_le(crc, buf, n); total += n; }
        f.close();
        Serial.printf("CRC %08x %u %lums\n", (unsigned)crc, (unsigned)total, millis() - t0);
    } else if (c.startsWith("head ")) {          // head <path> <offset> <n> — сирі байти файлу
        int sp = c.indexOf(' ', 5); String path = c.substring(5, sp);
        long off = 0, n = 0; sscanf(c.c_str() + sp + 1, "%ld %ld", &off, &n);
        File f = SD.open(path, FILE_READ);
        if (!f) { Serial.println("HEAD ERR"); return; }
        f.seek(off); static uint8_t buf[4096]; n = f.read(buf, min(n, (long)sizeof buf)); f.close();
        Serial.printf("HEAD %ld\n", n); Serial.write(buf, n); Serial.print("\nEND\n");
    } else if (c.startsWith("zipverify ")) {     // zipverify <epub> — кожен запис розпакувати й звірити CRC32
        ZipReader z;
        String bad;
        unsigned long t0 = millis();
        bool ok = z.open(c.substring(10).c_str()) && z.verifyAll(bad);
        z.close();
        Serial.printf("ZIPVERIFY %s %lums %s\n", ok ? "OK" : "BAD", millis() - t0, bad.c_str());
    } else if (c.startsWith("zipcrc ")) {        // zipcrc <epub> <entry> — розпакувати readFile і звірити CRC
        int sp = c.indexOf(' ', 7);
        String path = c.substring(7, sp), name = c.substring(sp + 1);
        ZipReader z;
        if (!z.open(path.c_str())) { Serial.println("ZIPCRC ERR open"); return; }
        uint32_t want = 0, cs = 0, us = 0; uint16_t m = 0;
        z.getFileSignature(name.c_str(), want, cs, us, m);
        size_t n = 0; unsigned long t0 = millis();
        uint8_t* d = z.readFile(name.c_str(), &n);
        if (!d) { Serial.println("ZIPCRC ERR read"); z.close(); return; }
        uint32_t got = esp_rom_crc32_le(0, d, n);
        Serial.printf("ZIPCRC got=%08x want=%08x size=%u method=%u %lums psram=%d\n", (unsigned)got, (unsigned)want,
                      (unsigned)n, m, millis() - t0, (int)esp_ptr_external_ram(d));
        free(d); z.close();
    } else if (c == "wtest") {                   // запис 120 КБ рядками, як кеш рядків, і перевірка читанням
        const char* path = "/books/.wtest.txt";
        File f = SD.open(path, FILE_WRITE);
        if (!f) { Serial.println("WTEST ERR open"); return; }
        uint32_t crcW = 0; size_t total = 0;
        for (int i = 0; total < 120000; i++) {
            String line = "Рядок " + String(i) + " — перевірка запису ABCDEFGHIJ abcdefghij 0123456789";
            f.print(line); f.print('\n');
            crcW = esp_rom_crc32_le(crcW, (const uint8_t*)line.c_str(), line.length());
            crcW = esp_rom_crc32_le(crcW, (const uint8_t*)"\n", 1);
            total += line.length() + 1;
        }
        f.close();
        f = SD.open(path, FILE_READ);
        static uint8_t buf[4096]; uint32_t crcR = 0; size_t r = 0;
        while (int n = f.read(buf, sizeof buf)) { crcR = esp_rom_crc32_le(crcR, buf, n); r += n; }
        f.close();
        Serial.printf("WTEST wrote=%u read=%u crcW=%08x crcR=%08x %s\n", (unsigned)total, (unsigned)r,
                      (unsigned)crcW, (unsigned)crcR, crcW == crcR ? "OK" : "BAD");
    } else if (c.startsWith("strip ")) {         // strip <epub> <entry> <needle> — stripHtml і шматок довкола needle
        int a = c.indexOf(' ', 6), b = c.indexOf(' ', a + 1);
        String path = c.substring(6, a), name = c.substring(a + 1, b), needle = c.substring(b + 1);
        ZipReader z; size_t n = 0;
        if (!z.open(path.c_str())) { Serial.println("STRIP ERR open"); return; }
        uint8_t* d = z.readFile(name.c_str(), &n); z.close();
        if (!d) { Serial.println("STRIP ERR read"); return; }
        EpubParser p;
        String t = p.stripHtml((const char*)d, n); free(d);
        int at = t.indexOf(needle);
        if (at < 0) at = 100;
        String part = t.substring(max(0, at - 100), min((int)t.length(), at + 600));
        Serial.printf("STRIP len=%u at=%d crc=%08x n=%u\n", (unsigned)t.length(), at,
                      (unsigned)esp_rom_crc32_le(0, (const uint8_t*)t.c_str(), t.length()), (unsigned)part.length());
        Serial.print(part); Serial.print("\nEND\n");
    } else if (c.startsWith("jump ")) {          // jump <spine> <цитата> — перехід за цитатою (як після синхронізації)
        int sp = c.indexOf(' ', 5);
        debug_jump(c.substring(5, sp).toInt(), c.substring(sp + 1));
    } else if (c == "hangtest") {               // перевірка програмного сторожового таймера: цикл навмисно стоїть
        Serial.println("HANGTEST");
        wd_beat("hangtest");
        for (;;) delay(1000);
    } else if (c.startsWith("open ")) {           // open <шлях> — відкрити книжку (і схованого дубліката)
        debug_open(c.substring(5));
    } else if (c == "gpio0") {                  // як налаштовано GPIO0 (CFG_STR панелі + кнопка BOOT)
        uint32_t mux = REG_READ(IO_MUX_GPIO0_REG);
        Serial.printf("GPIO0 out_sel=%u oen_sel=%u oen_inv=%u enable=%u out=%u in=%u mux=0x%08x mcu_sel=%u ie=%u pu=%u\n",
                      (unsigned)GPIO.func_out_sel_cfg[0].func_sel, (unsigned)GPIO.func_out_sel_cfg[0].oen_sel,
                      (unsigned)GPIO.func_out_sel_cfg[0].oen_inv_sel, (unsigned)(GPIO.enable & 1), (unsigned)(GPIO.out & 1),
                      (unsigned)(GPIO.in & 1), (unsigned)mux, (unsigned)((mux >> MCU_SEL_S) & 7),
                      (unsigned)((mux & FUN_IE) ? 1 : 0), (unsigned)((mux & FUN_PU) ? 1 : 0));
    } else if (c.startsWith("sddrop")) {        // sddrop [N [S]] — як «картка відпала»; N с не монтувати; S — показати стан
        String a = c.length() > 7 ? c.substring(7) : String();   // 1 немає, 2 без файлової системи, 3 помилка
        int sp = a.indexOf(' ');
        debug_sd_drop(a.toInt(), sp > 0 ? a.substring(sp + 1).toInt() : -1);
        Serial.println("SDDROP");
    } else if (c == "i2c") {                    // i2c — хто відповідає на шині сенсора (SDA 18 / SCL 17)
        for (uint8_t a = 1; a < 127; a++) {
            Wire.beginTransmission(a);
            if (Wire.endTransmission() == 0) Serial.printf("I2C 0x%02X\n", a);
        }
        Serial.println("END");
    } else if (c == "rtc") {                    // rtc — сирі регістри PCF8563 (0x51): 00..08
        Wire.beginTransmission(0x51); Wire.write(0x00);
        if (Wire.endTransmission(false) != 0) { Serial.println("RTC none"); return; }
        uint8_t r[9] = {0}; int n = Wire.requestFrom((int)0x51, 9);
        for (int i = 0; i < n && i < 9; i++) r[i] = Wire.read();
        auto b = [](uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); };
        Serial.printf("RTC n=%d c1=%02X c2=%02X VL=%d 20%02d-%02d-%02d %02d:%02d:%02d\n", n, r[0], r[1], r[2] >> 7,
                      b(r[8]), b(r[7] & 0x1F), b(r[5] & 0x3F), b(r[4] & 0x3F), b(r[3] & 0x7F), b(r[2] & 0x7F));
    } else if (c == "resets") {
        debug_print_resets();
        Serial.println("END");
    } else if (c == "epd") {                    // тайм-аути очікувань драйвера e-paper (lib/LilyGo-EPD47)
        Serial.printf("EPD i2s_timeouts=%u rmt_timeouts=%u task_fails=%u frame_timeouts=%u largest=%u\n",
                      (unsigned)epd_i2s_timeouts, (unsigned)epd_rmt_timeouts, (unsigned)epd_task_fails,
                      (unsigned)epd_frame_timeouts, (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    } else if (c == "heap") {
        Serial.printf("HEAP free=%u min=%u largest=%u psram=%u\n", (unsigned)ESP.getFreeHeap(),
                      (unsigned)ESP.getMinFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                      (unsigned)ESP.getFreePsram());
    } else if (c.startsWith("rm ")) {            // rm <path> — видалити файл на SD
        Serial.printf("RM %s\n", SD.remove(c.substring(3)) ? "OK" : "ERR");
    } else if (c.startsWith("ls ")) {
        File d = SD.open(c.substring(3));
        if (!d) { Serial.println("ERR"); return; }
        for (File e = d.openNextFile(); e; e = d.openNextFile()) Serial.printf("LS %s %u\n", e.name(), (unsigned)e.size());
        Serial.println("END");
    } else if (c.startsWith("lsr ")) {           // lsr <тека> — усі файли рекурсивно (резервна копія картки)
        std::vector<String> stack{c.substring(4)};
        while (!stack.empty()) {
            String dir = stack.back(); stack.pop_back();
            File d = SD.open(dir);
            if (!d) continue;
            for (File e = d.openNextFile(); e; e = d.openNextFile()) {
                String p = String(e.path());
                if (e.isDirectory()) { Serial.printf("LSR D %s\n", p.c_str()); stack.push_back(p); }
                else Serial.printf("LSR F %u %s\n", (unsigned)e.size(), p.c_str());
                wd_beat("console:lsr");
            }
        }
        Serial.println("END");
    } else if (c.startsWith("get ")) {           // get <шлях> — увесь файл: GET <розмір>, байти, CRC
        File f = SD.open(c.substring(4), FILE_READ);
        if (!f) { Serial.println("GET ERR"); return; }
        Serial.printf("GET %u\n", (unsigned)f.size());
        static uint8_t buf[4096]; uint32_t crc = 0;
        while (int n = f.read(buf, sizeof buf)) { crc = esp_rom_crc32_le(crc, buf, n); Serial.write(buf, n); wd_beat("console:get"); }
        f.close();
        Serial.printf("\nCRC %08x\nEND\n", (unsigned)crc);
    } else if (c.startsWith("put ")) {           // put <розмір> <шлях> — далі сирі байти шматками по 4096 з «K» після кожного
        int sp = c.indexOf(' ', 4);
        size_t size = c.substring(4, sp).toInt();
        String path = c.substring(sp + 1);
        for (int i = 1; i < (int)path.length(); i++)          // теки на шляху
            if (path[i] == '/') { String d = path.substring(0, i); if (!SD.exists(d)) SD.mkdir(d); }
        File f = SD.open(path, FILE_WRITE);
        if (!f) { Serial.println("PUT ERR open"); return; }
        Serial.setRxBufferSize(8192);
        Serial.println("PUTGO");
        static uint8_t buf[4096]; uint32_t crc = 0; size_t got = 0; bool ok = true;
        while (got < size) {
            size_t want = min(sizeof buf, size - got), have = 0;
            unsigned long t0 = millis();
            while (have < want && millis() - t0 < 5000) {
                int a = Serial.available();
                if (a > 0) have += Serial.readBytes(buf + have, min((size_t)a, want - have));
                else delay(1);
            }
            if (have < want) { ok = false; break; }
            if (f.write(buf, have) != have) { ok = false; break; }
            crc = esp_rom_crc32_le(crc, buf, have); got += have;
            wd_beat("console:put");
            Serial.print("K\n"); Serial.flush();
        }
        f.close();
        Serial.setRxBufferSize(256);
        if (ok) Serial.printf("PUT OK %08x %u\n", (unsigned)crc, (unsigned)got);
        else { SD.remove(path); Serial.printf("PUT ERR at %u\n", (unsigned)got); }
    } else if (c.startsWith("sdstress ")) {     // sdstress N soft|hard — N повних оновлень екрана, а тим часом
        extern volatile int epd_pwr_soft_start;  // окреме завдання на ядрі 0 безперервно читає файл з картки й звіряє CRC
        static volatile bool stop; static volatile int reads, bad;
        int n = c.substring(9).toInt();
        epd_pwr_soft_start = c.indexOf("hard") < 0;
        stop = false; reads = 0; bad = 0;
        xTaskCreatePinnedToCore([](void*) {
            uint32_t ref = 0; size_t refLen = 0;
            static uint8_t b[512];
            while (!stop) {
                File f = SD.open("/books/.settings.json", FILE_READ);
                bool opened = f;
                uint32_t crc = 0; size_t len = 0;
                if (f) { while (int k = f.read(b, sizeof b)) { crc = esp_rom_crc32_le(crc, b, k); len += k; } f.close(); }
                if (reads == 0) { ref = crc; refLen = len; }
                if (!opened || len != refLen || crc != ref || !len) bad++;
                reads++;
                vTaskDelay(2);
            }
            stop = false;
            vTaskDelete(nullptr);
        }, "sdstress", 4096, nullptr, 1, nullptr, 0);
        for (int i = 0; i < n; i++) {
            display_update();
            wd_beat("sdstress");
            if (bad >= 20) break;
        }
        stop = true;
        while (stop) delay(10);
        epd_pwr_soft_start = 1;
        Serial.printf("SDSTRESS %s: %d оновлень, читань %d, помилок %d\n", c.indexOf("hard") < 0 ? "soft" : "hard", n, reads, bad);
    } else if (c == "battery") {                // облік розряду: напруга, база, оцінка днів
        battery_print_status();
    } else if (c == "batreset") {
        battery_debug_reset();
        battery_track(usb_host_active(), 'a', library_sd_mounted());
        battery_print_status();
    } else if (c.startsWith("bathost ")) {      // bathost 0|1 — ніби комп'ютера на USB немає / є (облік без висмикування кабелю), -1 — як насправді
        battery_debug_host(c.substring(8).toInt());
        battery_track(usb_host_active(), 'a', library_sd_mounted());
        battery_print_status();
    } else if (c.startsWith("batfake ")) {      // batfake N — підставна оцінка днів ×10 (перевірити вигляд), -2 — вимкнути
        battery_debug_fake(c.substring(8).toInt());
        Serial.println("BATFAKE OK");
    } else if (c.startsWith("extmem ")) {       // extmem N — поріг malloc у PSRAM (тест швидкості; 16 — звичайний)
        heap_caps_malloc_extmem_enable(c.substring(7).toInt());
        Serial.printf("EXTMEM %d\n", (int)c.substring(7).toInt());
    } else if (c == "memtest") {                // звідки беруться дрібні malloc: внутрішня пам'ять чи PSRAM
        size_t i0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), p0 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        std::vector<String> v;
        v.reserve(1000);
        size_t i1 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), p1 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        for (int i = 0; i < 1000; i++) v.push_back(String("OEBPS/chapter_long_name_") + i);
        size_t i2 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL), p2 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        void* m = malloc(40);
        Serial.printf("MEMTEST vector: int -%d ps -%d; 1000 String: int -%d ps -%d; malloc(40) %s\n",
                      (int)(i0 - i1), (int)(p0 - p1), (int)(i1 - i2), (int)(p1 - p2),
                      esp_ptr_external_ram(m) ? "PSRAM" : "internal");
        free(m);
        heap_caps_malloc_extmem_enable(16);
        void* m2 = malloc(40);
        void* m3 = heap_caps_malloc(40, MALLOC_CAP_SPIRAM);
        Serial.printf("MEMTEST після extmem_enable(16): malloc(40) %s, caps SPIRAM %s\n",
                      esp_ptr_external_ram(m2) ? "PSRAM" : "internal", esp_ptr_external_ram(m3) ? "PSRAM" : "internal");
        free(m2); free(m3);
    } else if (c == "sdoff") {                  // тест: «картка відпала» + налаштування як на старті без картки
        library_sd_unmount();
        settings_init();
        Serial.println("SDOFF OK");
    } else if (c == "sdremount") {              // тест: збій картки під час читання — відкриті файли стають недійсними
        library_sd_unmount();
        Serial.printf("SDREMOUNT %s\n", library_init(1) ? "OK" : "ERR");
    } else if (c == "sdwipe YES") {             // зробити картку «без файлової системи»: нулі в секторі 0 і в завантажувальному
        library_sd_unmount();                   // секторі розділу (та його копії). Самі дані не чіпаються. Лише для тесту форматування.
        SD.end();
        uint8_t pdrv = sdcard_init(SD_CS, &SPI, 1000000);
        static uint8_t sec[512];
        if (pdrv != 0xFF) disk_initialize(pdrv);           // sdcard_init лише реєструє диск
        if (pdrv == 0xFF || !sd_read_raw(pdrv, sec, 0)) { Serial.println("SDWIPE ERR read"); if (pdrv != 0xFF) sdcard_uninit(pdrv); return; }
        uint32_t lba = 0;
        if (sec[510] == 0x55 && sec[511] == 0xAA && sec[0x1C2] != 0)
            lba = sec[0x1C6] | (sec[0x1C7] << 8) | (sec[0x1C8] << 16) | ((uint32_t)sec[0x1C9] << 24);
        memset(sec, 0, sizeof sec);
        bool ok = sd_write_raw(pdrv, sec, 0);
        if (lba) ok &= sd_write_raw(pdrv, sec, lba) && sd_write_raw(pdrv, sec, lba + 6);
        sdcard_uninit(pdrv);
        Serial.printf("SDWIPE %s mbr0 vbr=%u\n", ok ? "OK" : "ERR", (unsigned)lba);
    } else if (c == "sleepstat") {              // підсумок минулого сну: чи ставився таймер годинника, скільки оновлень
        debug_sleep_stat();
    } else if (c == "art") {                    // art — малюнки Кіри для сну зараз (не чекаючи 6 год)
        Serial.printf("ART %s\n", sync_art_async(8) ? "START" : "BUSY");
    } else if (c == "state") {
        Serial.printf("STATE %d\n", appState);
    } else if (c.length()) {
        Serial.println("ERR ?");
    }
}

void debug_console_poll_passive(int appState) {
    _passive = true;
    debug_console_poll(appState);
    _passive = false;
}

void debug_console_poll(int appState) {
    while (Serial.available()) {
        char ch = (char)Serial.read();
        if (ch == '\n' || ch == '\r') {
            String c = _line; _line = ""; c.trim();
            Serial.setTxTimeoutMs(2000);     // the host is reading: big replies (shot, head) must not be dropped
            cmd(c, appState);
            Serial.flush();
            Serial.setTxTimeoutMs(0);
        }
        else if (_line.length() < 400) _line += ch;
    }
}

bool usb_host_active() {
    static uint32_t lastFrame = 0xFFFF;
    static unsigned long lastChange = 0;
    uint32_t f = USB_SERIAL_JTAG.fram_num.sof_frame_index;
    if (lastFrame == 0xFFFF) {
        // Перший виклик після старту: порівнювати ні з чим (раніше 0xFFFF ≠ будь-якого номера кадру — і після
        // кожного пробудження першу хвилину «комп'ютер підключений», акумулятор «заряджається» без кабелю).
        // Хост шле кадр щомілісекунди: подивитись 5 мс, чи номер іде.
        delay(5);
        uint32_t g = USB_SERIAL_JTAG.fram_num.sof_frame_index;
        lastFrame = g;
        lastChange = g != f ? millis() : 0;
        return g != f;
    }
    if (f != lastFrame) { lastFrame = f; lastChange = millis(); }
    return lastChange && millis() - lastChange < 500;
}
