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
    VIEW_ETA,          // следующий порт и ETA
    VIEW_EMPTY,        // аккумулятор разряжен, плата выключилась
} view_t;

// Вид часов (номера хранятся в настройках — не менять)
typedef enum { FACE_CLASSIC, FACE_BIG, FACE_PIXEL, FACE_MONTH, FACE_TEMP, FACE_COUNT } face_t;

typedef struct {
    view_t view;
    bool inv;            // светлое на чёрном
    int  rot;            // поворот картинки по часовой: 0..3 — по 90° (делает screen.c)
    char port[28];       // VIEW_ETA; пусто — ещё не задано
    char eta[17];        // VIEW_ETA: «2026-12-28T06:00»
    int  sty;            // VIEW_ETA: что крупно, как eta_t.sty
    bool pil;            // VIEW_ETA: ETA на лоцманскую станцию
    int  bat;            // VIEW_ETA: заряд в процентах, 0 — не показывать
    char ssid[33];       // VIEW_START: к какой сети подключаемся; VIEW_SETUP: имя точки доступа
    char pass[65];       // VIEW_SETUP
    char ip[16];         // VIEW_READY
    char note[32];       // VIEW_START, VIEW_READY, VIEW_ETA: нижняя строка
    int  hour, min;      // VIEW_CLOCK
    int  year, mon, mday, wday;   // VIEW_CLOCK и VIEW_CALENDAR (mon 0..11, wday 0 = вс)
    int  face;           // VIEW_CLOCK: face_t
    bool env;            // VIEW_CLOCK: датчик есть
    float temp;
    int  hum;
} view_model_t;

void views_draw(const view_model_t *m);
