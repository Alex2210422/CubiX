#include "clock.h"
#include <string.h>
#include <sys/time.h>
#include "esp_log.h"
#include "nvs.h"
#include "driver/i2c_master.h"
#include "board.h"

static const char *TAG = "clock";
#define NVS_NS     "clock"
#define PCF_ADDR   0x51
#define VALID_FROM 1735689600   // 1 января 2025: всё, что раньше, считаем «время не задано»

static i2c_master_dev_handle_t s_rtc = NULL;
static int s_tz_min = 0;
static int s_cube_tz = INT32_MIN;            // пояс, который был на кубике в прошлый раз (NVS clock/ctz)
static volatile bool s_sure = false;         // время из интернета или поставлено кнопкой: кубика не слушаем

static int bcd2bin(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); }
static uint8_t bin2bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

static void rtc_write(time_t t)
{
    if (!s_rtc) return;
    struct tm u;
    gmtime_r(&t, &u);
    uint8_t b[8] = { 0x04,                                   // с регистра секунд
                     bin2bcd(u.tm_sec), bin2bcd(u.tm_min), bin2bcd(u.tm_hour),
                     bin2bcd(u.tm_mday), (uint8_t)u.tm_wday, bin2bcd(u.tm_mon + 1),
                     bin2bcd(u.tm_year - 100) };
    if (i2c_master_transmit(s_rtc, b, sizeof(b), 100) != ESP_OK) ESP_LOGW(TAG, "PCF85063: write failed");
}

static void rtc_read_to_system(void)
{
    if (!s_rtc) return;
    uint8_t reg = 0x04, d[7];
    if (i2c_master_transmit_receive(s_rtc, &reg, 1, d, 7, 100) != ESP_OK) {
        ESP_LOGW(TAG, "PCF85063 not responding");
        return;
    }
    if (d[0] & 0x80) {          // флаг OS: часы останавливались (не было питания)
        ESP_LOGW(TAG, "PCF85063: time lost, waiting for phone or internet");
        return;
    }
    struct tm u = { 0 };
    u.tm_sec = bcd2bin(d[0] & 0x7F);
    u.tm_min = bcd2bin(d[1] & 0x7F);
    u.tm_hour = bcd2bin(d[2] & 0x3F);
    u.tm_mday = bcd2bin(d[3] & 0x3F);
    u.tm_mon = bcd2bin(d[5] & 0x1F) - 1;
    u.tm_year = bcd2bin(d[6]) + 100;
    setenv("TZ", "UTC0", 1);
    tzset();
    time_t t = mktime(&u);
    if (t < VALID_FROM) return;
    struct timeval tv = { .tv_sec = t };
    settimeofday(&tv, NULL);
    ESP_LOGI(TAG, "Time restored from PCF85063");
}

void clock_init(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        int32_t v = 0;
        if (nvs_get_i32(h, "tz", &v) == ESP_OK) s_tz_min = v;
        if (nvs_get_i32(h, "ctz", &v) == ESP_OK) s_cube_tz = v;
        nvs_close(h);
    }
    i2c_device_config_t cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = PCF_ADDR, .scl_speed_hz = 400000 };
    if (i2c_master_bus_add_device(board_i2c(), &cfg, &s_rtc) != ESP_OK) s_rtc = NULL;
    rtc_read_to_system();
}

bool clock_local(struct tm *out)
{
    time_t t = time(NULL);
    if (t < VALID_FROM) return false;
    t += (time_t)s_tz_min * 60;
    gmtime_r(&t, out);
    return true;
}

int clock_tz_min(void) { return s_tz_min; }

void clock_set(int64_t epoch_s, bool set_time, int tz_min, bool set_tz)
{
    if (set_tz && tz_min >= -12 * 60 && tz_min <= 14 * 60) {
        s_tz_min = tz_min;
        nvs_handle_t h;
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_i32(h, "tz", tz_min);
            nvs_commit(h);
            nvs_close(h);
        }
    }
    if (set_time && epoch_s >= VALID_FROM) {
        struct timeval tv = { .tv_sec = (time_t)epoch_s };
        settimeofday(&tv, NULL);
        rtc_write((time_t)epoch_s);
        s_sure = true;
    }
}

void clock_auto_set(void) { s_sure = false; }

// Батареи на плате может не быть, тогда без питания часы сбиваются. Кубик — главный источник, если нет интернета.
void clock_from_cube(int64_t epoch_s, int tz_min)
{
    if (epoch_s < VALID_FROM) return;
    if (tz_min != s_cube_tz) {                // пояс сменили на кубике — меняем и тут; сменили здесь — кубик не перебивает
        s_cube_tz = tz_min;
        clock_set(0, false, tz_min, true);
        nvs_handle_t h;
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_i32(h, "ctz", tz_min);
            nvs_commit(h);
            nvs_close(h);
        }
    }
    int64_t d = epoch_s - (int64_t)time(NULL);
    if (s_sure || (d >= -2 && d <= 2)) return;
    clock_set(epoch_s, true, 0, false);
    s_sure = false;
    ESP_LOGI(TAG, "Time taken from CubiX");
}

void clock_sntp_synced(void)
{
    rtc_write(time(NULL));
    s_sure = true;
}
