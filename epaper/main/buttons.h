// Кнопки BOOT и PWR: короткое нажатие и удержание
#pragma once
#include <stdbool.h>

typedef enum { BTN_BOOT = 0, BTN_PWR, BTN_COUNT } btn_id_t;
typedef enum { PRESS_DOWN, PRESS_SHORT, PRESS_LONG, PRESS_10S, PRESS_X5 } btn_press_t;     // 1,5 с и 10 с приходят, пока кнопку ещё держат;
                                              // X5 — пятое быстрое нажатие подряд (первые четыре приходят как SHORT)
                                              // DOWN — только что нажали, приходит всегда первым
typedef void (*btn_cb_t)(btn_id_t id, btn_press_t press);      // вызывается из задачи кнопок

void buttons_start(btn_cb_t cb);
