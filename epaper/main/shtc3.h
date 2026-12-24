// Датчик температуры и влажности SHTC3 на плате
#pragma once
#include <stdbool.h>

void shtc3_init(void);
void shtc3_poll(void);                       // замер, ~15 мс (раз в минуту)
bool shtc3_get(float *temp, float *hum);     // false — датчик не отвечает
int  shtc3_trim_get(void);                   // поправка температуры, десятые °C
bool shtc3_trim_set(int tenths);
