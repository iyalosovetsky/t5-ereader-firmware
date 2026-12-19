#pragma once

// Свої стартові картинки: /splash на картці (PNG чи JPG 540×960, як у /sleep); порожньо — беремо з /sleep
#define SPLASH_IMAGES_DIR "/splash"

bool sleep_image_show_next();
// Стартовий екран: наступна картинка з /splash (або /sleep) — лише в кадр, без оновлення панелі.
// false — картинок немає (тоді main малює запасний екран).
bool splash_image_render();
