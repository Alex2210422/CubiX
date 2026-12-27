// Настройки экрана и уведомлений (NVS "paper")
#pragma once
#include <stdbool.h>
#include "audio.h"

typedef struct {
    bool inv;                      // светлое на чёрном
    int  rot;                      // поворот картинки по часовой: 0..3 — по 90°
    int  face;                     // вид часов, face_t (views.h)
    bool tmp;                      // температура и влажность на любом виде часов
    bool led;                      // мигать зелёным: получен файл или нет Wi-Fi
    bool snd;                      // звук, когда получен файл
    char nsf[AUDIO_NAME_MAX];      // какой: "" — Bell
    int  vol;                      // 10..100 %
    bool quiet;                    // тихие часы: без звука и светодиода
    int  qf, qt;                   // с и до, минуты от полуночи
} cfg_t;

void cfg_init(void);
void cfg_get(cfg_t *out);
bool cfg_set(const cfg_t *c);      // false — неверные значения
