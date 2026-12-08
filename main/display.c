// Экран CO5300 (QSPI) + тач CST9220 через BSP Waveshare, но со своими буферами LVGL.
// Стандартный bsp_display_start() кладёт буферы в PSRAM, и драйвер SPI на каждую
// отрисовку выделял промежуточный буфер ~48 КБ во внутренней памяти — память кончалась,
// и Wi-Fi не мог запуститься (кубик уходил в перезагрузку).
#include "display.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#if __has_include("bsp/touch.h")
#include "bsp/touch.h"
#endif

static const char *TAG = "display";
static esp_lcd_panel_io_handle_t s_io;

static void rounder_event_cb(lv_event_t *e)
{
    lv_area_t *a = (lv_area_t *)lv_event_get_param(e);
    a->x1 = (a->x1 >> 1) << 1;
    a->y1 = (a->y1 >> 1) << 1;
    a->x2 = ((a->x2 >> 1) << 1) + 1;
    a->y2 = ((a->y2 >> 1) << 1) + 1;
}

// LVGL берёт память для объектов экрана из внешней PSRAM (её 8 МБ), а не из маленькой внутренней.
// Внутренняя нужна Wi-Fi, USB, SD-карте и Bluetooth. (CONFIG_LV_USE_CUSTOM_MALLOC=y)
void lv_mem_init(void) {}
void lv_mem_deinit(void) {}
lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes) { (void)mem; (void)bytes; return NULL; }
void lv_mem_remove_pool(lv_mem_pool_t pool) { (void)pool; }
void *lv_malloc_core(size_t size)
{
    return heap_caps_malloc_prefer(size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
void *lv_realloc_core(void *p, size_t new_size)
{
    return heap_caps_realloc_prefer(p, new_size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}
void lv_free_core(void *p) { heap_caps_free(p); }
void lv_mem_monitor_core(lv_mem_monitor_t *mon_p) { (void)mon_p; }
lv_result_t lv_mem_test_core(void) { return LV_RESULT_OK; }

static lv_display_t *register_display(esp_lcd_panel_handle_t panel, int buf_h)
{
    esp_lv_adapter_display_config_t disp_cfg = {
        .panel = panel,
        .panel_io = s_io,
        .profile = {
            .interface = ESP_LV_ADAPTER_PANEL_IF_OTHER,
            .rotation = ESP_LV_ADAPTER_ROTATE_0,
            .hor_res = BSP_LCD_H_RES,
            .ver_res = BSP_LCD_V_RES,
            .buffer_height = buf_h,
            .use_psram = false,
            .enable_ppa_accel = false,
            .require_double_buffer = true,
        },
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
    };
    return esp_lv_adapter_register_display(&disp_cfg);
}

lv_display_t *display_start(void)
{
    esp_lv_adapter_config_t acfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    if (esp_lv_adapter_init(&acfg) != ESP_OK) return NULL;

    const int BUF_H = 12;   // 480 x 12 x 2 байта = 11,5 КБ на буфер, два буфера (память нужна Wi-Fi и USB)
    const bsp_display_config_t dcfg = { .max_transfer_sz = BSP_LCD_H_RES * BUF_H * 2 };
    esp_lcd_panel_handle_t panel = NULL;
    if (bsp_display_new(&dcfg, &panel, &s_io) != ESP_OK || !panel) return NULL;

    lv_display_t *disp = register_display(panel, BUF_H);
    if (!disp) disp = register_display(panel, BUF_H / 2);   // мало памяти — буферы поменьше
    if (!disp) return NULL;
    lv_display_add_event_cb(disp, rounder_event_cb, LV_EVENT_INVALIDATE_AREA, NULL);

    bsp_display_cfg_t cfg = {
        .lv_adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG(),
        .rotation = ESP_LV_ADAPTER_ROTATE_0,
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
        .touch_flags = { .swap_xy = 1, .mirror_x = 0, .mirror_y = 1 },
    };
    esp_lcd_touch_handle_t tp = NULL;
    if (bsp_touch_new(&cfg, &tp) == ESP_OK && tp) {
        const esp_lv_adapter_touch_config_t tcfg = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, tp);
        if (!esp_lv_adapter_register_touch(&tcfg)) ESP_LOGW(TAG, "Touch not registered");
    } else {
        ESP_LOGW(TAG, "Touch not found");
    }

    display_brightness_set(100);
    if (esp_lv_adapter_start() != ESP_OK) return NULL;
    ESP_LOGI(TAG, "Display OK, free internal %u B, DMA largest block %u B",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    return disp;
}

void display_brightness_set(int pct)
{
    if (!s_io) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    uint8_t v = (uint8_t)(pct * 255 / 100);
    uint32_t cmd = (0x02u << 24) | (0x51u << 8);   // CO5300: яркость (команда 0x51)
    esp_lcd_panel_io_tx_param(s_io, (int)cmd, &v, 1);
}
