// Последовательности команд и таблица формы сигнала — из официального примера Waveshare
// (02_Example/ESP-IDF/V2/10_LVGL_V9_Test/components/epaper_driver_bsp).
#include "epd.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "board.h"

static const char *TAG = "epd";
static spi_device_handle_t s_spi;
static uint8_t *s_dma;
static uint8_t s_prev[EPD_BUF_LEN];        // картинка, которая сейчас на экране
static bool s_shown;

static const uint8_t WF_FULL[159] = {
    0x80, 0x48, 0x40, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x40, 0x48, 0x80, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x80, 0x48, 0x40, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x40, 0x48, 0x80, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0xA, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x8, 0x1, 0x0, 0x8, 0x1, 0x0, 0x2,
    0xA, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x0, 0x0, 0x0,
    0x22, 0x17, 0x41, 0x0, 0x32, 0x20
};

// Высокий уровень BUSY = экран занят. Без ответа не зависаем: Wi-Fi и обновление важнее картинки.
static bool wait_ready(void)
{
    for (int i = 0; i < 1000; i++) {
        if (gpio_get_level(PIN_EPD_BUSY) == 0) return true;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGE(TAG, "Display stays busy");
    return false;
}

static void send(bool data, const uint8_t *buf, size_t len)
{
    spi_transaction_t t = { .length = len * 8, .tx_buffer = buf };
    gpio_set_level(PIN_EPD_DC, data);
    gpio_set_level(PIN_EPD_CS, 0);
    esp_err_t err = spi_device_polling_transmit(s_spi, &t);
    gpio_set_level(PIN_EPD_CS, 1);
    if (err != ESP_OK) ESP_LOGE(TAG, "SPI: %s", esp_err_to_name(err));
}

static void cmd(uint8_t c) { send(false, &c, 1); }
static void dat(uint8_t d) { send(true, &d, 1); }

static void block(uint8_t c, const uint8_t *buf, size_t len)
{
    memcpy(s_dma, buf, len);             // SPI читает только из внутренней памяти с DMA
    cmd(c);
    send(true, s_dma, len);
}

// Частичное обновление: меняются только отличающиеся точки, без мигания всего экрана
static const uint8_t WF_PART[159] = {
    0x0, 0x40, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x80, 0x80, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x40, 0x40, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x80, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0xF, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0,
    0x1, 0x1, 0x0, 0x0, 0x0, 0x0, 0x0,
    [74 ... 143] = 0x0,
    0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x0, 0x0, 0x0,
    0x02, 0x17, 0x41, 0xB0, 0x32, 0x28
};

static bool lut(const uint8_t *wf)
{
    block(0x32, wf, 153);
    if (!wait_ready()) return false;
    cmd(0x3F); dat(wf[153]);
    cmd(0x03); dat(wf[154]);
    cmd(0x04); dat(wf[155]); dat(wf[156]); dat(wf[157]);
    cmd(0x2C); dat(wf[158]);
    return true;
}

static void cursor(void)
{
    cmd(0x4E); dat(0);
    cmd(0x4F); dat(EPD_H - 1); dat(0);
}

static bool panel_wake(void)
{
    gpio_set_level(PIN_EPD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_EPD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PIN_EPD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    if (!wait_ready()) return false;
    cmd(0x12);                                          // программный сброс
    vTaskDelay(pdMS_TO_TICKS(10));
    if (!wait_ready()) return false;

    cmd(0x01); dat(0xC7); dat(0x00); dat(0x01);         // 200 строк
    cmd(0x11); dat(0x01);                               // X вправо, Y от 199 к 0
    cmd(0x44); dat(0); dat((EPD_W - 1) >> 3);
    cmd(0x45); dat(EPD_H - 1); dat(0); dat(0); dat(0);
    cmd(0x18); dat(0x80);                               // встроенный датчик температуры
    return true;
}

void epd_init(void)
{
    gpio_config_t out = {
        .pin_bit_mask = 1ULL << PIN_EPD_RST | 1ULL << PIN_EPD_DC | 1ULL << PIN_EPD_CS | 1ULL << PIN_EPD_PWR,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config_t in = { .pin_bit_mask = 1ULL << PIN_EPD_BUSY, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&out);
    gpio_config(&in);
    gpio_set_level(PIN_EPD_CS, 1);
    gpio_set_level(PIN_EPD_RST, 1);
    gpio_set_level(PIN_EPD_PWR, 0);
    vTaskDelay(pdMS_TO_TICKS(100));

    s_dma = heap_caps_malloc(EPD_BUF_LEN, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    spi_bus_config_t bus = {
        .mosi_io_num = PIN_EPD_MOSI, .miso_io_num = -1, .sclk_io_num = PIN_EPD_SCK,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = EPD_BUF_LEN,
    };
    spi_device_interface_config_t dev = { .clock_speed_hz = 10 * 1000 * 1000, .mode = 0, .spics_io_num = -1, .queue_size = 1 };
    esp_err_t err = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err == ESP_OK) err = spi_bus_add_device(SPI2_HOST, &dev, &s_spi);
    if (err != ESP_OK) { ESP_LOGE(TAG, "Init: %s", esp_err_to_name(err)); s_spi = NULL; }
}

static void refresh(uint8_t mode)
{
    cmd(0x22); dat(mode); cmd(0x20);
    // глубокий сон: картинка остаётся, экран не под напряжением. Кадр держим у себя (s_prev),
    // поэтому память контроллера после сна не нужна
    if (wait_ready()) { cmd(0x10); dat(0x01); }
}

static void show_full(const uint8_t *img)
{
    cmd(0x3C); dat(0x01);                               // рамка
    cmd(0x22); dat(0xB1); cmd(0x20);
    if (!wait_ready() || !lut(WF_FULL)) return;
    cursor();
    block(0x24, img, EPD_BUF_LEN);
    cursor();
    block(0x26, img, EPD_BUF_LEN);
    refresh(0xC7);
}

static void show_part(const uint8_t *img)
{
    if (!lut(WF_PART)) return;
    static const uint8_t opt[10] = { 0, 0, 0, 0, 0, 0x40, 0, 0, 0, 0 };
    block(0x37, opt, sizeof(opt));
    cmd(0x3C); dat(0x80);
    cmd(0x22); dat(0xC0); cmd(0x20);
    if (!wait_ready()) return;
    cursor();
    block(0x26, s_prev, EPD_BUF_LEN);                   // что на экране сейчас
    cursor();
    block(0x24, img, EPD_BUF_LEN);                      // что должно стать
    refresh(0xCF);
}

void epd_show(const uint8_t *img, bool full)
{
    if (!s_spi || !s_dma) return;
    if (!full && s_shown && memcmp(img, s_prev, EPD_BUF_LEN) == 0) return;
    if (!panel_wake()) return;
    if (full || !s_shown) show_full(img);
    else show_part(img);
    memcpy(s_prev, img, EPD_BUF_LEN);
    s_shown = true;
}
