// Bluetooth LE с iPhone: музыка (Apple Media Service) и уведомления (Apple Notification Center Service).
// Кубик — периферийное устройство: iPhone подключается к нему из «Настройки → Bluetooth».
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "audio.h"

#define BLE_NTF_KEEP 10          // сколько последних уведомлений помнить (для шторки)

typedef struct {
    char app[48];                // идентификатор приложения (com.apple.MobileSMS …)
    char title[64];              // от кого
    char msg[160];               // текст
    uint32_t ms;                 // когда пришло (app_millis)
    uint32_t uid;                // номер уведомления на iPhone
    bool call;                   // входящий звонок, который можно принять или сбросить с кубика
} ble_ntf_t;

typedef struct {
    bool connected;              // подключён и зашифрован
    bool ams;                    // iPhone отдал сервис музыки
    char player[32];             // «Music», «Spotify» …
    char title[96];
    char artist[64];
    int state;                   // 0 пауза, 1 играет
    float rate;
    float elapsed;               // секунд на момент stamp_ms
    uint32_t stamp_ms;
    float duration;
    float volume;                // 0..1, -1 — неизвестно
    uint32_t volume_ms;          // когда менялась громкость (показать полоску)
} ble_music_t;

void ble_init(void);             // настройки (рано, до экрана)
void ble_start(void);            // сам Bluetooth, если включён (после экрана и Wi-Fi)
bool ble_enabled(void);
bool ble_auto_off(void);         // Bluetooth выключил сам кубик (после сбоев), а не человек
void ble_boot_guard_clear(void); // перед намеренным перезапуском: защита Bluetooth не примет его за сбой
void ble_set_enabled(bool on);   // сохраняет; включение/выключение — после перезагрузки
void ble_forget(void);           // забыть iPhone (удалить ключи)
const char *ble_name(void);      // имя для списка Bluetooth на iPhone

void ble_music_get(ble_music_t *out);
bool ble_music_cmd(int cmd);     // 0 play, 1 pause, 2 play/pause, 3 next, 4 prev, 5 vol+, 6 vol-
// Громкость iPhone: точно выставить нельзя, только шагами (16 шагов). +n — громче на n шагов, −n — тише.
// Шаги отправляются по одному, каждый после ответа iPhone на предыдущий.
void ble_music_vol_steps(int n);

// Входящий звонок: ответить (true) или сбросить (false). Разговор — на iPhone (у кубика только BLE).
bool ble_call_action(uint32_t uid, bool accept);
bool ble_call_active(uint32_t uid);             // звонок ещё идёт (iPhone не убрал уведомление о нём)

// Заряд iPhone (Battery Service), 0..100; -1 — неизвестно / не подключён
int  ble_phone_battery(void);

// Новое уведомление для показа на экране: true и копия, если есть непоказанное
bool ble_ntf_pop(ble_ntf_t *out);
int  ble_ntf_recent(ble_ntf_t *out, int max);    // последние, новые первыми
void ble_ntf_clear(void);                       // очистить список (кнопка Clear)
void ble_ntf_remove(int idx);                   // убрать одно (idx как в ble_ntf_recent)

// Настройки уведомлений/плеера (NVS "ble")
typedef struct {
    uint8_t nmode;               // 0 — только значок, 1 — значок + текст
    bool nsnd;                   // звук «пим»
    uint8_t pstyle;              // 0 — «Кольцо», 1 — «Карточка», 2 — «Часы»
    uint8_t nsound;              // звук уведомления: 0 Ping, 1 Drop, 2 Chime, 3 Pop, 4 Bell
    bool pauto;                  // плеер сам открывается, когда на iPhone пошла музыка
    char nsf[AUDIO_NAME_MAX];    // звук уведомления из прошивки (Io, Rhea, Tethys); пусто — Bell
} ble_cfg_t;
void ble_cfg_get(ble_cfg_t *c);
void ble_cfg_set(const ble_cfg_t *c);

// Приложения, от которых приходили уведомления, и какие из них заглушены
int  ble_apps_get(char ids[][48], bool *muted, int max);
void ble_app_mute(const char *id, bool mute);
