#pragma once
enum esp_reset_reason_t { ESP_RST_POWERON = 1, ESP_RST_SW = 3, ESP_RST_DEEPSLEEP = 8, ESP_RST_BROWNOUT = 9 };
inline esp_reset_reason_t esp_reset_reason() { return (esp_reset_reason_t)g_reset; }
