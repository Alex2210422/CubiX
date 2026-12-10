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
#include "lvgl_private.h"       // flush_cb дисплея и read_cb тача — чтобы встать перед ними (поворот)
#include <string.h>
#if __has_include("bsp/touch.h")
#include "bsp/touch.h"
#endif

static const char *TAG = "display";
static esp_lcd_panel_io_handle_t s_io;
static lv_display_t *s_disp;
static lv_indev_t *s_touch;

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
    s_disp = disp;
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
        s_touch = esp_lv_adapter_register_touch(&tcfg);
        if (!s_touch) ESP_LOGW(TAG, "Touch not registered");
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

// ---------- Поворот экрана (по акселерометру) ----------
// LVGL рисует как обычно (0°). Перед отправкой полосы на экран мы поворачиваем её пиксели
// и координаты, а точку касания поворачиваем обратно. Буферы те же (внутренняя память не нужна),
// временный — во внешней PSRAM. Экран квадратный, поэтому разрешение не меняется.
static int s_rot;                         // 0, 90, 180, 270: картинка повёрнута на столько по часовой
static lv_display_flush_cb_t s_orig_flush;
static lv_indev_read_cb_t s_orig_read;
static uint16_t *s_tmp;
static size_t s_tmp_n;

// логическая точка (x, y) -> точка на матрице
static inline void rot_pt(int r, int32_t x, int32_t y, int32_t *px, int32_t *py)
{
    const int32_t W = BSP_LCD_H_RES - 1;
    switch (r) {
    case 90:  *px = W - y; *py = x; break;
    case 180: *px = W - x; *py = W - y; break;
    case 270: *px = y; *py = W - x; break;
    default:  *px = x; *py = y; break;
    }
}

static void rot_flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    int r = s_rot;
    int32_t w = lv_area_get_width(area), h = lv_area_get_height(area);
    size_t n = (size_t)w * h;
    if (r == 0 || lv_color_format_get_size(lv_display_get_color_format(disp)) != 2 ||
        lv_draw_buf_width_to_stride(w, lv_display_get_color_format(disp)) != (uint32_t)w * 2) {
        s_orig_flush(disp, area, px);
        return;
    }
    int32_t ax, ay, bx, by;
    rot_pt(r, area->x1, area->y1, &ax, &ay);
    rot_pt(r, area->x2, area->y2, &bx, &by);
    lv_area_t a = { LV_MIN(ax, bx), LV_MIN(ay, by), LV_MAX(ax, bx), LV_MAX(ay, by) };
    uint16_t *src = (uint16_t *)px;
    if (r == 180) {                       // разворот на месте: просто задом наперёд
        for (size_t i = 0, j = n - 1; i < j; i++, j--) { uint16_t t = src[i]; src[i] = src[j]; src[j] = t; }
    } else {
        if (n > s_tmp_n) {
            uint16_t *nb = heap_caps_realloc(s_tmp, n * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!nb) { s_orig_flush(disp, area, px); return; }
            s_tmp = nb; s_tmp_n = n;
        }
        int32_t dw = h;                   // ширина повёрнутой полосы
        for (int32_t y = 0; y < h; y++) {
            const uint16_t *row = src + (size_t)y * w;
            for (int32_t x = 0; x < w; x++) {
                int32_t dx, dy;
                if (r == 90) { dx = h - 1 - y; dy = x; }      // как rot_pt, внутри полосы
                else         { dx = y;         dy = w - 1 - x; }
                s_tmp[(size_t)dy * dw + dx] = row[x];
            }
        }
        memcpy(src, s_tmp, n * 2);
        // Адаптер «уплотняет» строки по шагу (stride) из заголовка буфера LVGL. Полоса стала
        // узкой и высокой — шаг тоже надо поменять, иначе строки перемешаются (мусор набок, сборка 163).
        lv_draw_buf_t *db = disp->buf_act;
        if (db) {
            lv_image_header_t keep = db->header;
            db->header.w = h;
            db->header.h = w;
            db->header.stride = (uint32_t)h * 2;
            s_orig_flush(disp, &a, px);
            db->header = keep;
            return;
        }
    }
    s_orig_flush(disp, &a, px);
}

static void rot_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    s_orig_read(indev, data);
    int r = s_rot;
    if (r == 0) return;
    const int32_t W = BSP_LCD_H_RES - 1;
    int32_t px = data->point.x, py = data->point.y;
    switch (r) {                          // обратно к rot_pt: матрица -> логическая точка
    case 90:  data->point.x = py;     data->point.y = W - px; break;
    case 180: data->point.x = W - px; data->point.y = W - py; break;
    case 270: data->point.x = W - py; data->point.y = px;     break;
    }
}

int display_rotation(void) { return s_rot; }

void display_set_rotation(int deg)
{
    if (!s_disp) return;
    if (deg != 90 && deg != 180 && deg != 270) deg = 0;
    // встаём перед отрисовкой и тачем (один раз; адаптер мог назначить свои позже, чем мы запустились)
    if (s_disp->flush_cb != rot_flush) {
        if (!s_disp->flush_cb) return;
        s_orig_flush = s_disp->flush_cb;
        s_disp->flush_cb = rot_flush;
    }
    if (s_touch && s_touch->read_cb && s_touch->read_cb != rot_read) {
        s_orig_read = s_touch->read_cb;
        s_touch->read_cb = rot_read;
    }
    if (deg == s_rot) return;
    s_rot = deg;
    ESP_LOGI(TAG, "Screen rotated to %d", deg);
    lv_obj_invalidate(lv_screen_active());
    lv_obj_invalidate(lv_layer_top());
    lv_obj_invalidate(lv_layer_sys());
}
