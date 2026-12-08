// Три кнопки сверху кубика: KEY(+), PWR (средняя), BOOT.
#pragma once
#include <stdint.h>

typedef enum { BTN_KEY = 0, BTN_PWR, BTN_BOOT, BTN_COUNT } btn_id_t;
// BTN_REPEAT — каждые 250 мс, пока держат (после 0,6 с); BTN_RELEASE — отпустили после повторов
typedef enum { BTN_SHORT = 0, BTN_LONG, BTN_REPEAT, BTN_RELEASE } btn_event_t;

typedef void (*btn_cb_t)(btn_id_t id, btn_event_t ev);

// Запустить опрос кнопок (отдельная задача, каждые 20 мс)
void buttons_start(btn_cb_t cb);
