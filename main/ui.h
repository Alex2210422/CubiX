// Экран. Все функции, кроме ui_screen_get/set, вызывать под блокировкой bsp_display_lock().
#pragma once
#include <stdbool.h>

#define UI_FACE_COUNT 4      // 0 — в стиле iOS, 1 — минимум, 2 — перекидные цифры, 3 — датчики (UTC — галочкой)

void ui_init(void);
void ui_update(void);        // раз в полсекунды
void ui_toggle_qr(void);     // показать/спрятать QR-код (короткое нажатие KEY)
void ui_toggle_screen(void); // погасить/зажечь экран
void ui_saver_now(void);
void ui_vol_flash(void);     // полоска громкости у кнопок (плеер)     // сразу бегущие часы (двойное нажатие PWR)
void ui_wake(void);          // разбудить приглушённый экран
bool ui_is_lit(void);
bool ui_is_awake(void);      // экран светится нормально (не погашен и не приглушён)
bool ui_player_open(void);   // открыт экран плеера (KEY/BOOT — громкость)
bool ui_cal_step(int d);     // календарь открыт: листать месяц (+1 / -1) кнопками KEY / BOOT
bool ui_files_boot(void);    // BOOT: на часах открыть «Files», в «Files» закрыть; true — обработано
bool ui_files_player(void);  // открыт проигрыватель «Files» (KEY/BOOT — громкость)
void ui_files_vol(int d);
void ui_files_pause(void);

// Настройки экрана (сохраняются в памяти). dim_s/off_s: через сколько секунд без касаний
// приглушить/погасить экран, 0 = никогда. night: ночью (22:00–07:00) светить слабее.
void ui_screen_get(int *face, int *dim_s, int *off_s, bool *night);
bool ui_screen_set(int face, int dim_s, int off_s, bool night);
// Яркость, % (5..100). Ночью (если включено приглушение) — треть дневной, night только для чтения
void ui_bright_get(int *day, int *night);
bool ui_bright_set(int day, int night);

// В простое экран тускнеет до доли обычной яркости: 25, 50 или 75 %
int  ui_dimp_get(void);
bool ui_dimp_set(int pct);
// «Файл получен» на экране кубика (вкл/выкл) и сам показ; phone — пришёл с телефона, иначе с компьютера
bool ui_frcv_get(void);
void ui_frcv_set(bool on);
void ui_file_received(const char *name, bool phone);   // можно звать из любой задачи
void ui_text_received(bool phone);                    // «Send text» — та же галочка, без счётчика новых файлов
// Тема экрана: 0 тёмная, 1 светлая, 2 авто (светлая с 07 до 22)
int  ui_theme_get(void);
bool ui_theme_set(int t);
void ui_theme_hours_get(int *from_min, int *to_min);   // «Авто»: тёмная тема с … до … (минуты от полуночи)
bool ui_theme_hours_set(int from_min, int to_min);
// Значок новых файлов на часах: сбросить (открыли список файлов на странице)
void ui_newfiles_clear(void);
// Строка UTC на циферблатах, часы при погасшем экране, гасить экран по расписанию (минуты от полуночи)
bool ui_utc_get(void);
void ui_utc_set(bool on);
bool ui_saver_get(void);
void ui_saver_set(bool on);
// Поворот экрана по акселерометру (вкл/выкл)
bool ui_arot_get(void);
// Авто-яркость по датчику света (вкл/выкл) и яркость, с которой экран светит сейчас, %
bool ui_abr_get(void);
void ui_abr_set(bool on);
int  ui_abr_min(void);
int  ui_abr_max(void);
bool ui_abr_limits_set(int mn, int mx);   // пределы авто-яркости, %
int  ui_bright_now(void);
void ui_arot_set(bool on);
// яркость «спящих» часов: 0 Low, 1 Medium, 2 High
int  ui_saver_br_get(void);
bool ui_saver_br_set(int v);
int ui_saver_col_get(void);      // 0 белый/серый, 1..10 цвет темы, 11 Авто
bool ui_saver_col_set(int v);
int ui_saver_style_get(void);    // 0 тонкие, 1 пиксели, 2 точки
bool ui_saver_style_set(int v);
int ui_saver_size_get(void);     // 60…100 %
bool ui_saver_size_set(int v);
bool ui_saver_temp_get(void);    // температура в строке даты
void ui_saver_temp_set(bool on);
bool ui_saver_utc_get(void);     // строка UTC под датой
void ui_saver_utc_set(bool on);
// цвет темы (акцент): 0 красный … 9 розовый
int  ui_accent_get(void);
bool ui_accent_set(int v);
bool ui_ctime_get(void);          // «Colour the time»: цифры часов в цвете темы
void ui_ctime_set(bool on);
void ui_sched_get(bool *on, int *from_min, int *to_min);
bool ui_sched_set(bool on, int from_min, int to_min);
