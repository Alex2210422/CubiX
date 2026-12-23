// Waveshare ESP32-S3-ePaper-1.54 (V1 и V2 — одинаковые выводы)
#pragma once
#include "driver/gpio.h"

#define EPD_W          200
#define EPD_H          200
#define PIN_EPD_BUSY   GPIO_NUM_8
#define PIN_EPD_RST    GPIO_NUM_9
#define PIN_EPD_DC     GPIO_NUM_10
#define PIN_EPD_CS     GPIO_NUM_11
#define PIN_EPD_SCK    GPIO_NUM_12
#define PIN_EPD_MOSI   GPIO_NUM_13
#define PIN_EPD_PWR    GPIO_NUM_6     // 0 = питание экрана включено
#define PIN_VBAT_HOLD  GPIO_NUM_17    // 1 = плата держит питание от аккумулятора
#define PIN_BOOT       GPIO_NUM_0     // кнопка, 0 = нажата
