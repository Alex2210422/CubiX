// Хранилище файлов: карта microSD, если вставлена, иначе встроенная флеш-память (384 КБ).
// Режим «USB-флешка»: при подключении к компьютеру память отдаётся ему (как обычная флешка).
// Пока память у компьютера, кубик и веб-страница к файлам не обращаются — так файлы не портятся.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    USB_OFF = 0,        // настройка «только зарядка»
    USB_WAIT,           // режим флешки, компьютер не подключён
    USB_PC,             // память сейчас у компьютера
    USB_CUBE,           // компьютер подключён, но память забрал кубик (кнопка «Обновить»)
    USB_MTP,            // режим «как телефон»: компьютер открыл кубик, файлы доступны и тут, и там
} usb_state_t;

typedef enum {
    USB_MODE_CHARGE = 0,  // только зарядка
    USB_MODE_FLASH = 1,   // флешка
    USB_MODE_MTP = 2,     // как телефон (MTP)
} usb_mode_t;

esp_err_t storage_init(void);
// Корневая папка для файлов ("/sdcard" или "/data"); NULL, если память сейчас у компьютера
const char *storage_root(void);
// Где держать служебное: внутренняя память, если файлы на карте; без карты — та же папка, что и у файлов
const char *storage_private(void);
uint32_t storage_volume_id(void);             // серийный номер тома с файлами (после форматирования другой)
// Обновить свободное/всего место в app_state
void storage_update_usage(void);
// Счётчик изменений файлов (веб и MTP): страница перечитывает список, когда он меняется
void storage_fs_changed(void);
uint32_t storage_fs_rev(void);

// Доступ к файлам для веб-сервера: acquire() == false — память у компьютера
bool storage_acquire(void);
void storage_release(void);
int storage_busy(void);                      // сколько запросов сейчас работают с файлами

usb_mode_t storage_usb_mode(void);            // настройка режима USB
esp_err_t storage_set_usb_mode(usb_mode_t m);  // сохраняет; действует после перезагрузки
usb_state_t storage_usb_state(void);
// «Обновить»: забрать память у компьютера (кубик перечитает файлы) или вернуть её компьютеру
usb_state_t storage_usb_toggle(void);
void storage_poll(void);
// Отформатировать карту microSD в FAT32 при следующем запуске (все файлы на карте удаляются)
esp_err_t storage_request_sd_format(void);                     // из главного цикла, раз в 0.5 с
