// CubiX — прошивка кубика на Waveshare ESP32-S3-Touch-AMOLED-2.16.
// Этап 1: экран, тач, питание, кнопки, Wi-Fi, обновление по воздуху с откатом.
// Этап 2: веб-страница обмена файлами (телефон -> кубик -> компьютер), часы.
#include "esp_heap_caps.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_ota_ops.h"
#include "esp_task_wdt.h"
#include "esp_app_desc.h"
#include "nvs_flash.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "app_state.h"
#include "pmu.h"
#include "buttons.h"
#include "wifi_mgr.h"
#include "storage.h"
#include "web_server.h"
#include "ui.h"
#include "clock.h"
#include "health.h"
#include "display.h"
#include "logbuf.h"
#include "alarm.h"
#include "ble.h"
#include "imu.h"
#include "sensors.h"
#include "smb_share.h"
#include "driver/temperature_sensor.h"
#include "esp_timer.h"

static const char *TAG = "main";
static bool s_display_ok = false;

// Замок LVGL. bsp_display_lock() возвращает результат esp_lv_adapter_lock() как bool,
// а тот при успехе отдаёт ESP_OK (= 0) — получалось «не удалось», хотя замок взят.
// Из-за этого главный цикл не обновлял экран и не отпускал замок, и тач переставал работать.
// Поэтому зовём адаптер напрямую и понимаем оба варианта ответа (bool или esp_err_t).
#define LV_LOCK_OK(r) _Generic((r), _Bool: (bool)(r), default: ((r) == ESP_OK))
static bool ui_lock(void)
{
    __auto_type r = esp_lv_adapter_lock(-1);
    return LV_LOCK_OK(r);
}
#define LOCK()   ui_lock()
#define UNLOCK() esp_lv_adapter_unlock()

// Экран повёрнут так, что KEY оказался внизу/слева: KEY и BOOT меняются ролями
// (следующий/предыдущий трек, громче/тише, месяц вперёд/назад остаются «правильными»).
static bool keys_swapped(void)
{
    int r = display_rotation();
    return r == 180 || r == 270;
}

// Раз в минуту в журнал: датчик (без поправки), что показывает кубик, нагрев микросхем, зарядка, яркость.
// По этим строкам и термометру рядом подбирается поправка температуры (сборка 185).
static void temp_log(void)
{
    if (!sensors_env_ok()) return;
    static temperature_sensor_handle_t ts;
    static bool ts_tried;
    if (!ts_tried) {
        ts_tried = true;
        temperature_sensor_config_t c = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 80);
        if (temperature_sensor_install(&c, &ts) != ESP_OK || temperature_sensor_enable(ts) != ESP_OK) ts = NULL;
    }
    float chip = 0;
    if (ts) temperature_sensor_get_celsius(ts, &chip);
    app_state_t *st = app_state_lock();
    bool chg = st->charging, usb = st->usb_power;
    int pct = st->batt_percent, mv = st->batt_mv;
    app_state_unlock();
    int raw = (int)lroundf(sensors_temp_raw() * 10), shown = (int)lroundf(sensors_temp() * 10);
    int die = (int)lroundf(pmu_die_temp() * 10), cpu = (int)lroundf(chip * 10);
    health_log("Temp: sensor %d.%d, shown %d.%d, hum %d%%, ESP32 %d.%d, power chip %d.%d, %s, battery %d%% %d mV, screen %d%%%s, light %d lx",
               raw / 10, abs(raw % 10), shown / 10, abs(shown % 10), (int)lroundf(sensors_hum()),
               cpu / 10, abs(cpu % 10), die / 10, abs(die % 10),
               chg ? "charging" : usb ? "USB, not charging" : "on battery", pct, mv,
               ui_is_lit() ? ui_bright_now() : 0, ui_is_lit() ? "" : " (off)", sensors_lux_ok() ? (int)lroundf(sensors_lux()) : -1);
}

#define PWR_DOUBLE_US (350 * 1000)
static esp_timer_handle_t s_pwr_timer;
static void pwr_single_cb(void *arg)
{
    if (LOCK()) { ui_toggle_screen(); UNLOCK(); }
}

static void on_button(btn_id_t id, btn_event_t ev)
{
    if (ev != BTN_REPEAT) ESP_LOGI(TAG, "Button %d %s", id, ev == BTN_LONG ? "long" : "short");
    if (!s_display_ok) return;
    // Звонит будильник: KEY — отложить на 5 минут, остальные кнопки — выключить
    if (alarm_ringing()) {
        if (ev == BTN_REPEAT) return;
        if (id == BTN_KEY) alarm_snooze();
        else alarm_dismiss();
        return;
    }
    // Экран плеера: нажать KEY — следующий трек, BOOT — предыдущий; держать KEY — громче, BOOT — тише (пока держишь)
    if ((id == BTN_KEY || id == BTN_BOOT) && ui_player_open()) {
        // экран погашен (плеер мог открыться сам, когда пошла музыка): нажатие только будит экран
        if (!ui_is_lit()) {
            if (ev == BTN_SHORT || ev == BTN_RELEASE) { if (LOCK()) { ui_wake(); UNLOCK(); } }
            return;
        }
        bool fwd = (id == BTN_KEY) != keys_swapped();
        if (ev == BTN_SHORT) ble_music_cmd(fwd ? 3 : 4);
        else if (ev == BTN_REPEAT) ble_music_cmd(fwd ? 5 : 6);   // каждые 0,25 с удержания
        if (LOCK()) {
            if (ev == BTN_REPEAT || ev == BTN_LONG) ui_vol_flash();   // громкость меняется — полоска у кнопок
            lv_display_trigger_activity(NULL);
            UNLOCK();
        }
        return;
    }
    // Проигрыватель «Files»: KEY — громче, BOOT — тише (держать — дальше); PWR — пауза
    {
        bool fp = false, dark = false;
        if (LOCK()) { fp = ui_files_player(); dark = fp && !ui_is_lit(); UNLOCK(); }
        if (dark && (id == BTN_KEY || id == BTN_BOOT)) {          // экран погас: нажатие только будит
            if (ev == BTN_SHORT || ev == BTN_RELEASE) { if (LOCK()) { ui_wake(); UNLOCK(); } }
            return;
        }
        if (fp && (id == BTN_KEY || id == BTN_BOOT)) {
            if (ev == BTN_SHORT || ev == BTN_REPEAT) {
                bool up = (id == BTN_KEY) != keys_swapped();
                if (LOCK()) { ui_files_vol(up ? +5 : -5); lv_display_trigger_activity(NULL); UNLOCK(); }
            }
            return;
        }
        if (fp && !dark && id == BTN_PWR && ev == BTN_SHORT) {
            if (LOCK()) { ui_files_pause(); lv_display_trigger_activity(NULL); UNLOCK(); }
            return;
        }
    }
    // Экран плеера светится: PWR — пауза / дальше (экран погаснет сам по таймеру)
    if (id == BTN_PWR && ev == BTN_SHORT && ui_player_open() && ui_is_lit()) {
        ble_music_cmd(2);
        if (LOCK()) { lv_display_trigger_activity(NULL); UNLOCK(); }
        return;
    }
    if (ev == BTN_REPEAT) return;
    // Календарь: KEY — следующий месяц, BOOT — предыдущий (как треки в плеере)
    if ((id == BTN_KEY || id == BTN_BOOT) && (ev == BTN_SHORT || ev == BTN_RELEASE)) {
        bool done = false;
        bool fwd = (id == BTN_KEY) != keys_swapped();
        if (LOCK()) { done = ui_cal_step(fwd ? +1 : -1); UNLOCK(); }
        if (done) return;
    }
    if (ev == BTN_RELEASE) ev = BTN_SHORT;
    LOCK();
    switch (id) {
    case BTN_KEY:
        if (ev == BTN_SHORT) {
            ui_toggle_qr();                  // короткое KEY — QR-код страницы (и из сна), ещё раз — закрыть
        } else {
            // Долгое нажатие KEY: включить точку доступа, чтобы сменить сеть Wi-Fi
            UNLOCK();
            wifi_mgr_start_setup_ap();
            LOCK();
            ui_wake();
        }
        break;
    case BTN_PWR:
        // одно нажатие — погасить/зажечь (через 0,35 с, ждём второго); два быстрых — бегущие часы
        if (ev == BTN_SHORT) {
            if (esp_timer_is_active(s_pwr_timer)) { esp_timer_stop(s_pwr_timer); ui_saver_now(); }
            else esp_timer_start_once(s_pwr_timer, PWR_DOUBLE_US);
        }
        break;
    case BTN_BOOT:
        if (ev != BTN_SHORT || !ui_files_boot()) ui_wake();   // на часах — «Files», в «Files» — закрыть
        break;
    default:
        break;
    }
    UNLOCK();
}

// Откат прошивки: новая версия считается рабочей, только если 60 секунд прожила без сбоев.
// Если она зависнет или перезагрузится раньше — загрузчик вернёт предыдущую версию.
static void confirm_firmware_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(60 * 1000));
    esp_ota_img_states_t state;
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "New firmware confirmed");
    }
    vTaskDelete(NULL);
}

// Замер внутренней памяти после каждого шага запуска (чтобы видеть, кто её забирает)
static void ram_step(const char *what)
{
    ESP_LOGW(TAG, "RAM after %s: free %u B, largest %u B", what,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

void app_main(void)
{
    logbuf_init();      // копия лога для страницы (Settings → Log), без компьютера
    const esp_app_desc_t *d = esp_app_get_description();
    ESP_LOGI(TAG, "CubiX, version %s", d->version);

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    app_state_init();
    alarm_init();        // до экрана: экран показывает ближайший будильник
    ble_init();          // настройки Bluetooth (сам Bluetooth — позже, после экрана и Wi-Fi)
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ram_step("start");

    // Экран + тач (драйверы из официального BSP Waveshare)
    lv_display_t *disp = display_start();
    ram_step("display");
    s_display_ok = disp != NULL;
    if (s_display_ok) {
        LOCK();
        ui_init();
        UNLOCK();
    } else {
        ESP_LOGE(TAG, "Display failed to start, running without it");
    }
    ram_step("ui");

    ble_start();         // Bluetooth раньше USB и Wi-Fi: контроллеру нужна внутренняя память
    ram_step("bluetooth");

    // Питание (AXP2101 на той же шине I2C, что и тач)
    bsp_i2c_init();
    if (pmu_init() != ESP_OK) ESP_LOGE(TAG, "AXP2101 not found");
    clock_init();     // время из микросхемы часов PCF85063 (та же шина I2C)
    bool imu_ok = imu_init();   // акселерометр QMI8658 — поворот экрана
    sensors_init();             // свет BH1750, температура BME280/BMP280 (если припаяны)
    ram_step("pmu+clock");

    const esp_timer_create_args_t pt = { .callback = pwr_single_cb, .name = "pwr" };
    esp_timer_create(&pt, &s_pwr_timer);
    buttons_start(on_button);
    storage_init();
    ram_step("storage+usb");
    health_init();       // журнал: почему кубик перезапускался в прошлый раз
    ram_step("health");
    wifi_mgr_start();
    ram_step("wifi");
    smb_share_init();    // сетевой диск (если включён): раньше веб-сервера, пока есть цельные куски памяти
    ram_step("smb");
    web_server_start();
    ram_step("web");
    xTaskCreate(confirm_firmware_task, "fw_confirm", 3072, NULL, 2, NULL);

    // Главный цикл: обновление экрана и показаний. Сторожевой таймер перезагрузит кубик,
    // если цикл зависнет больше чем на 15 секунд.
    esp_task_wdt_add(NULL);
    uint32_t n = 0;
    while (1) {
        if (n % 10 == 0) { pmu_poll(); wifi_mgr_power_poll(); }   // раз в 5 с
        if (n % 4 == 1) sensors_poll();              // датчики — раз в 2 с
        if (n % 120 == 61) temp_log();               // раз в минуту — строка для подбора поправки температуры
        if (n % 60 == 30) storage_update_usage();    // раз в 30 с
        storage_poll();                              // USB-флешка: кому сейчас отдана память
        {
            struct tm tm;
            bool ok = clock_local(&tm);
            alarm_poll(&tm, ok);                     // будильники
        }
        bool awake = false;
        int rot = display_rotation();
        if (imu_ok) {
            int o = ui_arot_get() ? imu_orientation() : 0;
            if (o >= 0) rot = o;
        }
        if (s_display_ok && LOCK()) {
            if (rot != display_rotation()) display_set_rotation(rot);
            ui_update();
            awake = ui_is_awake();
            UNLOCK();
        }
        health_poll(awake);                             // память и ночная перезагрузка
        esp_task_wdt_reset();
        n++;
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}
