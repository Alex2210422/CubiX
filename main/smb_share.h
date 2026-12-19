// Сетевой диск для iPhone «Файлы» и компьютеров (SMB, гость, без пароля). Пробная функция.
#pragma once
#include <stdbool.h>
#include "esp_err.h"

void smb_share_init(void);          // после Wi-Fi и веб-сервера: включить, если включено в настройках
bool smb_share_enabled(void);       // включено в настройках
bool smb_share_wanted(void);        // то же, прямо из NVS (можно звать до smb_share_init)
bool smb_share_running(void);       // сервер работает
const char *smb_share_error(void);  // почему не запустился ("" — всё хорошо)
esp_err_t smb_share_set(bool on);   // сохранить (действует после перезапуска)
