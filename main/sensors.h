// Датчики на общей шине I2C (SDA 15, SCL 14): свет BH1750 и BME280/BMP280 (температура, давление, влажность).
#pragma once
#include <stdbool.h>

void  sensors_init(void);        // после bsp_i2c_init(): найти датчики, записать в лог
void  sensors_poll(void);        // раз в ~2 с из главного цикла
bool  sensors_lux_ok(void);      // BH1750 найден и отвечает
float sensors_lux(void);
bool  sensors_env_ok(void);      // BME280/BMP280 найден и отвечает
bool  sensors_has_hum(void);     // BME280 (у BMP280 влажности нет)
float sensors_temp(void);        // °C, уже с поправкой
float sensors_hum(void);         // %, пересчитана под поправку температуры
float sensors_press(void);       // гПа
int   sensors_press_trend(void);  // давление за ~3 ч: 1 растёт, -1 падает, 0 стоит, 2 — ещё мало данных
float sensors_temp_raw(void);   // без поправки — для подбора поправки
int   sensors_toff_get(void);    // поправка температуры, десятые °C (−100…+50)
bool  sensors_toff_set(int tenths);
bool  sensors_auto_get(void);    // автопоправка нагрева (от платы и зарядки), по умолчанию вкл.
void  sensors_auto_set(bool on);
int   sensors_poff_get(void);    // поправка давления, десятые гПа (−100…+100), по умолчанию +40
bool  sensors_poff_set(int tenths);
