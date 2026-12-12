// Контроллер питания AXP2101: батарея, зарядка, USB.
#pragma once
#include "esp_err.h"
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif

// Запуск: настройка зарядки и измерений. Требует уже запущенную шину I2C (bsp_i2c_init).
esp_err_t pmu_init(void);
// Прочитать показания и записать в app_state (вызывать раз в несколько секунд)
void pmu_poll(void);
// Предел заряда батареи: 80, 90 или 100 % (4,0 / 4,1 / 4,2 В), хранится в NVS
float pmu_die_temp(void);  // температура микросхемы питания (нагрев от зарядки), °C
int  pmu_charge_limit(void);
bool pmu_set_charge_limit(int pct);
void pmu_power_off(void);   // выключить кубик (включить снова — держать PWR)

#ifdef __cplusplus
}
#endif
