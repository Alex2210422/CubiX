#include "board.h"
#include "driver/rtc_io.h"
#include "esp_log.h"

static i2c_master_bus_handle_t s_bus;

static void out(gpio_num_t pin, int level)
{
    gpio_config_t c = { .pin_bit_mask = 1ULL << pin, .mode = GPIO_MODE_OUTPUT };
    gpio_set_level(pin, level);
    gpio_config(&c);
    gpio_set_level(pin, level);
}

void board_init(void)
{
    out(PIN_VBAT_HOLD, 1);        // держать питание от аккумулятора, когда отпустили кнопку PWR
    rtc_gpio_hold_dis(PIN_VBAT_HOLD);   // после сна (nap.c) вывод ещё заперт в «1»
    out(PIN_AUDIO_PWR, 0);        // кодек висит на общей шине I2C: без питания он может её прижать
    out(PIN_PA, 0);
    out(PIN_LED, 1);
    gpio_config_t in = {
        .pin_bit_mask = 1ULL << PIN_BOOT | 1ULL << PIN_PWR, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&in);

    i2c_master_bus_config_t bus = {
        .i2c_port = I2C_NUM_0, .sda_io_num = PIN_I2C_SDA, .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus, &s_bus);
    if (err != ESP_OK) { s_bus = NULL; ESP_LOGE("board", "I2C: %s", esp_err_to_name(err)); }
}

i2c_master_bus_handle_t board_i2c(void) { return s_bus; }
