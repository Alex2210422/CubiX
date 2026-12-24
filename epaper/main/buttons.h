// Кнопки BOOT и PWR: короткое нажатие и удержание
#pragma once
#include <stdbool.h>

typedef enum { BTN_BOOT = 0, BTN_PWR, BTN_COUNT } btn_id_t;
typedef void (*btn_cb_t)(btn_id_t id, bool long_press);      // вызывается из задачи кнопок

void buttons_start(btn_cb_t cb);
