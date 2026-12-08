#include "buttons.h"
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "board.h"

#define POLL_MS        20
#define DEBOUNCE_MS    40
#define LONG_MS        2000
#define REPEAT_FIRST   600     // удержание: повторы (громкость на экране плеера)
#define REPEAT_MS      250

typedef struct {
    gpio_num_t gpio;
    bool active_high;
    bool pressed;
    bool long_sent;
    bool repeated;
    uint32_t stable_ms;   // сколько держится текущее «сырое» состояние
    uint32_t held_ms;     // сколько держится нажатие
    bool raw_prev;
} btn_t;

static btn_t s_btn[BTN_COUNT] = {
    [BTN_KEY]  = { .gpio = BOARD_BTN_KEY_GPIO,  .active_high = false },
    [BTN_PWR]  = { .gpio = BOARD_BTN_PWR_GPIO,  .active_high = true  },
    [BTN_BOOT] = { .gpio = BOARD_BTN_BOOT_GPIO, .active_high = false },
};
static btn_cb_t s_cb;

static void buttons_task(void *arg)
{
    while (1) {
        for (int i = 0; i < BTN_COUNT; i++) {
            btn_t *b = &s_btn[i];
            int lvl = gpio_get_level(b->gpio);
            bool raw = b->active_high ? (lvl == 1) : (lvl == 0);
            if (raw != b->raw_prev) {
                b->raw_prev = raw;
                b->stable_ms = 0;
            } else if (b->stable_ms < 10000) {
                b->stable_ms += POLL_MS;
            }
            if (b->stable_ms < DEBOUNCE_MS) continue;

            if (raw && !b->pressed) {               // нажали
                b->pressed = true;
                b->long_sent = false;
                b->repeated = false;
                b->held_ms = 0;
            } else if (raw && b->pressed) {         // держим
                b->held_ms += POLL_MS;
                if (b->held_ms >= REPEAT_FIRST && (b->held_ms - REPEAT_FIRST) % REPEAT_MS == 0) {
                    b->repeated = true;
                    if (s_cb) s_cb((btn_id_t)i, BTN_REPEAT);
                }
                if (!b->long_sent && b->held_ms >= LONG_MS) {
                    b->long_sent = true;
                    if (s_cb) s_cb((btn_id_t)i, BTN_LONG);
                }
            } else if (!raw && b->pressed) {        // отпустили
                b->pressed = false;
                if (!b->long_sent && s_cb) s_cb((btn_id_t)i, b->repeated ? BTN_RELEASE : BTN_SHORT);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

void buttons_start(btn_cb_t cb)
{
    s_cb = cb;
    // Подтяжки на плате уже есть (10K), внутренние не включаем
    for (int i = 0; i < BTN_COUNT; i++) {
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << s_btn[i].gpio,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&io);
        int lvl = gpio_get_level(s_btn[i].gpio);
        s_btn[i].raw_prev = s_btn[i].active_high ? (lvl == 1) : (lvl == 0);
        // Если кнопка зажата при старте — не считаем это нажатием, пока не отпустят
        s_btn[i].pressed = s_btn[i].raw_prev;
        s_btn[i].long_sent = true;
        s_btn[i].stable_ms = 10000;
    }
    xTaskCreate(buttons_task, "buttons", 3072, NULL, 5, NULL);
}
