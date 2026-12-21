#pragma once

#include <Arduino.h>
#include "opds_client.h"
#include <vector>

struct OpdsStoreState {
    std::vector<OpdsEntry> entries;
    std::vector<String>    navStack;      // Breadcrumb for back nav
    String                 currentUrl;
    int                    scrollOffset;
    int                    serverIndex;
    String                 statusMsg;
    bool                   downloading;
    int                    downloadPct;
    String                 openPath;      // відкрити цю книжку (щойно завантажена чи вже є на картці) — main
};

void opds_store_init();
void opds_store_draw();
void opds_store_handle_touch(int x, int y);
// Кнопки IO21/BOOT: сторінка списку вперед (delta>0; за останньою — наступна сторінка сервера) чи назад
bool opds_store_turn(int delta);
OpdsStoreState& opds_store_state();
bool opds_store_needs_library_refresh();
void opds_store_clear_refresh_flag();
