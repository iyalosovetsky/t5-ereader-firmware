#pragma once
#include <map>
#include <string>
extern std::map<std::string, long long> g_nvs;
struct Preferences {
    bool begin(const char*, bool) { return true; } void end() {}
    uint32_t getUInt(const char* k, uint32_t d) { return g_nvs.count(k) ? (uint32_t)g_nvs[k] : d; }
    int getInt(const char* k, int d) { return g_nvs.count(k) ? (int)g_nvs[k] : d; }
    uint8_t getUChar(const char* k, uint8_t d) { return g_nvs.count(k) ? (uint8_t)g_nvs[k] : d; }
    bool getBool(const char* k, bool d) { return g_nvs.count(k) ? g_nvs[k] != 0 : d; }
    void putUInt(const char* k, uint32_t v) { g_nvs[k] = v; } void putInt(const char* k, int v) { g_nvs[k] = v; }
    void putUChar(const char* k, uint8_t v) { g_nvs[k] = v; } void putBool(const char* k, bool v) { g_nvs[k] = v; }
};
