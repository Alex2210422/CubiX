// Кнопки BOOT и PWR: короткое нажатие и удержание
#pragma once
#include <stdbool.h>

typedef enum { BTN_BOOT = 0, BTN_PWR, BTN_COUNT } btn_id_t;
typedef enum { PRESS_DOWN, PRESS_SHORT, PRESS_LONG } btn_press_t;    // DOWN — только что нажали; дальше SHORT, когда отпустят, или LONG
typedef void (*btn_cb_t)(btn_id_t id, btn_press_t press);      // вызывается из задачи кнопок

void buttons_start(btn_cb_t cb);
