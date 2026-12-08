// Экран. Все функции, кроме ui_screen_get/set, вызывать под блокировкой bsp_display_lock().
#pragma once
#include <stdbool.h>

#define UI_FACE_COUNT 3      // 0 — в стиле iOS, 1 — минимум, 2 — перекидные цифры

void ui_init(void);
void ui_update(void);        // раз в полсекунды
void ui_toggle_qr(void);     // показать/спрятать QR-код (долгое нажатие на экран или KEY)
void ui_toggle_screen(void); // погасить/зажечь экран
void ui_wake(void);          // разбудить приглушённый экран
bool ui_is_awake(void);
bool ui_player_open(void);   // открыт экран плеера (KEY/BOOT — громкость)      // экран светится нормально (не погашен и не приглушён)

// Настройки экрана (сохраняются в памяти). dim_s/off_s: через сколько секунд без касаний
// приглушить/погасить экран, 0 = никогда. night: ночью (22:00–07:00) светить слабее.
void ui_screen_get(int *face, int *dim_s, int *off_s, bool *night);
bool ui_screen_set(int face, int dim_s, int off_s, bool night);
// Яркость, % (5..100). Ночью (если включено приглушение) — треть дневной, night только для чтения
void ui_bright_get(int *day, int *night);
bool ui_bright_set(int day, int night);
