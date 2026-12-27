#include "buttons.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "board.h"

#define POLL_MS     20
#define DEBOUNCE    2          // столько одинаковых замеров подряд
#define LONG_MS     1500
#define VLONG_MS    10000
#define SERIES_MS   700        // между быстрыми нажатиями не больше

static btn_cb_t s_cb;

static void buttons_task(void *arg)
{
    static const gpio_num_t PIN[BTN_COUNT] = { PIN_BOOT, PIN_PWR };
    int same[BTN_COUNT] = { 0 }, held[BTN_COUNT] = { 0 }, idle[BTN_COUNT] = { 0 }, series[BTN_COUNT] = { 0 };
    bool raw[BTN_COUNT] = { false }, down[BTN_COUNT] = { false };
    // кнопкой PWR плату и включают: пока её не отпустили первый раз, это не нажатие
    bool ignore[BTN_COUNT];
    for (int i = 0; i < BTN_COUNT; i++) ignore[i] = gpio_get_level(PIN[i]) == 0;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        for (int i = 0; i < BTN_COUNT; i++) {
            if (!down[i] && series[i] && (idle[i] += POLL_MS) > SERIES_MS) series[i] = 0;
            bool now = gpio_get_level(PIN[i]) == 0;
            same[i] = now == raw[i] ? same[i] + 1 : 0;
            raw[i] = now;
            if (same[i] < DEBOUNCE) continue;
            if (ignore[i]) { if (!now) ignore[i] = false; continue; }
            if (now) {
                if (!down[i]) { down[i] = true; held[i] = 0; s_cb(i, PRESS_DOWN); }
                held[i] += POLL_MS;
                if (held[i] >= LONG_MS && held[i] < LONG_MS + POLL_MS) s_cb(i, PRESS_LONG);
                if (held[i] >= VLONG_MS && held[i] < VLONG_MS + POLL_MS) s_cb(i, PRESS_10S);
            } else if (down[i]) {
                down[i] = false;
                idle[i] = 0;
                if (held[i] >= LONG_MS) { series[i] = 0; continue; }
                if (++series[i] == 5) { series[i] = 0; s_cb(i, PRESS_X5); } else s_cb(i, PRESS_SHORT);
            }
        }
    }
}

void buttons_start(btn_cb_t cb)
{
    s_cb = cb;
    xTaskCreate(buttons_task, "buttons", 4096, NULL, 5, NULL);
}
