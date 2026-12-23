// Заглушки Arduino для перевірки src/battery.cpp на комп'ютері (tools/battery_test/run.py)
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
extern uint32_t g_now; extern int g_mv, g_wifi, g_reset;
#define RTC_DATA_ATTR
#define INPUT 0
#define ADC_11db 3
inline void analogReadResolution(int) {} inline void analogSetAttenuation(int) {} inline void pinMode(int, int) {}
inline uint32_t analogReadMilliVolts(int) { return g_mv / 2; }
inline int analogRead(int) { return 0; }
struct String {
    std::string s;
    String() {} String(const char* c) : s(c) {} String(int v) : s(std::to_string(v)) {}
    String(float v, int dec) { char b[32]; snprintf(b, sizeof b, "%.*f", dec, v); s = b; }
    String operator+(const String& o) const { String r; r.s = s + o.s; return r; }
    String operator+(const char* c) const { String r; r.s = s + c; return r; }
    String operator+(int v) const { String r; r.s = s + std::to_string(v); return r; }
    const char* c_str() const { return s.c_str(); }
};
struct SerialStub { template <class... A> void printf(const char* f, A... a) { fputs("LOG ", stdout); ::printf(f, a...); } };
extern SerialStub Serial;
