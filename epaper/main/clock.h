// Часы: время с телефона или из интернета, хранится в микросхеме часов PCF85063
// (на плате есть), поэтому не сбрасывается после перезагрузки.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

void clock_init(void);                    // после board_init(): часовой пояс из памяти + время из PCF85063
bool clock_local(struct tm *out);         // местное время; false — время ещё не задано
int  clock_tz_min(void);                  // смещение от UTC в минутах
void clock_set(int64_t epoch_s, bool set_time, int tz_min, bool set_tz);
void clock_auto_set(void);                 // страница сама поставила время телефона: кубик может его поправить
void clock_from_cube(int64_t epoch_s, int tz_min);   // время и пояс кубика (раз в 10 с, пока он на связи)
void clock_sntp_synced(void);             // вызывается после синхронизации по интернету
