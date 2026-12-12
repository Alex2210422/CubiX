// Работа с AXP2101 через библиотеку XPowersLib (Lewis He, MIT).
// Настройки зарядки взяты из официального примера Waveshare 01_AXP2101 для этой платы.
#include "nvs.h"
#include "pmu.h"
#include <string.h>
#include <stdlib.h>
#include "esp_log.h"
#include "driver/i2c_master.h"
#include "bsp/esp-bsp.h"
#include "board.h"
#include "app_state.h"

#define XPOWERS_CHIP_AXP2101
#include "XPowersLib.h"

static const char *TAG = "pmu";
static XPowersPMU s_pmu;
static i2c_master_dev_handle_t s_dev = NULL;
static bool s_ok = false;

static int pmu_read(uint8_t addr, uint8_t reg, uint8_t *data, uint8_t len)
{
    (void)addr;
    return i2c_master_transmit_receive(s_dev, &reg, 1, data, len, 100) == ESP_OK ? 0 : -1;
}

static int pmu_write(uint8_t addr, uint8_t reg, uint8_t *data, uint8_t len)
{
    (void)addr;
    uint8_t buf[16];
    if (len + 1 > (int)sizeof(buf)) return -1;
    buf[0] = reg;
    memcpy(&buf[1], data, len);
    return i2c_master_transmit(s_dev, buf, len + 1, 100) == ESP_OK ? 0 : -1;
}

// Предел заряда: батарея почти всегда на кабеле — 80 % (4,0 В) сильно продлевает ей жизнь
static int s_lim = 80;

static void lim_load(void)
{
    nvs_handle_t h;
    if (nvs_open("pmu", NVS_READONLY, &h) != ESP_OK) return;
    uint8_t v;
    if (nvs_get_u8(h, "lim", &v) == ESP_OK && (v == 80 || v == 90 || v == 100)) s_lim = v;
    nvs_close(h);
}

static void lim_apply(void)
{
    s_pmu.setChargeTargetVoltage(s_lim >= 100 ? XPOWERS_AXP2101_CHG_VOL_4V2
                               : s_lim >= 90 ? XPOWERS_AXP2101_CHG_VOL_4V1 : XPOWERS_AXP2101_CHG_VOL_4V);
}

extern "C" int pmu_charge_limit(void) { return s_lim; }

extern "C" bool pmu_set_charge_limit(int pct)
{
    if (pct != 80 && pct != 90 && pct != 100) return false;
    s_lim = pct;
    nvs_handle_t h;
    if (nvs_open("pmu", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "lim", (uint8_t)pct);
        nvs_commit(h);
        nvs_close(h);
    }
    if (s_ok) lim_apply();
    ESP_LOGI(TAG, "Charge limit %d%%", pct);
    return true;
}

esp_err_t pmu_init(void)
{
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (!bus) return ESP_FAIL;

    i2c_device_config_t cfg = {};
    cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    cfg.device_address = BOARD_AXP2101_ADDR;
    cfg.scl_speed_hz = 400000;
    esp_err_t err = i2c_master_bus_add_device(bus, &cfg, &s_dev);
    if (err != ESP_OK) return err;

    if (!s_pmu.begin(BOARD_AXP2101_ADDR, pmu_read, pmu_write)) {
        ESP_LOGE(TAG, "AXP2101 не отвечает");
        return ESP_FAIL;
    }

    // Измерения напряжений
    s_pmu.enableVbusVoltageMeasure();
    s_pmu.enableBattVoltageMeasure();
    s_pmu.enableSystemVoltageMeasure();
    s_pmu.enableTemperatureMeasure();
    s_pmu.enableBattDetection();
    // На плате нет датчика температуры батареи (TS) — без этого зарядка работает неправильно
    s_pmu.disableTSPinMeasure();

    // Зарядка: батарея маленькая (EEMB 320 мА·ч, запасная) — 100 мА, около 0.3C, бережно
    s_pmu.setPrechargeCurr(XPOWERS_AXP2101_PRECHARGE_50MA);
    s_pmu.setChargerConstantCurr(XPOWERS_AXP2101_CHG_CUR_100MA);
    s_pmu.setChargerTerminationCurr(XPOWERS_AXP2101_CHG_ITERM_25MA);
    lim_load();
    lim_apply();

    // Долгое удержание PWR (6 с) — выключение питания
    s_pmu.setPowerKeyPressOffTime(XPOWERS_POWEROFF_6S);

    s_pmu.disableIRQ(XPOWERS_AXP2101_ALL_IRQ);
    s_pmu.clearIrqStatus();

    s_ok = true;
    app_state_lock()->pmu_ok = true;
    app_state_unlock();
    ESP_LOGI(TAG, "AXP2101 OK, батарея: %s", s_pmu.isBatteryConnect() ? "есть" : "нет");
    pmu_poll();
    return ESP_OK;
}

static float s_die;
float pmu_die_temp(void) { return s_die; }

void pmu_poll(void)
{
    if (!s_ok) return;
    bool present = s_pmu.isBatteryConnect();
    bool charging = s_pmu.isCharging();
    s_die = s_pmu.getTemperature();
    bool usb = s_pmu.isVbusIn();
    int mv = present ? s_pmu.getBattVoltage() : 0;
    int pct = present ? s_pmu.getBatteryPercent() : -1;

    app_state_t *st = app_state_lock();
    st->batt_present = present;
    st->charging = charging;
    st->usb_power = usb;
    st->batt_mv = mv;
    st->batt_percent = pct;
    app_state_unlock();
}

extern "C" void pmu_power_off(void)
{
    s_pmu.shutdown();
}
