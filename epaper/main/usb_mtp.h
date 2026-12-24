// Запуск USB в режимах «Флешка» (MSC) и «Телефон» (MTP).
// В режиме MTP компьютер видит кубик как телефон Android, а карта всё время остаётся у кубика:
// Wi-Fi и компьютер работают с файлами одновременно. MTP — готовый из esp_tinyusb (поверх смонтированной FAT).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "tinyusb.h"

// Флешка: только интерфейс MSC (MTP в прошивке тоже есть, поэтому описание задаём сами)
esp_err_t usb_flash_start(tinyusb_event_cb_t event_cb);
// Телефон: только интерфейс MTP; root — уже смонтированная папка с файлами ("/sdcard" или "/data")
esp_err_t usb_mtp_start(tinyusb_event_cb_t event_cb, const char *root, bool sd);
bool usb_mtp_connected(void);          // компьютер открыл кубик по MTP
// Сообщить компьютеру (по MTP), что файл или папка изменились через Wi-Fi. path — полный путь.
// Ничего не делают, если кубик не в режиме «Телефон» или компьютер не открыл сеанс.
void usb_mtp_file_added(const char *path);
void usb_mtp_file_removed(const char *path);
void usb_mtp_file_changed(const char *path);   // перезаписан (удалён и добавлен заново)
// Раз в 0,5 с из главного цикла: следит за сном USB (тихое пробуждение, переподключение).
void usb_mtp_poll(void);
// Галочка «файлы с Wi-Fi сразу на компьютере»: переподключаться, если USB спит (NVS usb/wsync).
bool usb_wsync_get(void);
// Галочка «переподключаться самому», если кубик проспал пробуждение USB (NVS usb/arec, по умолчанию выкл.)
bool usb_arec_get(void);
void usb_arec_set(bool on);
// Сколько мс назад компьютер прислал последнюю команду
uint32_t usb_mtp_idle_ms(void);
// Кубик в режиме «Телефон» (MTP)
bool usb_mtp_active(void);
// Кнопка «Reconnect to computer»: отключиться от компьютера на полсекунды и подключиться заново
// (как переткнуть кабель). Сделает главный цикл в течение 0,5 с.
void usb_mtp_reconnect(void);
void usb_wsync_set(bool on);
