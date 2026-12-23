// Состояние сети и обновления: пишут Wi-Fi и веб-сервер, читает экран.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { NET_STARTING = 0, NET_CONNECTING, NET_CONNECTED, NET_SETUP_AP } net_mode_t;

typedef struct {
    net_mode_t mode;
    char ssid[33];
    char ip[16];
    char ap_ssid[33];
    char ap_pass[65];
    int  rssi;
    bool ap_on;
    bool ap_forced;      // точку доступа включили кнопкой BOOT
    bool ota_running;
} app_state_t;

void app_state_init(void);
app_state_t *app_state_lock(void);
void app_state_unlock(void);
void app_state_get(app_state_t *out);
uint32_t app_millis(void);
