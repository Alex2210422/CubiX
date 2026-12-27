#pragma once
#include "esp_err.h"
esp_err_t web_server_start(void);
#include <stdint.h>
void web_recent_add(const char *rel, uint32_t size);   // файл с компьютера (MTP) — в «Just received»
