#include "bat.h"
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "nvs.h"
#include "app_state.h"
#include "board.h"
#include "storage.h"
#include "ui.h"

#define VALID_FROM 1735689600       // раньше 2025 года — часы не стоят
#define MIN_MV     2500             // меньше — аккумулятора нет
#define RISE_MV    60               // поднялось настолько — заряжали
#define NEAR_MV    10               // почти на максимуме — ещё заряжается (или только что сняли с зарядки)
#define FULL_MV    4170             // столько бывает только на зарядке и сразу после неё
#define SETTLE_S   (30 * 60)        // после зарядки напряжение быстро оседает: в расчёт расхода не берём
#define RATE_S     (2 * 3600)       // меньше этого считать рано
#define RATE_PM    15
#define POLL_MS    60000
#define SMOOTH     8                // среднее примерно за столько замеров: Wi-Fi дёргает напряжение
#define EMPTY_MV   3350             // выключиться, пока аккумулятор не испортился
#define EMPTY_N    3                // столько минут подряд
#define OK_MV      3500

typedef struct {
    uint16_t ref, low;              // наибольшее напряжение после зарядки; наименьшее с тех пор
    uint16_t pct;                   // показанный процент
    uint16_t p1;                    // заряд (в десятых процента) в момент t1
    int64_t t0, t1;                 // конец зарядки; начало расчёта расхода. 0 — неизвестно
} rec_t;

static const char *TAG = "bat";
static rec_t s, s_saved;
static int s_mv, s_pm;
static int64_t s_now;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

// Литиевый аккумулятор почти без нагрузки. Десятые доли процента
static int permille(int mv)
{
    static const uint16_t V[][2] = { { 3350, 0 }, { 3610, 50 }, { 3690, 100 }, { 3730, 200 }, { 3770, 300 }, { 3800, 400 },
        { 3840, 500 }, { 3870, 600 }, { 3950, 700 }, { 4020, 800 }, { 4110, 900 }, { 4180, 1000 } };
    if (mv <= V[0][0]) return 0;
    for (int i = 1; i < (int)(sizeof(V) / sizeof(V[0])); i++)
        if (mv < V[i][0]) return V[i - 1][1] + (mv - V[i - 1][0]) * (V[i][1] - V[i - 1][1]) / (V[i][0] - V[i - 1][0]);
    return 1000;
}

static int measure(void)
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

void bat_init(void)
{
    nvs_handle_t h;
    if (nvs_open("bat", NVS_READONLY, &h) != ESP_OK) return;
    size_t n = sizeof(s);
    if (nvs_get_blob(h, "rec", &s, &n) != ESP_OK || n != sizeof(s)) memset(&s, 0, sizeof(s));
    nvs_close(h);
    s_saved = s;
}

static void save(void)
{
    portENTER_CRITICAL(&s_mux);
    rec_t r = s;
    portEXIT_CRITICAL(&s_mux);
    nvs_handle_t h;
    if (memcmp(&r, &s_saved, sizeof(r)) == 0 || nvs_open("bat", NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_set_blob(h, "rec", &r, sizeof(r)) == ESP_OK && nvs_commit(h) == ESP_OK) s_saved = r;
    nvs_close(h);
}

static void add(int mv, int64_t now)
{
    portENTER_CRITICAL(&s_mux);
    if (mv < MIN_MV) { s_mv = 0; portEXIT_CRITICAL(&s_mux); return; }
    if (now < VALID_FROM) now = 0;
    int pm = permille(mv), pct = (pm + 5) / 10;
    if (pct < 1) pct = 1;
    bool risen = !s.ref || mv > s.low + RISE_MV;
    bool charge = risen || mv >= FULL_MV || mv + NEAR_MV >= s.ref;
    if (charge || (now && (!s.t0 || now < s.t0))) {
        if (risen || mv > s.ref) s.ref = mv;       // только вверх: иначе порог сползал бы вместе с разрядом
        if (risen) s.low = mv;
        s.t0 = now;
        s.t1 = 0;
    } else if (now && !s.t1 && now - s.t0 >= SETTLE_S) {
        s.t1 = now;
        s.p1 = pm;
    }
    if (mv < s.low) s.low = mv;
    // Процент не должен прыгать туда-сюда: каждая смена — перерисовка экрана.
    int d = pct - s.pct;
    if (!s.pct || d >= (charge ? 1 : 5) || d < 0) s.pct = pct;
    s_mv = mv;
    s_pm = pm;
    s_now = now;
    portEXIT_CRITICAL(&s_mux);
}

void bat_get(bat_info_t *o)
{
    portENTER_CRITICAL(&s_mux);
    rec_t r = s;
    int mv = s_mv, pm = s_pm;
    int64_t now = s_now;
    portEXIT_CRITICAL(&s_mux);
    memset(o, 0, sizeof(*o));
    o->up_s = -1;
    if (!mv) return;
    o->mv = mv;
    o->pct = r.pct;
    if (now && r.t0) o->up_s = (long)(now - r.t0);
    int used = r.p1 - pm;
    if (!now || !r.t1 || now - r.t1 < RATE_S || used < RATE_PM) return;
    o->rate = (int)((int64_t)used * 86400 / (now - r.t1));
    if (o->rate < 1) o->rate = 1;
    o->left = pm * 10 / o->rate;
}

void bat_poll(void)
{
    static uint32_t last;
    static int avg, n, empty;            // avg — в 1/16 мВ
    static bool gave_up;                 // уже пробовали выключиться, а плата живёт: питание от USB
    uint32_t t = app_millis();
    if (last && t - last < POLL_MS) return;
    last = t ? t : 1;
    int mv = measure();
    if (mv < MIN_MV) avg = 0;
    else avg = avg ? avg + (mv * 16 - avg) / SMOOTH : mv * 16;
    add(avg / 16, time(NULL));
    if (++n % 10 == 0) save();

    if (mv >= OK_MV) gave_up = false;
    empty = mv >= MIN_MV && mv < EMPTY_MV ? empty + 1 : 0;
    app_state_t st;
    app_state_get(&st);
    if (empty < EMPTY_N || gave_up || st.ota_running || storage_busy()) return;
    ESP_LOGW(TAG, "Battery empty, %d mV: turning off", mv);
    save();
    ui_battery_empty();
    gave_up = true;
}
