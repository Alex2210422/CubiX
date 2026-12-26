#pragma once
#include "esp_err.h"
esp_err_t web_server_start(void);
#include <stdint.h>
uint32_t web_last_ms(void);                             // когда в последний раз открывали или обновляли страницу
void web_recent_add(const char *rel, uint32_t size);   // файл с компьютера (MTP) — в «Just received»
