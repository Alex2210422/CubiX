// Будильники: до 3 штук, время + дни недели, сигнал на выбор. Хранятся в памяти (NVS "alarm").
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "audio.h"

#define ALARM_COUNT 3
#define ALARM_SNOOZE_MIN 5
#define ALARM_RING_MAX_S 120

typedef struct {
    bool on;
    uint8_t h, m;
    uint8_t days;      // бит 0 = понедельник … бит 6 = воскресенье; 0 = один раз
    uint8_t snd;       // встроенный сигнал (теперь только AUDIO_CLASSIC); свой звук — alarm_set_file
} alarm_t;

void alarm_init(void);
void alarm_get(alarm_t out[ALARM_COUNT], bool *master);
bool alarm_set(const alarm_t in[ALARM_COUNT], bool master);
bool alarm_master(void);
// Свой звук будильника i (имя файла в папке Sounds без .wav; пусто — встроенный Classic)
void alarm_get_files(char out[ALARM_COUNT][AUDIO_NAME_MAX]);
bool alarm_set_file(int i, const char *name);
void alarm_set_master(bool on);
// Ближайший включённый будильник: true и время "HH:MM" в buf
bool alarm_next(char *buf, int len);

// Раз в полсекунды из главного цикла: проверить время, позвонить, выключить через 2 минуты
void alarm_poll(const struct tm *tm, bool time_ok);
bool alarm_ringing(void);
bool alarm_snoozed(void);
void alarm_dismiss(void);
void alarm_snooze(void);
