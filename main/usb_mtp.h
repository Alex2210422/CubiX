// Запуск USB в режимах «Флешка» (MSC) и «Телефон» (MTP).
// В режиме MTP компьютер видит кубик как телефон Android, а карта всё время остаётся у кубика:
// Wi-Fi и компьютер работают с файлами одновременно. MTP — готовый из esp_tinyusb (поверх смонтированной FAT).
#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "tinyusb.h"

// Флешка: только интерфейс MSC (MTP в прошивке тоже есть, поэтому описание задаём сами)
esp_err_t usb_flash_start(tinyusb_event_cb_t event_cb);
// Телефон: только интерфейс MTP; root — уже смонтированная папка с файлами ("/sdcard" или "/data")
esp_err_t usb_mtp_start(tinyusb_event_cb_t event_cb, const char *root, bool sd);
bool usb_mtp_connected(void);
void usb_mtp_debug_state(const char *where);   // отладка: состояние точек MTP в журнал
          // компьютер открыл кубик по MTP
