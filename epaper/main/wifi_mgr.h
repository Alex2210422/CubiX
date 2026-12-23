// Wi-Fi: подключение к сети корабля, своя точка доступа для настройки.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

void wifi_mgr_start(void);
// Сохранить сеть и подключиться к ней
esp_err_t wifi_mgr_set_network(const char *ssid, const char *pass);
// Забыть сеть и включить точку доступа
void wifi_mgr_forget(void);
// Включить точку доступа для настройки (сеть не забывается)
void wifi_mgr_start_setup_ap(void);
// Поиск сетей. Пишет JSON-массив в buf. Возвращает длину или -1.
int wifi_mgr_scan_json(char *buf, size_t size);
