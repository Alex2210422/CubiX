// Надёжность кубика: журнал сбоев на карте, контроль памяти, ночная перезагрузка.
#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void health_init(void);                       // после storage_init(): записать в журнал причину прошлого перезапуска
void health_log(const char *fmt, ...);        // строка в журнал .cube/log.txt (если он включён) или в живой лог

// Журнал на карте. По умолчанию выключен: служебной папки .cube на карте нет.
bool health_journal_get(void);
void health_journal_set(bool on);             // выключение удаляет журнал и папку
void health_poll(bool screen_awake);          // из главного цикла, раз в 0.5 с
const char *health_last_reset(void);          // причина последнего перезапуска (для страницы)
bool health_planned_start(void);              // кубик сам перезапустился по плану (ночью, мало памяти) — до health_init()

// Ночная перезагрузка: включена ли и во сколько (минуты от полуночи, местное время)
void health_night_get(bool *on, int *minute);
void health_night_set(bool on, int minute);

#ifdef __cplusplus
}
#endif
