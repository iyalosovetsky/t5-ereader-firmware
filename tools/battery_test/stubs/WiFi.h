#pragma once
#define WIFI_OFF 0
struct WiFiStub { int getMode() { return g_wifi; } };
extern WiFiStub WiFi;
