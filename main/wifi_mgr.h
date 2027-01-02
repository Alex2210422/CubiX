// Wi-Fi: подключение к сети корабля, своя точка доступа для настройки.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

void wifi_mgr_start(void);
void wifi_mgr_power_poll(void);
bool wifi_mgr_soft_restart(void);  // Wi-Fi заново, без перезагрузки кубика (ночная чистка памяти на USB)
   // экономия энергии Wi-Fi по питанию (раз в 5 с)
// Сохранить сеть и подключиться к ней
esp_err_t wifi_mgr_set_network(const char *ssid, const char *pass);
// Забыть сеть и включить точку доступа
void wifi_mgr_forget(void);
// Включить точку доступа для настройки (сеть не забывается)
void wifi_mgr_start_setup_ap(void);
// Поиск сетей. Пишет JSON-массив в buf. Возвращает длину или -1.
int wifi_mgr_scan_json(char *buf, size_t size);
// Постоянный адрес: on=false — снова автоматически (DHCP). Применяется после перезапуска.
esp_err_t wifi_mgr_set_static_ip(bool on, const char *ip, const char *mask, const char *gw);
void wifi_mgr_static_ip(bool *on, char *ip, char *mask, char *gw, size_t n);
// Маска и шлюз текущего подключения (пусто, если не подключён)
void wifi_mgr_current_net(char *mask, char *gw, size_t n);
