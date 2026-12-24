#include "shtc3.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs.h"
#include "board.h"

static const char *TAG = "shtc3";
#define ADDR         0x70
#define BOARD_HEAT   4.0f          // плата греет датчик: столько же вычитает пример Waveshare
#define TRIM_MAX     100

static i2c_master_dev_handle_t s_dev;
static volatile bool s_ok;
static volatile float s_t, s_h;
static volatile int s_trim;

static bool cmd(uint16_t c)
{
    uint8_t b[2] = { c >> 8, c & 0xFF };
    return i2c_master_transmit(s_dev, b, 2, 100) == ESP_OK;
}

static uint8_t crc8(const uint8_t *d, int n)
{
    uint8_t c = 0xFF;
    for (int i = 0; i < n; i++) {
        c ^= d[i];
        for (int k = 0; k < 8; k++) c = c & 0x80 ? (c << 1) ^ 0x31 : c << 1;
    }
    return c;
}

void shtc3_init(void)
{
    nvs_handle_t h;
    if (nvs_open("paper", NVS_READONLY, &h) == ESP_OK) {
        int16_t v = 0;
        if (nvs_get_i16(h, "toff", &v) == ESP_OK && v >= -TRIM_MAX && v <= TRIM_MAX) s_trim = v;
        nvs_close(h);
    }
    i2c_device_config_t cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = ADDR, .scl_speed_hz = 400000 };
    if (!board_i2c() || i2c_master_bus_add_device(board_i2c(), &cfg, &s_dev) != ESP_OK) s_dev = NULL;
    shtc3_poll();
}

void shtc3_poll(void)
{
    if (!s_dev) return;
    uint8_t d[6];
    cmd(0x3517);                                   // проснуться
    vTaskDelay(pdMS_TO_TICKS(2));
    bool ok = cmd(0x7866);                         // замер: сначала температура
    vTaskDelay(pdMS_TO_TICKS(15));
    ok = ok && i2c_master_receive(s_dev, d, 6, 100) == ESP_OK && crc8(d, 2) == d[2] && crc8(d + 3, 2) == d[5];
    cmd(0xB098);                                   // спать
    if (ok) {
        s_t = 175.0f * ((d[0] << 8) | d[1]) / 65536.0f - 45.0f - BOARD_HEAT;
        s_h = 100.0f * ((d[3] << 8) | d[4]) / 65536.0f;
    } else if (s_ok) {
        ESP_LOGW(TAG, "Sensor is not responding");
    }
    s_ok = ok;
}

bool shtc3_get(float *temp, float *hum)
{
    if (!s_ok) return false;
    *temp = s_t + s_trim / 10.0f;
    *hum = s_h;
    return true;
}

int shtc3_trim_get(void) { return s_trim; }

bool shtc3_trim_set(int tenths)
{
    if (tenths < -TRIM_MAX || tenths > TRIM_MAX) return false;
    s_trim = tenths;
    nvs_handle_t h;
    if (nvs_open("paper", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i16(h, "toff", tenths);
        nvs_commit(h);
        nvs_close(h);
    }
    return true;
}
