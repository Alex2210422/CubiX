// Что нарисовано на экране (LVGL, без привязки к железу)
#pragma once

typedef enum { VIEW_START, VIEW_SETUP, VIEW_READY, VIEW_UPDATING } view_t;

typedef struct {
    view_t view;
    char ssid[33];       // VIEW_START: к какой сети подключаемся; VIEW_SETUP: имя точки доступа
    char pass[65];       // VIEW_SETUP
    char ip[16];         // VIEW_READY
    char version[32];
} view_model_t;

void views_draw(const view_model_t *m);
