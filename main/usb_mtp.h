// Режим USB «Как телефон» (MTP): компьютер видит кубик как телефон Android и работает с файлами,
// а сама карта всё время остаётся у кубика — Wi-Fi и компьютер работают одновременно.
#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "tinyusb.h"

// Запустить USB в режиме MTP (вызывается из storage_init, когда память уже смонтирована)
esp_err_t usb_mtp_start(tinyusb_event_cb_t event_cb);
bool usb_mtp_connected(void);          // компьютер открыл кубик (MTP-сессия)
void usb_mtp_on_detach(void);          // кабель отключили: закрыть недописанные файлы
void usb_mtp_poll(void);               // из главного цикла: отправить компьютеру накопленные события
// Файл или папка изменились не через USB (загрузка по Wi-Fi, удаление, переименование):
// сообщить компьютеру, чтобы он обновил список. Полный путь, например "/sdcard/Docs/a.pdf".
void usb_mtp_notify(const char *full_path);
