// CubiX Paper — минимальная основа для Waveshare ESP32-S3-ePaper-1.54:
// Wi-Fi (или своя точка доступа для настройки), веб-страница и обновление прошивки по Wi-Fi.
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "board.h"
#include "logbuf.h"
#include "net_state.h"
#include "screen.h"
#include "web_server.h"
#include "wifi_mgr.h"

static const char *TAG = "main";
#define CONFIRM_MS   30000       // столько новая прошивка должна проработать, чтобы её закрепить
#define ROLLBACK_MS  180000      // не заработала за 3 минуты — вернуться к прошлой

// Короткое нажатие BOOT включает точку доступа для настройки
static void button_task(void *arg)
{
    int held = 0;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(20));
        if (gpio_get_level(PIN_BOOT) == 0) {
            if (++held == 3) {
                ESP_LOGI(TAG, "BOOT: setup access point");
                wifi_mgr_start_setup_ap();
            }
        } else {
            held = 0;
        }
    }
}

static void model_from_state(view_model_t *m)
{
    app_state_t st;
    app_state_get(&st);
    memset(m, 0, sizeof(*m));                // весь целиком: модели сравниваются memcmp
    snprintf(m->version, sizeof(m->version), "v%s", esp_app_get_description()->version);
    if (st.ota_running) {
        m->view = VIEW_UPDATING;
    } else if (st.ap_on && (st.mode != NET_CONNECTED || st.ap_forced)) {
        m->view = VIEW_SETUP;
        strlcpy(m->ssid, st.ap_ssid, sizeof(m->ssid));
        strlcpy(m->pass, st.ap_pass, sizeof(m->pass));
    } else if (st.mode == NET_CONNECTED) {
        m->view = VIEW_READY;
        strlcpy(m->ip, st.ip, sizeof(m->ip));
    } else {
        m->view = VIEW_START;
        strlcpy(m->ssid, st.ssid, sizeof(m->ssid));
    }
}

static void confirm_firmware(bool web_ok)
{
    static bool done = false;
    esp_ota_img_states_t s;
    if (done) return;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &s) != ESP_OK || s != ESP_OTA_IMG_PENDING_VERIFY) {
        done = true;
        return;
    }
    app_state_t st;
    app_state_get(&st);
    bool reachable = web_ok && (st.mode == NET_CONNECTED || st.ap_on);
    if (reachable && app_millis() > CONFIRM_MS) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "New firmware works, keeping it");
        done = true;
    } else if (!reachable && app_millis() > ROLLBACK_MS) {
        ESP_LOGE(TAG, "New firmware is not reachable, going back");
        esp_ota_mark_app_invalid_rollback_and_reboot();
        done = true;
    }
}

void app_main(void)
{
    // держать питание от аккумулятора, когда отпустили кнопку PWR
    gpio_config_t hold = { .pin_bit_mask = 1ULL << PIN_VBAT_HOLD, .mode = GPIO_MODE_OUTPUT };
    gpio_set_level(PIN_VBAT_HOLD, 1);
    gpio_config(&hold);
    gpio_config_t boot = { .pin_bit_mask = 1ULL << PIN_BOOT, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&boot);

    logbuf_init();
    ESP_LOGI(TAG, "CubiX Paper %s", esp_app_get_description()->version);
    app_state_init();
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "NVS: %s", esp_err_to_name(err));
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    // Сначала сеть и страница, потом экран: обновление должно работать, даже если с экраном беда
    wifi_mgr_start();
    bool web_ok = web_server_start();
    xTaskCreate(button_task, "button", 3072, NULL, 3, NULL);
    screen_init();

    view_model_t shown, now, prev;
    memset(&shown, 0xFF, sizeof(shown));
    memset(&prev, 0xFF, sizeof(prev));
    while (1) {
        model_from_state(&now);
        // показываем то, что продержалось две проверки подряд: лишний раз не мигаем
        if (memcmp(&now, &prev, sizeof(now)) == 0 && memcmp(&now, &shown, sizeof(now)) != 0) {
            shown = now;
            screen_show(&now);
        }
        prev = now;
        confirm_firmware(web_ok);
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}
