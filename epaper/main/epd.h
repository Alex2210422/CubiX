// Экран e-Paper 1.54" 200x200 (SSD1681), чёрно-белый
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define EPD_BUF_LEN (200 * 200 / 8)      // 1 бит на точку, 1 = белый, старший бит слева

void epd_init(void);
// full — полное обновление с миганием (~2 с), иначе меняются только отличающиеся точки (~0,5 с).
// После показа экран засыпает, картинка остаётся.
void epd_show(const uint8_t *img, bool full);
