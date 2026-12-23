// Экран e-Paper 1.54" 200x200 (SSD1681), чёрно-белый
#pragma once
#include <stdint.h>
#include <stddef.h>

#define EPD_BUF_LEN (200 * 200 / 8)      // 1 бит на точку, 1 = белый, старший бит слева

void epd_init(void);
void epd_show(const uint8_t *img);       // полное обновление (~2 с), потом экран засыпает
