#pragma once
#include <stdbool.h>
#include "lvgl.h"

// Запуск экрана и тача. Буферы LVGL — во внутренней DMA-памяти (небольшие),
// чтобы драйвер SPI не выделял огромные промежуточные буферы при каждой отрисовке.
lv_display_t *display_start(void);
void display_brightness_set(int pct);   // 0..100
// Поворот картинки и тача: 0, 90, 180, 270 градусов по часовой. Звать под блокировкой LVGL.
void display_set_rotation(int deg);
int  display_rotation(void);
