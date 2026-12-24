// Что показывать на экране, кнопки, галочка «файл получен»
#pragma once
#include <stdbool.h>
#include "buttons.h"

void ui_start(void);
void ui_poll(void);                                      // из главного цикла, раз в 50 мс
void ui_button(btn_id_t id, bool long_press);
void ui_file_received(void);                             // можно звать из любой задачи
bool ui_test_sound(const char *name);                    // кнопка ▶ на странице
