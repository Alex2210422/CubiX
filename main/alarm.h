// Будильники: до 3 штук, время + дни недели, сигнал на выбор. Хранятся в памяти (NVS "alarm").
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "audio.h"

#define ALARM_COUNT 3
#define ALARM_SNOOZE_MIN 5
#define ALARM_RING_MAX_S 120
#define ALARM_LABEL_MAX 64     // подпись будильника (UTF-8, ~30 русских букв)

typedef struct {
    bool on;
    uint8_t h, m;
    uint8_t days;      // бит 0 = понедельник … бит 6 = воскресенье; 0 = один раз
    uint8_t snd;       // встроенный сигнал (теперь только AUDIO_CLASSIC); звук из прошивки — alarm_set_file
} alarm_t;

void alarm_init(void);
void alarm_get(alarm_t out[ALARM_COUNT], bool *master);
bool alarm_set(const alarm_t in[ALARM_COUNT], bool master);
bool alarm_master(void);
// Звук будильника i из прошивки (Timer, Argon; пусто — Classic)
void alarm_get_files(char out[ALARM_COUNT][AUDIO_NAME_MAX]);
bool alarm_set_file(int i, const char *name);
void alarm_set_master(bool on);
// Подписи будильников («Вахта», «Таблетки»…): показываются под временем, когда будильник звонит
void alarm_get_labels(char out[ALARM_COUNT][ALARM_LABEL_MAX]);
bool alarm_set_label(int i, const char *label);
bool alarm_ring_label(char *buf, int len);     // подпись звонящего будильника (false — нет)
// Ближайший включённый будильник: true и время "HH:MM" в buf
bool alarm_next(char *buf, int len);

// Раз в полсекунды из главного цикла: проверить время, позвонить, выключить через 2 минуты
void alarm_poll(const struct tm *tm, bool time_ok);
bool alarm_ringing(void);
bool alarm_snoozed(void);
void alarm_dismiss(void);
void alarm_snooze(void);
