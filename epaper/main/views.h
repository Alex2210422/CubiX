// Что нарисовано на экране (LVGL, без привязки к железу)
#pragma once
#include <stdbool.h>

typedef enum {
    VIEW_START,        // только включились
    VIEW_SETUP,        // своя точка доступа: QR для входа
    VIEW_READY,        // QR-код и адрес страницы
    VIEW_UPDATING,     // ставится прошивка
    VIEW_CLOCK,        // главный экран
    VIEW_CALENDAR,     // текущий месяц
    VIEW_CHECK,        // «файл получен»: только галочка
} view_t;

typedef struct {
    view_t view;
    bool inv;            // светлое на чёрном
    char ssid[33];       // VIEW_START: к какой сети подключаемся; VIEW_SETUP: имя точки доступа
    char pass[65];       // VIEW_SETUP
    char ip[16];         // VIEW_READY
    char note[32];       // VIEW_START и VIEW_READY: нижняя строка
    int  hour, min;      // VIEW_CLOCK
    int  year, mon, mday, wday;   // VIEW_CLOCK и VIEW_CALENDAR (mon 0..11, wday 0 = вс)
    char env[24];        // VIEW_CLOCK: температура и влажность, пусто — датчика нет
} view_model_t;

void views_draw(const view_model_t *m);
