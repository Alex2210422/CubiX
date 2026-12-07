// Хранилище файлов: карта microSD, если вставлена, иначе встроенная флеш-память кубика (~9.8 МБ).
// Режим «USB-флешка»: при подключении к компьютеру память отдаётся ему (как обычная флешка).
// Пока память у компьютера, кубик и веб-страница к файлам не обращаются — так файлы не портятся.
#pragma once
#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    USB_OFF = 0,        // настройка «только зарядка»
    USB_WAIT,           // режим флешки, компьютер не подключён
    USB_PC,             // память сейчас у компьютера
    USB_CUBE,           // компьютер подключён, но память забрал кубик (кнопка «Обновить»)
} usb_state_t;

esp_err_t storage_init(void);
// Корневая папка для файлов ("/sdcard" или "/data"); NULL, если память сейчас у компьютера
const char *storage_root(void);
// Обновить свободное/всего место в app_state
void storage_update_usage(void);

// Доступ к файлам для веб-сервера: acquire() == false — память у компьютера
bool storage_acquire(void);
void storage_release(void);
int storage_busy(void);                      // сколько запросов сейчас работают с файлами

bool storage_usb_flash_mode(void);           // настройка: true = флешка, false = только зарядка
esp_err_t storage_set_usb_flash_mode(bool on); // сохраняет; действует после перезагрузки
usb_state_t storage_usb_state(void);
// «Обновить»: забрать память у компьютера (кубик перечитает файлы) или вернуть её компьютеру
usb_state_t storage_usb_toggle(void);
void storage_poll(void);
// Отформатировать карту microSD в FAT32 при следующем запуске (все файлы на карте удаляются)
esp_err_t storage_request_sd_format(void);                     // из главного цикла, раз в 0.5 с
