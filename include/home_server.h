#pragma once
// Домашній сервер (calibre-reader на zen4, t5.py): OPDS-каталог, позиція, оновлення прошивки.
// Пускає лише t5.lan (статична оренда на MikroTik). Без авторизації — лише домашня мережа.
#ifndef HOME_SERVER
#define HOME_SERVER "http://zen4.lan:8800"
#endif
#define HOME_OPDS_URL HOME_SERVER "/t5/opds"
