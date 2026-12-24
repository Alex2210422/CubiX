#pragma once
#include "views.h"
void screen_init(void);
void screen_show(const view_model_t *m, bool full);      // full — полное обновление (убирает следы прошлых картинок)
