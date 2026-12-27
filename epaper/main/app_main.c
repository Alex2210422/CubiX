// CubiX Paper — Waveshare ESP32-S3-ePaper-1.54: часы и календарь на e-Paper, файлы по Wi-Fi и по кабелю,
// синхронизация с кубиком CubiX, обновление прошивки по Wi-Fi.
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_task_wdt.h"
#include "app_state.h"
#include "bat.h"
#include "board.h"
#include "buttons.h"
#include "cfg.h"
#include "clock.h"
#include "eta.h"
#include "health.h"
#include "logbuf.h"
#include "nap.h"
#include "storage.h"
#include "sync.h"
#include "ui.h"
#include "web_server.h"
#include "wifi_mgr.h"

static const char *TAG = "main";
#define CONFIRM_MS   30000       // столько новая прошивка должна проработать, чтобы её закрепить
#define ROLLBACK_MS  180000      // не заработала за 3 минуты — вернуться к прошлой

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
    board_init();                // первым: держать питание от аккумулятора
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
    cfg_init();
    clock_init();
    eta_init();
    bat_init();
    if (nap_wake()) nap_cycle();     // режим «от аккумулятора»: только обновить ETA и снова спать
    bat_add(nap_battery_mv(), time(NULL), true);     // до Wi-Fi напряжение ещё не просело

    // Сначала сеть и страница, потом экран: обновление должно работать, даже если с экраном беда
    storage_init();
    health_init();
    wifi_mgr_start();
    bool web_ok = web_server_start() == ESP_OK;
    sync_start();
    buttons_start(ui_button);
    ui_start();

    esp_task_wdt_add(NULL);
    uint32_t busy_ms = 0;
    for (uint32_t n = 0; ; n++) {
        ui_poll();
        if (n % 10 == 0) {                               // раз в 0,5 с
            storage_poll();
            health_poll();
            confirm_firmware(web_ok);
            nap_poll();
            app_state_t st;
            app_state_get(&st);
            if (storage_busy() || st.ota_running) busy_ms = app_millis();
            wifi_mgr_fast(busy_ms && app_millis() - busy_ms < 10000);
        }
        if (n % 600 == 300) storage_update_usage();      // раз в 30 с
        esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
