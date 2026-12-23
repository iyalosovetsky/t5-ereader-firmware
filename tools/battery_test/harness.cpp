// Одне «життя» прошивки між пробудженнями: стан NVS і RTC-пам'яті — з файлу, події — з аргументів.
// harness <файл стану> <reset: D сон | P увімкнення/RST> <події: epoch,mV,usb,подія,wifi[,clock0]> …
#include "Arduino.h"
#include <map>
uint32_t g_now; int g_mv, g_wifi, g_reset;
std::map<std::string, long long> g_nvs;
SerialStub Serial;
#include "SD.h"
#include "WiFi.h"
SDStub SD; WiFiStub WiFi;
#define time(x) ((time_t)g_now)
#include "../../src/battery.cpp"
int main(int argc, char** argv) {
    if (FILE* f = fopen(argv[1], "r")) {
        char k[64]; long long v;
        while (fscanf(f, "%63s %lld", k, &v) == 2) {
            std::string s = k;
            if (s == "rtc.prevMv0") _prevMv[0] = v; else if (s == "rtc.prevMv1") _prevMv[1] = v;
            else if (s == "rtc.prevT0") _prevT[0] = v; else if (s == "rtc.prevT1") _prevT[1] = v;
            else if (s == "rtc.prevWifi0") _prevWifi[0] = v; else if (s == "rtc.prevWifi1") _prevWifi[1] = v;
            else if (s == "rtc.refCls") _refCls = v; else if (s == "rtc.refWifi") _refWifi = v; else if (s == "rtc.byHost") _byHost = v;
            else g_nvs[s] = v;
        }
        fclose(f);
    }
    g_reset = argv[2][0] == 'P' ? ESP_RST_POWERON : ESP_RST_DEEPSLEEP;
    if (g_reset == ESP_RST_POWERON) {                // RTC-пам'ять після увімкнення/RST — початкова
        _prevMv[0] = _prevMv[1] = -1; _prevT[0] = _prevT[1] = 0; _prevWifi[0] = _prevWifi[1] = false; _refCls = -1; _refWifi = false; _byHost = false;
    }
    for (int i = 3; i < argc; i++) {
        unsigned ep; int mv, usb, wifi, clk0 = 0; char ev;
        sscanf(argv[i], "%u,%d,%d,%c,%d,%d", &ep, &mv, &usb, &ev, &wifi, &clk0);
        g_mv = mv; g_wifi = wifi;
        if (ev == 'b' || ev == 'k') { g_now = clk0 ? 0 : ep; battery_init(); if (ev == 'b') battery_boot_sample(); }
        g_now = clk0 ? 0 : ep;
        battery_track(usb, ev, true);
        g_now = ep;
        printf("EV %u %c %d %d %d %.1f %d %d %s\n", ep, ev, mv, _mode, battery_days_left_x10(), _p0 / 10.0, _rate, blendRate(g_now), battery_status_line().c_str());
    }
    FILE* f = fopen(argv[1], "w");
    for (auto& kv : g_nvs) fprintf(f, "%s %lld\n", kv.first.c_str(), kv.second);
    fprintf(f, "rtc.prevMv0 %d\nrtc.prevMv1 %d\nrtc.prevT0 %u\nrtc.prevT1 %u\nrtc.prevWifi0 %d\nrtc.prevWifi1 %d\nrtc.refCls %d\nrtc.refWifi %d\nrtc.byHost %d\n",
            _prevMv[0], _prevMv[1], _prevT[0], _prevT[1], _prevWifi[0], _prevWifi[1], _refCls, _refWifi, _byHost);
    fclose(f);
}
