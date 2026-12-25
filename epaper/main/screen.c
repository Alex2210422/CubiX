// LVGL рисует кадр в память, здесь он превращается в чёрно-белый и уходит на e-Paper.
// Всё вызывается из одной задачи (app_main).
#include "screen.h"
#include "lvgl.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "board.h"
#include "epd.h"
#include "app_state.h"

static lv_display_t *s_disp;
static uint8_t s_mono[EPD_BUF_LEN];
static int s_rot;                         // поворот по часовой, по 90°; экран квадратный, поэтому вёрстка та же

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    const uint16_t *p = (const uint16_t *)px;
    for (int y = a->y1; y <= a->y2; y++) {
        for (int x = a->x1; x <= a->x2; x++, p++) {
            // яркость RGB565 (0..252), порог посередине
            int lum = (((*p >> 11) << 3) * 3 + ((*p >> 5 & 0x3F) << 2) * 6 + ((*p & 0x1F) << 3)) / 10;
            int px_x = x, px_y = y;
            switch (s_rot) {
            case 1: px_x = EPD_W - 1 - y; px_y = x; break;
            case 2: px_x = EPD_W - 1 - x; px_y = EPD_H - 1 - y; break;
            case 3: px_x = y; px_y = EPD_H - 1 - x; break;
            }
            uint8_t bit = 0x80 >> (px_x & 7);
            uint8_t *o = &s_mono[px_y * (EPD_W / 8) + (px_x >> 3)];
            if (lum >= 128) *o |= bit;
            else *o &= ~bit;
        }
    }
    lv_display_flush_ready(d);
}

void screen_init(void)
{
    epd_init();
    lv_init();
    lv_tick_set_cb(app_millis);
    size_t sz = EPD_W * EPD_H * 2;
    void *buf = heap_caps_aligned_alloc(64, sz, MALLOC_CAP_SPIRAM);
    if (!buf) buf = heap_caps_aligned_alloc(64, sz, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) { ESP_LOGE("screen", "No memory for the frame"); return; }
    s_disp = lv_display_create(EPD_W, EPD_H);
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(s_disp, flush);
    lv_display_set_buffers(s_disp, buf, NULL, sz, LV_DISPLAY_RENDER_MODE_FULL);
}

void screen_show(const view_model_t *m, bool full)
{
    if (!s_disp) return;
    s_rot = m->rot;
    views_draw(m);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(s_disp);
    epd_show(s_mono, full);
}
