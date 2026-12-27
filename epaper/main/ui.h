// Что показывать на экране, кнопки, галочка «файл получен»
#pragma once
#include <stdbool.h>
#include "buttons.h"
#include "views.h"

void ui_start(void);
void ui_poll(void);                                      // из главного цикла, раз в 50 мс
void ui_button(btn_id_t id, btn_press_t press);
void ui_battery_empty(void);                             // показать «Battery empty» и выключиться; вернётся, если есть USB
void ui_file_received(void);                             // можно звать из любой задачи
bool ui_test_sound(const char *name);                    // кнопка ▶ на странице
