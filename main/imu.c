// QMI8658: ускорение по трём осям, ±2g, 62,5 Гц, гироскоп выключен.
// Ориентация: какая ось смотрит вверх (сила тяжести в плоскости экрана). Новое положение
// принимается, только если держится ~1 с и кубик явно стоит (не у границы между положениями).
#include "imu.h"
#include <math.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "bsp/esp-bsp.h"

static const char *TAG = "imu";
static i2c_master_dev_handle_t s_dev;

#define REG_WHO_AM_I 0x00     // = 0x05
#define REG_CTRL1    0x02
#define REG_CTRL2    0x03
#define REG_CTRL7    0x08
#define REG_AX_L     0x35
#define REG_RESET    0x60

static bool wr(uint8_t reg, uint8_t v)
{
    uint8_t b[2] = { reg, v };
    return i2c_master_transmit(s_dev, b, 2, 50) == ESP_OK;
}

static bool rd(uint8_t reg, uint8_t *d, size_t n)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, d, n, 50) == ESP_OK;
}

bool imu_init(void)
{
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (!bus) return false;
    static const uint8_t addrs[] = { 0x6B, 0x6A };
    for (int i = 0; i < 2 && !s_dev; i++) {
        if (i2c_master_probe(bus, addrs[i], 50) != ESP_OK) continue;
        i2c_device_config_t cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addrs[i], .scl_speed_hz = 400000 };
        if (i2c_master_bus_add_device(bus, &cfg, &s_dev) != ESP_OK) { s_dev = NULL; continue; }
        uint8_t id = 0;
        if (!rd(REG_WHO_AM_I, &id, 1) || id != 0x05) {
            ESP_LOGW(TAG, "0x%02X answered, but WHO_AM_I = 0x%02X", addrs[i], id);
            i2c_master_bus_rm_device(s_dev);
            s_dev = NULL;
            continue;
        }
        ESP_LOGI(TAG, "QMI8658 found at 0x%02X", addrs[i]);
    }
    if (!s_dev) { ESP_LOGW(TAG, "Accelerometer not found, no auto-rotate"); return false; }
    wr(REG_RESET, 0xB0);                  // программный сброс
    vTaskDelay(pdMS_TO_TICKS(20));
    bool ok = wr(REG_CTRL1, 0x40)         // автоинкремент адреса, младший байт первым
           && wr(REG_CTRL2, 0x07)         // ±2g, 62,5 Гц
           && wr(REG_CTRL7, 0x01);        // только акселерометр
    if (!ok) ESP_LOGW(TAG, "Accelerometer setup failed");
    return ok;
}

// Оси на плате: X — вправо по экрану, Y — вверх по экрану (если кубик стоит кнопками вверх,
// Y смотрит вверх и показывает +1g). Если на деле окажется иначе — поправить только здесь.
static int raw_orientation(float x, float y, float z)
{
    float m = sqrtf(x * x + y * y);
    if (m < 0.6f || fabsf(z) > 0.75f) return -1;       // лежит или трясут
    float ax = fabsf(x), ay = fabsf(y);
    if (ay > 1.7f * ax) return y > 0 ? 0 : 180;          // ближе 30° к оси — уверенно
    if (ax > 1.7f * ay) return x > 0 ? 90 : 270;
    return -1;                                           // наискосок — не меняем
}

bool imu_present(void) { return s_dev != NULL; }

int imu_orientation(void)
{
    static int cand = -1, cnt = 0, cur = -1, last_log = -2;
    if (!s_dev) return -1;
    uint8_t d[6];
    if (!rd(REG_AX_L, d, 6)) return cur;
    float x = (int16_t)(d[0] | d[1] << 8) / 16384.0f;
    float y = (int16_t)(d[2] | d[3] << 8) / 16384.0f;
    float z = (int16_t)(d[4] | d[5] << 8) / 16384.0f;
    int o = raw_orientation(x, y, z);
    if (o < 0) { cnt = 0; return cur; }
    if (o != cand) { cand = o; cnt = 1; }
    else if (cnt < 10) cnt++;
    if (cur < 0 || (cnt >= 2 && o != cur)) {             // первый раз — сразу, дальше — через ~1 с
        cur = o;
        if (last_log != cur) {
            last_log = cur;
            ESP_LOGI(TAG, "Position %d (x %d, y %d, z %d, 1 g = 100)", cur, (int)(x * 100), (int)(y * 100), (int)(z * 100));
        }
    }
    return cur;
}
