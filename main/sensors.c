// BH1750: непрерывный режим высокого разрешения (1 лк, ~120 мс), читаем 2 байта, лк = код / 1,2.
// BME280/BMP280: обычный режим, замер раз в секунду, фильтр x4; формулы пересчёта — из документации Bosch.
#include "sensors.h"
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "nvs.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "pmu.h"
#include "bsp/esp-bsp.h"

static const char *TAG = "sensors";
static i2c_master_dev_handle_t s_bh, s_bme;
static bool s_is_bme;                    // true — BME280 (есть влажность), false — BMP280
static volatile bool s_lux_ok, s_env_ok;
static volatile float s_lux = -1, s_t, s_h, s_p, s_traw;
static volatile int s_toff;              // десятые градуса (ручная поправка; при автопоправке — добавка к ней)
static volatile bool s_auto = true;      // автопоправка нагрева (NVS sens/auto)
static volatile int s_poff = 40;         // поправка давления, десятые гПа (NVS sens/poff): высота мостика ~35 м ≈ +4
static float s_heat;                     // сглаженный «лишний» нагрев микросхемы питания, °C
static bool s_heat_ok;
static RTC_NOINIT_ATTR float s_heat_rtc;      // переживает перезапуск (не выключение питания)
static RTC_NOINIT_ATTR uint32_t s_heat_magic;
#define HEAT_MAGIC 0x4EA7C0DEu

// Автопоправка (подобрана по журналу 11.12, термометр рядом): датчик в корпусе теплее комнаты
// на постоянные ~3 °C (плата, экран, Wi-Fi) плюс нагрев от зарядки. Зарядку видно по температуре
// микросхемы питания AXP2101: всё, что выше 38 °C, со сглаживанием ~6 минут, даёт +0,48 °C на градус.
// После включения питания (холодный кубик) постоянная часть набирается за 15 минут.
#define AUTO_BASE   3.0f
#define AUTO_K      0.48f
#define AUTO_DIE0   38.0f
#define AUTO_TAU_S  360.0f
#define AUTO_WARM_S 900.0f
#define HUM_FRAC    0.3f                 // влажность пересчитываем только под 30 % поправки (полный пересчёт завышал)

static float auto_corr(void)
{
    float die = pmu_die_temp();
    float x = die > AUTO_DIE0 ? die - AUTO_DIE0 : 0;
    if (die < 1) x = 0;                                  // ещё не прочитана
    if (!s_heat_ok) {
        // Старт: нагрев не скачком от текущей температуры микросхемы (сразу после перезапуска на
        // зарядке она ~60 °C, и поправка уходила на −16 °C). После сбоя или программного перезапуска
        // берём сглаженное значение, сохранённое до него; после включения питания — с нуля.
        if (esp_reset_reason() != ESP_RST_POWERON && s_heat_magic == HEAT_MAGIC &&
            s_heat_rtc >= 0 && s_heat_rtc < 40) s_heat = s_heat_rtc;
        else s_heat = 0;
        s_heat_ok = true;
    }
    if (die > 1) s_heat += (x - s_heat) * (1.0f - expf(-2.0f / AUTO_TAU_S));   // опрос раз в 2 с
    s_heat_rtc = s_heat;
    s_heat_magic = HEAT_MAGIC;
    float base = AUTO_BASE;
    if (esp_reset_reason() == ESP_RST_POWERON) {
        float up = esp_timer_get_time() / 1e6f;
        if (up < AUTO_WARM_S) base *= up / AUTO_WARM_S;
    }
    return -(base + AUTO_K * s_heat);
}
static int s_bh_fail, s_bme_fail;

static struct {
    uint16_t T1; int16_t T2, T3;
    uint16_t P1; int16_t P2, P3, P4, P5, P6, P7, P8, P9;
    uint8_t H1, H3; int16_t H2, H4, H5; int8_t H6;
} C;

static bool add_dev(uint8_t addr, i2c_master_dev_handle_t *h)
{
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (!bus || i2c_master_probe(bus, addr, 50) != ESP_OK) return false;
    i2c_device_config_t cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = 100000 };
    return i2c_master_bus_add_device(bus, &cfg, h) == ESP_OK;
}

static bool rd(i2c_master_dev_handle_t d, uint8_t reg, uint8_t *b, size_t n)
{
    return i2c_master_transmit_receive(d, &reg, 1, b, n, 50) == ESP_OK;
}

static bool wr(i2c_master_dev_handle_t d, uint8_t reg, uint8_t v)
{
    uint8_t b[2] = { reg, v };
    return i2c_master_transmit(d, b, 2, 50) == ESP_OK;
}

static bool bh_start(void)
{
    uint8_t on = 0x01, cont = 0x10;      // включить, непрерывно, 1 лк
    return i2c_master_transmit(s_bh, &on, 1, 50) == ESP_OK && i2c_master_transmit(s_bh, &cont, 1, 50) == ESP_OK;
}

static bool bme_setup(void)
{
    uint8_t c[26], e[7];
    if (!rd(s_bme, 0x88, c, 26)) return false;
#define U16(i) ((uint16_t)(c[i] | c[(i) + 1] << 8))
#define S16(i) ((int16_t)U16(i))
    C.T1 = U16(0); C.T2 = S16(2); C.T3 = S16(4);
    C.P1 = U16(6); C.P2 = S16(8); C.P3 = S16(10); C.P4 = S16(12); C.P5 = S16(14);
    C.P6 = S16(16); C.P7 = S16(18); C.P8 = S16(20); C.P9 = S16(22);
    C.H1 = c[25];
    if (s_is_bme) {
        if (!rd(s_bme, 0xE1, e, 7)) return false;
        C.H2 = (int16_t)(e[0] | e[1] << 8);
        C.H3 = e[2];
        C.H4 = (int16_t)((int8_t)e[3] * 16 | (e[4] & 0x0F));
        C.H5 = (int16_t)((int8_t)e[5] * 16 | (e[4] >> 4));
        C.H6 = (int8_t)e[6];
        if (!wr(s_bme, 0xF2, 0x01)) return false;       // влажность x1 (пишется до ctrl_meas)
    }
    return wr(s_bme, 0xF5, 0xA8)                        // замер раз в 1 с, фильтр x4
        && wr(s_bme, 0xF4, 0x2B);                       // температура x1, давление x2, обычный режим
}

void sensors_init(void)
{
    nvs_handle_t h;
    if (nvs_open("sens", NVS_READONLY, &h) == ESP_OK) {
        int8_t v;
        if (nvs_get_i8(h, "toff", &v) == ESP_OK) s_toff = v;
        uint8_t a;
        if (nvs_get_u8(h, "auto", &a) == ESP_OK) s_auto = a != 0;
        else s_toff = 0;                                 // первая прошивка с автопоправкой: ручная −3…−4,5 больше не нужна
        int16_t p;
        if (nvs_get_i16(h, "poff", &p) == ESP_OK && p >= -100 && p <= 100) s_poff = p;
        nvs_close(h);
    } else s_toff = 0;
    if (add_dev(0x23, &s_bh) || add_dev(0x5C, &s_bh)) {
        if (bh_start()) ESP_LOGI(TAG, "Light sensor BH1750 found");
        else ESP_LOGW(TAG, "BH1750 answered but did not start");
    } else {
        ESP_LOGI(TAG, "Light sensor BH1750 not found (0x23/0x5C)");
    }
    static const uint8_t ba[] = { 0x76, 0x77 };
    for (int i = 0; i < 2 && !s_bme; i++) {
        if (!add_dev(ba[i], &s_bme)) continue;
        uint8_t id = 0;
        rd(s_bme, 0xD0, &id, 1);
        if (id == 0x60 || id == 0x58 || id == 0x56 || id == 0x57) {
            s_is_bme = id == 0x60;
            wr(s_bme, 0xE0, 0xB6);                      // сброс
            vTaskDelay(pdMS_TO_TICKS(10));
            if (bme_setup()) ESP_LOGI(TAG, "%s found at 0x%02X", s_is_bme ? "BME280 (temperature, humidity, pressure)" : "BMP280 (temperature, pressure, no humidity)", ba[i]);
            else ESP_LOGW(TAG, "0x%02X: setup failed", ba[i]);
        } else {
            ESP_LOGW(TAG, "0x%02X answered, chip id 0x%02X is not BME280/BMP280", ba[i], id);
            i2c_master_bus_rm_device(s_bme);
            s_bme = NULL;
        }
    }
    if (!s_bme) ESP_LOGI(TAG, "Temperature sensor BME280/BMP280 not found (0x76/0x77)");
}

static void bme_read(void)
{
    uint8_t d[8];
    if (!rd(s_bme, 0xF7, d, s_is_bme ? 8 : 6)) {
        if (++s_bme_fail == 5) { s_env_ok = false; ESP_LOGW(TAG, "BME280 stopped answering"); }
        return;
    }
    if (s_bme_fail >= 5) ESP_LOGI(TAG, "BME280 answers again");
    s_bme_fail = 0;
    int32_t adc_p = (int32_t)(d[0] << 12 | d[1] << 4 | d[2] >> 4);
    int32_t adc_t = (int32_t)(d[3] << 12 | d[4] << 4 | d[5] >> 4);
    if (adc_t == 0x80000) return;                       // ещё не измерил
    double v1 = (adc_t / 16384.0 - C.T1 / 1024.0) * C.T2;
    double v2 = (adc_t / 131072.0 - C.T1 / 8192.0);
    v2 = v2 * v2 * C.T3;
    double tf = v1 + v2;
    double t = tf / 5120.0;
    // давление
    double p = 0;
    v1 = tf / 2.0 - 64000.0;
    v2 = v1 * v1 * C.P6 / 32768.0;
    v2 = v2 + v1 * C.P5 * 2.0;
    v2 = v2 / 4.0 + C.P4 * 65536.0;
    v1 = (C.P3 * v1 * v1 / 524288.0 + C.P2 * v1) / 524288.0;
    v1 = (1.0 + v1 / 32768.0) * C.P1;
    if (v1 != 0) {
        p = 1048576.0 - adc_p;
        p = (p - v2 / 4096.0) * 6250.0 / v1;
        v1 = C.P9 * p * p / 2147483648.0;
        v2 = p * C.P8 / 32768.0;
        p = p + (v1 + v2 + C.P7) / 16.0;
    }
    double hum = 0;
    if (s_is_bme) {
        int32_t adc_h = d[6] << 8 | d[7];
        double x = tf - 76800.0;
        x = (adc_h - (C.H4 * 64.0 + C.H5 / 16384.0 * x)) *
            (C.H2 / 65536.0 * (1.0 + C.H6 / 67108864.0 * x * (1.0 + C.H3 / 67108864.0 * x)));
        x = x * (1.0 - C.H1 * x / 524288.0);
        hum = x < 0 ? 0 : x > 100 ? 100 : x;
    }
    // поправка: датчик в корпусе греется от платы. Влажность пересчитываем под исправленную
    // температуру (воды в воздухе столько же, а насыщение при другой температуре другое).
    double tc = t + s_toff / 10.0 + (s_auto ? auto_corr() : 0);
    if (s_is_bme && tc != t) {
        double th = t + (tc - t) * (s_auto ? HUM_FRAC : 1.0);
        double es = exp(17.62 * t / (243.12 + t)), ec = exp(17.62 * th / (243.12 + th));
        hum = hum * es / ec;
        if (hum > 100) hum = 100;
    }
    s_t = (float)tc; s_h = (float)hum; s_p = (float)(p / 100.0 + s_poff / 10.0); s_traw = (float)t;
    if (!s_env_ok) {
        s_env_ok = true;
        ESP_LOGI(TAG, "First reading: %d.%d °C (sensor %d.%d), %d%%, %d hPa",
                 (int)tc, abs((int)(tc * 10)) % 10, (int)t, abs((int)(t * 10)) % 10, (int)hum, (int)(p / 100.0));
    }
}

static void bh_read(void)
{
    uint8_t d[2];
    if (i2c_master_receive(s_bh, d, 2, 50) != ESP_OK) {
        if (++s_bh_fail == 5) { s_lux_ok = false; ESP_LOGW(TAG, "BH1750 stopped answering"); }
        if (s_bh_fail % 15 == 0) bh_start();            // попробовать запустить заново
        return;
    }
    if (s_bh_fail >= 5) ESP_LOGI(TAG, "BH1750 answers again");
    s_bh_fail = 0;
    s_lux = (d[0] << 8 | d[1]) / 1.2f;
    if (!s_lux_ok) { s_lux_ok = true; ESP_LOGI(TAG, "First light reading: %d lx", (int)s_lux); }
}

// История давления: точка раз в 10 минут, 19 точек = 3 часа (только в памяти, после перезапуска заново)
#define PH_N 19
static float s_ph[PH_N];
static int s_ph_n;
static int64_t s_ph_last;

static void press_hist(void)
{
    if (!s_env_ok) return;
    int64_t now = esp_timer_get_time();
    if (s_ph_n && now - s_ph_last < 600LL * 1000000) return;
    s_ph_last = now;
    if (s_ph_n == PH_N) { memmove(s_ph, s_ph + 1, sizeof(float) * (PH_N - 1)); s_ph_n--; }
    s_ph[s_ph_n++] = s_p;
}

float sensors_temp_raw(void) { return s_traw; }

int sensors_press_trend(void)
{
    if (s_ph_n < 7) return 2;                      // меньше часа истории
    float d = s_p - s_ph[0];
    float lim = s_ph_n >= PH_N ? 1.0f : 0.6f;      // за 3 ч больше 1 гПа (за час-два — пропорционально меньше)
    return d > lim ? 1 : d < -lim ? -1 : 0;
}

void sensors_poll(void)
{
    if (s_bh) bh_read();
    if (s_bme) { bme_read(); press_hist(); }
}

bool  sensors_lux_ok(void)  { return s_lux_ok; }
float sensors_lux(void)     { return s_lux; }
bool  sensors_env_ok(void)  { return s_env_ok; }
bool  sensors_has_hum(void) { return s_env_ok && s_is_bme; }
float sensors_temp(void)    { return s_t; }
float sensors_hum(void)     { return s_h; }
float sensors_press(void)   { return s_p; }
int   sensors_toff_get(void) { return s_toff; }
bool  sensors_auto_get(void) { return s_auto; }
int   sensors_poff_get(void) { return s_poff; }

static void save_sens(void)
{
    nvs_handle_t h;
    if (nvs_open("sens", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i8(h, "toff", (int8_t)s_toff);
        nvs_set_u8(h, "auto", s_auto ? 1 : 0);
        nvs_set_i16(h, "poff", (int16_t)s_poff);
        nvs_commit(h);
        nvs_close(h);
    }
}

void sensors_auto_set(bool on) { s_auto = on; save_sens(); }

bool sensors_poff_set(int tenths)
{
    if (tenths < -100 || tenths > 100) return false;
    s_poff = tenths;
    save_sens();
    return true;
}

bool sensors_toff_set(int tenths)
{
    if (tenths < -100 || tenths > 50) return false;
    s_toff = tenths;
    save_sens();
    return true;
}
