// Общее состояние устройства: его читают экран и веб-сервер.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

typedef enum {
    NET_STARTING = 0,   // Wi-Fi запускается
    NET_CONNECTING,     // подключаемся к сохранённой сети
    NET_CONNECTED,      // подключены к сети, есть IP
    NET_SETUP_AP,       // своя точка доступа для настройки
} net_mode_t;

typedef struct {
    // сеть
    net_mode_t mode;
    char ssid[33];          // к какой сети подключены / пытаемся
    char ip[16];            // IP в сети корабля
    char ap_ssid[33];       // имя своей точки доступа
    char ap_pass[65];       // пароль своей точки доступа
    int  rssi;
    // питание
    bool pmu_ok;
    bool batt_present;
    bool charging;
    bool usb_power;
    int  batt_percent;      // -1 если неизвестно
    int  batt_mv;
    // хранилище
    bool storage_ok;
    bool storage_sd;        // true = карта microSD, false = встроенная флеш-память
    bool storage_sd_bad;    // карта вставлена, но не читается (например exFAT) — можно отформатировать
    uint64_t storage_total;
    uint64_t storage_free;
    // последний полученный файл (для экрана)
    char last_file[96];
    uint32_t last_file_ms;  // время получения (мс с момента включения), 0 = не было
    uint32_t files_received;
    // обновление прошивки
    bool ota_running;
    int  ota_percent;
} app_state_t;

#ifdef __cplusplus
extern "C" {
#endif

void app_state_init(void);
// Блокировка на время чтения/записи полей
app_state_t *app_state_lock(void);
void app_state_unlock(void);
// Копия состояния (без долгой блокировки)
void app_state_get(app_state_t *out);
uint32_t app_millis(void);

#ifdef __cplusplus
}
#endif
