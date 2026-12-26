// Waveshare ESP32-S3-ePaper-1.54 (V1 и V2 — одинаковые выводы)
#pragma once
#include "driver/gpio.h"
#include "driver/i2c_master.h"

#define EPD_W          200
#define EPD_H          200
#define PIN_EPD_BUSY   GPIO_NUM_8
#define PIN_EPD_RST    GPIO_NUM_9
#define PIN_EPD_DC     GPIO_NUM_10
#define PIN_EPD_CS     GPIO_NUM_11
#define PIN_EPD_SCK    GPIO_NUM_12
#define PIN_EPD_MOSI   GPIO_NUM_13
#define PIN_EPD_PWR    GPIO_NUM_6     // 0 = питание экрана включено
#define PIN_AUDIO_PWR  GPIO_NUM_42    // 0 = питание кодека включено
#define PIN_VBAT_HOLD  GPIO_NUM_17    // 1 = плата держит питание от аккумулятора
#define PIN_BOOT       GPIO_NUM_0     // кнопка, 0 = нажата
#define PIN_PWR        GPIO_NUM_18    // кнопка, 0 = нажата
#define PIN_LED        GPIO_NUM_3     // зелёный светодиод, 0 = горит (красный — от микросхемы зарядки)
#define BAT_ADC_CH     ADC_CHANNEL_3   // GPIO4: половина напряжения аккумулятора
#define PIN_I2C_SDA    GPIO_NUM_47    // часы PCF85063, датчик SHTC3, кодек ES8311
#define PIN_I2C_SCL    GPIO_NUM_48
#define PIN_SD_CLK     GPIO_NUM_39
#define PIN_SD_CMD     GPIO_NUM_41
#define PIN_SD_D0      GPIO_NUM_40
#define PIN_I2S_MCLK   GPIO_NUM_14
#define PIN_I2S_BCLK   GPIO_NUM_15
#define PIN_I2S_WS     GPIO_NUM_38
#define PIN_I2S_DOUT   GPIO_NUM_45
#define PIN_PA         GPIO_NUM_46    // усилитель динамика

void board_init(void);                          // питание, кнопки, светодиод, шина I2C
i2c_master_bus_handle_t board_i2c(void);        // NULL — шина не запустилась
