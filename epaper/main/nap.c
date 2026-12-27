#include "nap.h"
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/rtc_io.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_wifi.h"
#include "tusb.h"
#include "app_state.h"
#include "bat.h"
#include "board.h"
#include "eta.h"
#include "screen.h"
#include "storage.h"
#include "sync.h"
#include "ui.h"
#include "web_server.h"
#include "wifi_mgr.h"

static const char *TAG = "nap";
#define AWAKE_MS     (3 * 60 * 1000)     // после включения столько работает страница
#define AWAKE_MAX_MS (10 * 60 * 1000)    // дольше не ждём, даже если страница открыта
#define PAGE_MS      60000               // страницу открывали не раньше
#define BAT_MS       60000               // как часто мерить аккумулятор, пока не спим
#define NET_MS       15000               // столько ждём Wi-Fi
#define EXIT_MS      10000               // столько держать BOOT, чтобы выйти из режима
#define OFF_MS       (30 * 60 * 1000)    // сон выключили кнопкой: от аккумулятора вернётся сам через столько
#define SERIES_MS    700                 // пауза, после которой нажатия не считаются подряд
#define SERIES_N     3                   // первое нажатие будит плату, следующее может прийтись на запуск: хватит трёх после него
#define USB_MV       4170                // столько при включённом Wi-Fi бывает только от USB
#define USB_RISE_MV  5                   // за полчаса без сна напряжение не упало, а выросло — идёт зарядка
#define OFF_MAGIC    0x51EE90FFu
#define EMPTY_MV     3350                // выключиться, пока аккумулятор не испортился
#define OK_MV        3500
#define EMPTY_N      3                   // без сна — столько минут подряд: Wi-Fi дёргает напряжение
#define FULL_MIN     (24 * 60)           // раз в сутки перерисовать полностью: e-Paper не любит стоять неделями

// Переживает сон, но не выключение
static RTC_DATA_ATTR struct {
    view_model_t shown;                  // что на экране
    bool have, empty;
    uint8_t fails;                       // сколько раз подряд не ответил кубик
    uint16_t age_min;                    // сколько минут картинке
} s_rtc;

static RTC_NOINIT_ATTR uint32_t s_off;   // OFF_MAGIC — сон выключен; переживает и перезапуск
static volatile bool s_go;               // уснуть сейчас, не ждать

int nap_battery_mv(void)
{
    static adc_oneshot_unit_handle_t adc;
    static adc_cali_handle_t cali;
    if (!adc) {
        adc_oneshot_unit_init_cfg_t u = { .unit_id = ADC_UNIT_1 };
        adc_oneshot_chan_cfg_t c = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12 };
        adc_cali_curve_fitting_config_t k = { .unit_id = ADC_UNIT_1, .chan = BAT_ADC_CH, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12 };
        if (adc_oneshot_new_unit(&u, &adc) != ESP_OK) { adc = NULL; return 0; }
        adc_oneshot_config_channel(adc, BAT_ADC_CH, &c);
        if (adc_cali_create_scheme_curve_fitting(&k, &cali) != ESP_OK) cali = NULL;
    }
    int sum = 0;
    for (int i = 0; i < 64; i++) {
        int mv = 0;
        if (!cali || adc_oneshot_get_calibrated_result(adc, cali, BAT_ADC_CH, &mv) != ESP_OK) return 0;
        sum += mv;
    }
    return sum * 2 / 64;                 // на входе делитель 1:2
}

bool nap_wake(void)
{
    eta_t e;
    eta_get(&e);
    return esp_reset_reason() == ESP_RST_DEEPSLEEP && e.slp;
}

bool nap_is_off(void) { return s_off == OFF_MAGIC; }

void nap_toggle(void)
{
    bool off = !nap_is_off();
    s_off = off ? OFF_MAGIC : 0;
    s_go = !off;
    ESP_LOGI(TAG, "Sleep %s by the button", off ? "off" : "on");
}

static bool held(gpio_num_t pin) { return gpio_get_level(pin) == 0; }

static void sleep_now(int minutes)
{
    esp_wifi_stop();
    gpio_set_level(PIN_LED, 1);
    for (int i = 0; i < 60 && (held(PIN_BOOT) || held(PIN_PWR)); i++) { vTaskDelay(pdMS_TO_TICKS(50)); esp_task_wdt_reset(); }
    // Залипшая кнопка будила бы плату без конца. Подтяжка у обеих кнопок своя, на плате
    uint64_t keys = (held(PIN_BOOT) ? 0 : 1ULL << PIN_BOOT) | (held(PIN_PWR) ? 0 : 1ULL << PIN_PWR);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    if (keys) esp_sleep_enable_ext1_wakeup_io(keys, ESP_EXT1_WAKEUP_ANY_LOW);
    esp_sleep_enable_timer_wakeup(minutes * 60ULL * 1000000ULL);
    gpio_set_level(PIN_VBAT_HOLD, 1);
    rtc_gpio_hold_en(PIN_VBAT_HOLD);     // иначе во сне плата сама себя отключит от аккумулятора
    bat_save();
    s_rtc.age_min += minutes;
    ESP_LOGI(TAG, "Sleeping for %d min", minutes);
    vTaskDelay(pdMS_TO_TICKS(20));
    esp_deep_sleep_start();
}

static void show(const view_model_t *m)
{
    if (s_rtc.have && s_rtc.age_min < FULL_MIN && memcmp(m, &s_rtc.shown, sizeof(*m)) == 0) return;
    screen_init();
    screen_show(m, true);
    s_rtc.shown = *m;
    s_rtc.have = true;
    s_rtc.age_min = 0;
}

static void exit_check(void)
{
    if (app_millis() < EXIT_MS) return;  // считаем с пробуждения: его и вызвало нажатие
    ESP_LOGI(TAG, "BOOT held: leaving the battery mode");
    ui_eta_exit();
    esp_restart();
}

// Пока BOOT держат, ждём: отпустили — обычное обновление, продержали 10 с — выход
static void wait_boot(void)
{
    while (held(PIN_BOOT)) { exit_check(); vTaskDelay(pdMS_TO_TICKS(50)); esp_task_wdt_reset(); }
}

// Плату разбудили кнопкой BOOT: нажимают её дальше — выключить сон
static bool series(void)
{
    int n = 0;
    bool was = false;
    for (uint32_t t = app_millis(); app_millis() - t < SERIES_MS; vTaskDelay(pdMS_TO_TICKS(15))) {
        bool now = held(PIN_BOOT);
        if (now && !was) n++;
        if (now) { t = app_millis(); exit_check(); }
        was = now;
        esp_task_wdt_reset();
    }
    return n >= SERIES_N;
}

void nap_cycle(void)
{
    esp_task_wdt_add(NULL);              // зависнет — плата перезагрузится, а не высадит аккумулятор
    bool key = esp_sleep_get_wakeup_causes() & (1u << ESP_SLEEP_WAKEUP_EXT1);
    if (key) {
        gpio_set_level(PIN_LED, 0);      // «нажатие принято», горит до конца обновления
        wait_boot();
        if ((esp_sleep_get_ext1_wakeup_status() & (1ULL << PIN_BOOT)) && series()) {
            s_off = OFF_MAGIC;
            ESP_LOGI(TAG, "Sleep off by the button");
            esp_restart();               // дальше — обычный запуск, со страницей и файлами
        }
    }
    eta_t e;
    eta_get(&e);
    int mv = nap_battery_mv();
    bat_add(mv, time(NULL), true);
    ESP_LOGI(TAG, "Awake by %s, battery %d mV", key ? "a button" : "timer", mv);
    if (mv > 2500 && mv < (s_rtc.empty ? OK_MV : EMPTY_MV)) {
        view_model_t m;
        ui_eta_model(&m);
        m.bat = 0;
        m.view = VIEW_EMPTY;
        show(&m);
        s_rtc.empty = true;
        gpio_set_level(PIN_VBAT_HOLD, 0);        // от аккумулятора — выключились; дальше живём, только если есть USB
        vTaskDelay(pdMS_TO_TICKS(500));
        sleep_now(15);
    }
    s_rtc.empty = false;
    esp_task_wdt_reset();
    bool ok = wifi_mgr_quick(NET_MS);
    esp_task_wdt_reset();
    if (ok) ok = sync_once();
    esp_task_wdt_reset();
    s_rtc.fails = ok ? 0 : s_rtc.fails < 100 ? s_rtc.fails + 1 : 100;
    if (!ok) ESP_LOGW(TAG, "CubiX did not answer");
    eta_get(&e);
    if (!e.slp) esp_restart();                   // режим выключили на странице кубика
    view_model_t m;
    ui_eta_model(&m);
    show(&m);
    int iv = e.iv;
    if (s_rtc.fails >= 4) iv *= 2;               // сети нет давно: не тратить аккумулятор на поиски
    if (s_rtc.fails >= 8) iv *= 2;
    sleep_now(iv > 60 ? 60 : iv);
}

// Режим сна выключен, но аккумулятор всё равно не даём посадить до порчи
static void empty_check(int mv)
{
    static int low;
    static bool usb;                     // уже пробовали выключиться, а плата живёт: питание от USB
    if (mv >= OK_MV) usb = false;
    low = mv > 2500 && mv < EMPTY_MV ? low + 1 : 0;
    app_state_t st;
    app_state_get(&st);
    if (low < EMPTY_N || usb || st.ota_running || storage_busy()) return;
    ESP_LOGW(TAG, "Battery empty, %d mV: turning off", mv);
    bat_save();
    ui_battery_empty();
    usb = true;
}

void nap_poll(void)
{
    static uint32_t since, bat_ms, off_ms;
    static int n, off_mv;
    uint32_t now = app_millis();
    int mv = -1;
    if (!bat_ms || now - bat_ms > BAT_MS) {
        bat_ms = now ? now : 1;
        mv = nap_battery_mv();
        bat_add(mv, time(NULL), false);
        if (++n % 10 == 0) bat_save();
    }
    eta_t e;
    eta_get(&e);
    if (!e.slp) {
        since = off_ms = s_off = 0;
        s_go = false;
        if (mv >= 0) empty_check(mv);
        return;
    }
    if (!since) since = now ? now : 1;
    if (!nap_is_off()) off_ms = 0;
    else if (!off_ms) { off_ms = now ? now : 1; off_mv = 0; }
    if (off_ms) {
        if (!off_mv && mv > 0 && now - off_ms > BAT_MS) off_mv = mv;       // первая минута — просадка от запуска
        if (mv > 2500 && mv < EMPTY_MV) s_go = true;                        // пора беречь аккумулятор
        if (!s_go && now - off_ms < OFF_MS) return;
        mv = nap_battery_mv();
        if (!s_go && ((tud_mounted() && !tud_suspended()) || mv >= USB_MV || (off_mv && mv >= off_mv + USB_RISE_MV))) { off_ms = 0; return; }
    }
    app_state_t st;
    app_state_get(&st);
    esp_ota_img_states_t img;
    if (st.ota_running || storage_busy()) return;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &img) == ESP_OK && img == ESP_OTA_IMG_PENDING_VERIFY) return;
    uint32_t age = now - since;
    if (!s_go && age < AWAKE_MS) return;
    if (!s_go && !off_ms && age < AWAKE_MAX_MS && now - web_last_ms() < PAGE_MS) return;
    if (off_ms) ESP_LOGI(TAG, "On battery: sleep is on again");
    s_off = 0;
    view_model_t m;
    ui_eta_model(&m);
    screen_show(&m, true);
    s_rtc.shown = m;
    s_rtc.have = true;
    s_rtc.age_min = s_rtc.fails = 0;
    s_rtc.empty = false;
    sleep_now(e.iv);
}
