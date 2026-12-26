// Экран кубика: часы (три циферблата на выбор), календарь свайпом вправо, шторка (яркость и
// будильник) свайпом вниз, долгое нажатие (или KEY) — QR-код для страницы обмена файлами.
// Защита AMOLED от выгорания: картинка понемногу сдвигается, без касаний экран приглушается
// и может гаснуть, ночью (22:00–07:00) яркость ниже.
#include "ui.h"
#include "sensors.h"
#include "display.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "lvgl.h"
#include "lvgl_private.h"       // lv_image_decoder_dsc_t — PNG в «Files»
#include "freertos/FreeRTOS.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "nvs.h"
#include "app_state.h"
#include "clock.h"
#include "storage.h"
#include "alarm.h"
#include "ble.h"
#include "audio.h"
#include "usb_mtp.h"
#include "health.h"
#include <sys/time.h>
#include <time.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <strings.h>
#include "jpeg_decoder.h"
#include "media.h"

LV_FONT_DECLARE(font_cube_20);
LV_FONT_DECLARE(font_cube_28);
LV_FONT_DECLARE(font_cube_34);
LV_FONT_DECLARE(font_clk_thin);     // Inter 200, 132 px — циферблат «iOS»
LV_FONT_DECLARE(font_clk_light);    // Inter 300, 168 px — «Минимум»
LV_FONT_DECLARE(font_clk_64);       // Inter 200, 64 px — время трека в плеере «Кольцо»
LV_FONT_DECLARE(font_ss_date);      // Montserrat 500, 52 px — дата (и температура) под бегущими часами
LV_FONT_DECLARE(font_clk_saver);    // Inter 300, 92 px — часы, когда экран погас (цифры, «:», «-»)
LV_FONT_DECLARE(font_sym_26);       // значки приложений в списке уведомлений
LV_FONT_DECLARE(font_sym_18);       // значки приложений, маленькие: ряд пропущенных уведомлений
LV_FONT_DECLARE(font_sym_56);       // значки (Font Awesome): приложения и кнопки плеера
LV_FONT_DECLARE(font_sym_100);      // крупные значки приложений
LV_FONT_DECLARE(font_cube_44);
LV_FONT_DECLARE(font_sym_34);       // значки «телефон» и «компьютер» для «Файл получен»

#define SYM_PLANE  "\xEF\x87\x98"
#define SYM_CHAT   "\xEF\x81\xB5"
#define SYM_MAIL   "\xEF\x83\xA0"
#define SYM_PHONE  "\xEF\x82\x95"
#define SYM_CAL    "\xEF\x81\xB3"
#define SYM_CAMERA "\xEF\x80\xB0"
#define SYM_BELL   "\xEF\x83\xB3"
#define SYM_MUSIC  "\xEF\x80\x81"
#define SYM_PREV   "\xEF\x81\x88"
#define SYM_NEXT   "\xEF\x81\x91"
#define SYM_PLAY   "\xEF\x81\x8B"
#define SYM_PAUSE  "\xEF\x81\x8C"
#define C_PINK     lv_color_hex(0xFF375F)

static const char *TAG = "ui";

// Цвета зависят от темы: тёмная (по умолчанию) или светлая. Объекты берут цвет при создании,
// поэтому при смене темы циферблат пересоздаётся, а шторка/календарь/плеер закрываются.
static bool s_light = false;             // сейчас светлая тема
#define TH(d, l)  lv_color_hex(s_light ? (l) : (d))
#define C_BG      TH(0x000000, 0xFFFFFF)
#define C_TEXT    TH(0xF2F2F2, 0x111111)
#define C_MUTED   TH(0x8A8F98, 0x6E6E73)
#define C_GREY    TH(0xA1A1A6, 0x6E6E73)
#define C_ACCENT  lv_color_hex(0x4F8CFF)
#define C_WARN    lv_color_hex(0xF0B429)
#define C_RED     lv_color_hex(0xF85149)
// цвет темы (акцент) — выбирается в веб-меню «Кубик»: 10 цветов iOS, тёмный / светлый вариант
static volatile int s_acc = 0;
static const uint32_t ACC_D[10] = { 0xFF453A, 0xFF9F0A, 0xFFD60A, 0x30D158, 0x63E6E2, 0x40C8E0, 0x0A84FF, 0x5E5CE6, 0xBF5AF2, 0xF2F2F7 };
static const uint32_t ACC_L[10] = { 0xFF3B30, 0xFF9500, 0xFFCC00, 0x34C759, 0x00C7BE, 0x30B0C7, 0x007AFF, 0x5856D6, 0xAF52DE, 0x1C1C1E };
#define C_IOS_RED TH(ACC_D[s_acc], ACC_L[s_acc])
static volatile bool s_ctime = false;   // «Colour the time»: цифры часов в цвете темы
#define C_TIME    (s_ctime ? C_IOS_RED : C_TEXT)
#define C_ON_ACC  (s_acc == 2 || s_acc == 4 || (s_acc == 9 && !s_light) ? lv_color_black() : lv_color_white())   // текст на кружке цвета темы
#define C_CARD    TH(0x1C1C1E, 0xEDEDF2)
#define C_FLAP    TH(0x2C2C2E, 0xE0E0E6)
#define C_LINE    TH(0x3A3A3C, 0xD1D1D6)     // полоски, дорожки ползунков, мелкие риски
#define C_DIM2    TH(0x636366, 0xAEAEB2)     // совсем второстепенный текст
#define C_MSG     TH(0xD1D1D6, 0x3A3A3C)     // текст уведомления
#define C_STRONG  TH(0xFFFFFF, 0x000000)     // ползунки, кнопки плеера
#define C_ON_STRONG TH(0x000000, 0xFFFFFF)

#define BRIGHT_MIN      2       // % — тусклее не бывает
#define SAVER_BATT_MS   (10 * 60 * 1000)   // бегущие часы на батарее, потом гаснут
#define SHADE_AUTOCLOSE_MS (8 * 1000)
#define NTF_SHOW_MS (5 * 1000)
#define CALL_SHOW_MS (60 * 1000)                  // входящий звонок — пока iPhone звонит, но не дольше минуты
#define PLAYER_AUTOCLOSE_MS (120 * 1000)
#define PLAYER_AUTOCLOSE_AUTO_MS (60 * 1000)
#define QR_AUTOCLOSE_MS (30 * 1000)
#define FR_SHOW_MS (3500)                  // «Файл получен»
#define CAL_AUTOCLOSE_MS (15 * 1000)

// ---------------------------------------------------------------- настройки экрана (NVS "screen")
static volatile int s_face = 0;          // 0 iOS, 1 минимум, 2 перекидные
static volatile int s_dim_s = 180;       // приглушить через, с (0 = никогда)
static volatile int s_off_s = 0;         // погасить через, с (0 = никогда)
static volatile int s_theme = 0;         // 0 тёмная, 1 светлая, 2 авто (светлая 07–22)
static volatile bool s_utc = false;      // строка «UTC 13:13» под датой на всех циферблатах
static volatile bool s_saver = true;     // погас по таймеру — тусклые часы, раз в минуту на новом месте
static volatile int s_ssbr = 50;         // яркость этих часов, % обычной яркости (5…100)
static volatile int s_sss = 0;           // стиль этих часов: 0 тонкие цифры, 1 пиксели, 2 точки
static volatile int s_ssz = 100;         // размер этих часов, % (60…100)
static volatile bool s_sstp = true;      // температура в строке даты
static volatile bool s_ssut = true;      // строка UTC под датой
static volatile int s_ssc = 0;           // цвет этих часов: 0 белый/серый, 1..10 цвет темы №, 11 Авто (новый цвет каждую минуту)
static volatile bool s_sch = false;      // гасить экран по расписанию
static volatile int s_sch_from = 23 * 60, s_sch_to = 7 * 60;   // минуты от полуночи
static volatile int s_thf = 22 * 60, s_tht = 7 * 60;            // тема «Авто»: тёмная с … до … (минуты)
static volatile int s_br_day = 70;       // % яркости днём
static volatile int s_dimp = 50;         // в простое: % от обычной яркости (25/50/75)
static volatile bool s_frcv = true;      // показывать «Файл получен»
static volatile bool s_arot = true;      // поворачивать экран по акселерометру
static volatile bool s_abr = true;       // авто-яркость по датчику света BH1750
static float s_abr_cur = -1;             // текущая авто-яркость, % (плавно идёт к цели)
static volatile int s_abmn = 15, s_abmx = 100;   // пределы авто-яркости, % (настройка на сайте)
static volatile int s_aboff = 0;         // сдвиг кривой ползунком в шторке при включённом авто, %
static bool br_ok(int v) { return v >= 5 && v <= 100; }

static bool dim_ok(int v) { return v == 0 || v == 30 || v == 60 || v == 180 || v == 300 || v == 600; }
static bool off_ok(int v) { return v == 0 || v == 30 || v == 60 || v == 120 || v == 300 || v == 600 || v == 1800 || v == 3600; }

static void settings_load(void)
{
    nvs_handle_t h;
    if (nvs_open("screen", NVS_READONLY, &h) != ESP_OK) return;
    uint8_t u8; uint16_t u16;
    if (nvs_get_u8(h, "face", &u8) == ESP_OK) {
        if (u8 == 3) { s_face = 1; s_utc = true; }       // был отдельный «Local + UTC» = «Минимум» + строка UTC
        else if (u8 < UI_FACE_COUNT) s_face = u8;
    }
    if (nvs_get_u8(h, "face4", &u8) == ESP_OK && u8 < UI_FACE_COUNT) {   // новый ключ: 3 — «Датчики», а не старый «Local + UTC»
        s_face = u8;
    }
    if (nvs_get_u8(h, "utc", &u8) == ESP_OK) s_utc = u8 != 0;
    if (nvs_get_u8(h, "saver", &u8) == ESP_OK) s_saver = u8 != 0;
    if (nvs_get_u8(h, "ssbp", &u8) == ESP_OK && u8 >= 5 && u8 <= 100) s_ssbr = u8;
    else if (nvs_get_u8(h, "ssbr", &u8) == ESP_OK && u8 < 3) s_ssbr = u8 == 0 ? 25 : u8 == 1 ? 50 : 100;   // было Low/Medium/High
    if (nvs_get_u8(h, "ssc", &u8) == ESP_OK && u8 <= 11) s_ssc = u8;
    if (nvs_get_u8(h, "sss", &u8) == ESP_OK && u8 <= 2) s_sss = u8;
    if (nvs_get_u8(h, "sstp", &u8) == ESP_OK) s_sstp = u8 != 0;
    if (nvs_get_u8(h, "ssut", &u8) == ESP_OK) s_ssut = u8 != 0;
    if (nvs_get_u8(h, "acc", &u8) == ESP_OK && u8 < 10) s_acc = u8;
    if (nvs_get_u8(h, "ctime", &u8) == ESP_OK) s_ctime = u8 != 0;
    if (nvs_get_u8(h, "sch", &u8) == ESP_OK) s_sch = u8 != 0;
    if (nvs_get_u16(h, "schf", &u16) == ESP_OK && u16 < 1440) s_sch_from = u16;
    if (nvs_get_u16(h, "scht", &u16) == ESP_OK && u16 < 1440) s_sch_to = u16;
    if (nvs_get_u16(h, "thf", &u16) == ESP_OK && u16 < 1440) s_thf = u16;
    if (nvs_get_u16(h, "tht", &u16) == ESP_OK && u16 < 1440) s_tht = u16;
    if (nvs_get_u16(h, "dim", &u16) == ESP_OK && dim_ok(u16)) s_dim_s = u16;
    if (nvs_get_u16(h, "off", &u16) == ESP_OK && off_ok(u16)) s_off_s = u16;
    if (nvs_get_u8(h, "theme", &u8) == ESP_OK && u8 < 3) s_theme = u8;
    if (nvs_get_u8(h, "br", &u8) == ESP_OK && br_ok(u8)) s_br_day = u8;
    if (nvs_get_u8(h, "dimp", &u8) == ESP_OK && (u8 == 25 || u8 == 50 || u8 == 75)) s_dimp = u8;
    if (nvs_get_u8(h, "frcv", &u8) == ESP_OK) s_frcv = u8 != 0;
    if (nvs_get_u8(h, "arot", &u8) == ESP_OK) s_arot = u8 != 0;
    if (nvs_get_u8(h, "abr", &u8) == ESP_OK) s_abr = u8 != 0;
    if (nvs_get_u8(h, "abmn", &u8) == ESP_OK && u8 >= 5 && u8 <= 100) s_abmn = u8;
    if (nvs_get_u8(h, "abmx", &u8) == ESP_OK && u8 >= 5 && u8 <= 100) s_abmx = u8;
    if (s_abmx < s_abmn) s_abmx = s_abmn;
    int8_t i8;
    if (nvs_get_i8(h, "aboff", &i8) == ESP_OK && i8 >= -95 && i8 <= 95) s_aboff = i8;
    nvs_close(h);
}

static void settings_save(void)
{
    nvs_handle_t h;
    if (nvs_open("screen", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "face", (uint8_t)(s_face < 3 ? s_face : 0));
    nvs_set_u8(h, "face4", (uint8_t)s_face);
    nvs_set_u16(h, "dim", (uint16_t)s_dim_s);
    nvs_set_u16(h, "off", (uint16_t)s_off_s);
    nvs_set_u8(h, "theme", (uint8_t)s_theme);
    nvs_set_u8(h, "utc", s_utc ? 1 : 0);
    nvs_set_u8(h, "saver", s_saver ? 1 : 0);
    nvs_set_u8(h, "arot", s_arot ? 1 : 0);
    nvs_set_u8(h, "abr", s_abr ? 1 : 0);
    nvs_set_u8(h, "abmn", (uint8_t)s_abmn);
    nvs_set_u8(h, "abmx", (uint8_t)s_abmx);
    nvs_set_i8(h, "aboff", (int8_t)s_aboff);
    nvs_set_u8(h, "ssbp", (uint8_t)s_ssbr);
    nvs_set_u8(h, "ssc", (uint8_t)s_ssc);
    nvs_set_u8(h, "sss", (uint8_t)s_sss);
    nvs_set_u8(h, "ssz", (uint8_t)s_ssz);
    nvs_set_u8(h, "sstp", s_sstp ? 1 : 0);
    nvs_set_u8(h, "ssut", s_ssut ? 1 : 0);
    nvs_set_u8(h, "acc", (uint8_t)s_acc);
    nvs_set_u8(h, "ctime", s_ctime ? 1 : 0);
    nvs_set_u8(h, "sch", s_sch ? 1 : 0);
    nvs_set_u16(h, "schf", (uint16_t)s_sch_from);
    nvs_set_u16(h, "thf", (uint16_t)s_thf);
    nvs_set_u16(h, "tht", (uint16_t)s_tht);
    nvs_set_u16(h, "scht", (uint16_t)s_sch_to);
    nvs_set_u8(h, "br", (uint8_t)s_br_day);
    nvs_set_u8(h, "dimp", (uint8_t)s_dimp);
    nvs_set_u8(h, "frcv", s_frcv ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

void ui_screen_get(int *face, int *dim_s, int *off_s, bool *night)
{
    *face = s_face; *dim_s = s_dim_s; *off_s = s_off_s; *night = false;   // ночное приглушение убрано
}

bool ui_screen_set(int face, int dim_s, int off_s, bool night)
{
    if (face < 0 || face >= UI_FACE_COUNT || !dim_ok(dim_s) || !off_ok(off_s)) return false;
    (void)night;
    s_face = face; s_dim_s = dim_s; s_off_s = off_s;
    settings_save();
    return true;
}

void ui_bright_get(int *day, int *night)
{
    *day = s_br_day; *night = s_br_day;
}

bool ui_bright_set(int day, int night)
{
    (void)night;                          // ночью яркость та же (ночное приглушение убрано)
    if (!br_ok(day)) return false;
    s_br_day = day;
    settings_save();
    return true;
}

int ui_dimp_get(void) { return s_dimp; }
bool ui_dimp_set(int pct)
{
    if (pct != 25 && pct != 50 && pct != 75) return false;
    s_dimp = pct;
    settings_save();
    return true;
}

int ui_theme_get(void) { return s_theme; }
void ui_theme_hours_get(int *from_min, int *to_min) { *from_min = s_thf; *to_min = s_tht; }
bool ui_theme_hours_set(int from_min, int to_min)
{
    if (from_min < 0 || from_min >= 1440 || to_min < 0 || to_min >= 1440) return false;
    s_thf = from_min; s_tht = to_min;
    settings_save();
    return true;
}
bool ui_theme_set(int t)
{
    if (t < 0 || t > 2) return false;
    s_theme = t;
    settings_save();
    return true;
}

bool ui_utc_get(void) { return s_utc; }
void ui_utc_set(bool on) { s_utc = on; settings_save(); }
bool ui_saver_get(void) { return s_saver; }
void ui_saver_set(bool on) { s_saver = on; settings_save(); }
bool ui_arot_get(void) { return s_arot; }
void ui_arot_set(bool on) { s_arot = on; settings_save(); }
bool ui_abr_get(void) { return s_abr; }
void ui_abr_set(bool on) { if (s_abr != on) { s_abr = on; s_abr_cur = -1; } settings_save(); }
int  ui_abr_min(void) { return s_abmn; }
int  ui_abr_max(void) { return s_abmx; }
bool ui_abr_limits_set(int mn, int mx)
{
    if (mn < 5 || mx > 100 || mn > mx) return false;
    if (mn == s_abmn && mx == s_abmx) return true;          // сайт шлёт всё разом — сдвиг не трогаем
    s_abmn = mn; s_abmx = mx; s_aboff = 0; s_abr_cur = -1;   // новые пределы — сдвиг ползунком сбрасывается
    settings_save();
    return true;
}
int  ui_bright_now(void) { return s_abr && s_abr_cur >= 0 ? (int)(s_abr_cur + 0.5f) : s_br_day; }
int ui_saver_br_get(void) { return s_ssbr; }
bool ui_saver_br_set(int v) { if (v < 5 || v > 100) return false; s_ssbr = v; settings_save(); return true; }
int ui_saver_col_get(void) { return s_ssc; }
int ui_saver_style_get(void) { return s_sss; }
int ui_saver_size_get(void) { return s_ssz; }
bool ui_saver_size_set(int v) { if (v < 60 || v > 100) return false; s_ssz = v; settings_save(); return true; }
bool ui_saver_temp_get(void) { return s_sstp; }
void ui_saver_temp_set(bool on) { s_sstp = on; settings_save(); }
bool ui_saver_utc_get(void) { return s_ssut; }
void ui_saver_utc_set(bool on) { s_ssut = on; settings_save(); }
bool ui_saver_style_set(int v) { if (v < 0 || v > 2) return false; s_sss = v; settings_save(); return true; }
bool ui_saver_col_set(int v) { if (v < 0 || v > 11) return false; s_ssc = v; settings_save(); return true; }
int ui_accent_get(void) { return s_acc; }
bool ui_accent_set(int v) { if (v < 0 || v > 9) return false; s_acc = v; settings_save(); return true; }
bool ui_ctime_get(void) { return s_ctime; }
void ui_ctime_set(bool on) { s_ctime = on; settings_save(); }
void ui_sched_get(bool *on, int *from_min, int *to_min) { *on = s_sch; *from_min = s_sch_from; *to_min = s_sch_to; }
bool ui_sched_set(bool on, int from_min, int to_min)
{
    if (from_min < 0 || from_min >= 1440 || to_min < 0 || to_min >= 1440) return false;
    s_sch = on; s_sch_from = from_min; s_sch_to = to_min;
    settings_save();
    return true;
}

bool ui_frcv_get(void) { return s_frcv; }
void ui_frcv_set(bool on) { s_frcv = on; settings_save(); }

// ---------------------------------------------------------------- общие объекты
static lv_obj_t *s_scr;
static lv_obj_t *s_main;                 // всё, что на экране часов (сдвигается против выгорания)
static lv_obj_t *s_face_obj;             // текущий циферблат (пересоздаётся при смене)
static int s_face_built = -1;
static lv_obj_t *l_wifi, *l_batt, *l_hint, *s_usb_btn, *l_usb_btn;
static lv_obj_t *s_qr_layer, *s_qr, *l_qr_time, *l_qr_ip, *l_qr_caption;
static lv_obj_t *s_ota_layer, *l_ota, *s_ota_bar;
static lv_obj_t *s_cal;                  // календарь (создаётся только пока открыт)
static lv_obj_t *s_shade, *s_shade_pg, *s_shade_sw, *l_shade_ico, *l_shade_snd, *l_shade_usb;  // шторка: яркость, «Sound off», USB
static lv_obj_t *s_srow, *l_usbi;         // верхняя строка слева: Wi-Fi, Bluetooth, USB (по порядку, без дырок)
static int s_usbi_st = -1;
static lv_obj_t *s_ring, *l_ring_time;   // будильник звонит
static lv_obj_t *l_bell;                 // значок будильника на часах
static lv_obj_t *l_env;                  // температура / влажность / давление внизу
static lv_obj_t *s_batt, *s_batt_bar, *l_bolt;   // полоска батареи сверху по центру и молния в её разрыве
static lv_obj_t *l_newf;                 // значок новых файлов на часах
static lv_obj_t *s_wsig, *s_wsig_arc[3];  // уровень Wi-Fi: 3 дуги и точка
static int s_wlvl = -1;
static lv_obj_t *s_miss_row;             // пропущенные уведомления: значки приложений с числом
static struct { char app[48]; int n; } s_miss[4];
static int s_miss_cnt, s_miss_other;
static bool s_miss_dirty = true;
static char s_nt_app[48];                // приложение уведомления, которое сейчас на экране
static lv_obj_t *s_nt;                   // уведомление на весь экран
static uint32_t s_nt_ms;
static lv_obj_t *s_pl;                   // экран плеера
static bool s_pl_auto;                   // плеер открылся сам (пошла музыка) — сам и закроется через минуту паузы
static int s_pl_style = -1;
static struct {
    lv_obj_t *body, *msg, *app, *clock, *title, *artist, *time, *total, *left, *arc, *bar, *play, *vol, *vol_ind, *volsl, *volz;
} P;
static bool s_qr_open = false;
static uint32_t s_qr_opened_ms = 0;
static bool s_screen_off = false;        // погашен кнопкой PWR
static int s_sleep = 0;                  // от простоя: 0 светит, 1 приглушён, 2 погашен
static int s_ovr = 0;                    // после уведомления вернуться в сон: 1 приглушить, 2 погасить
static uint32_t s_ovr_ms;
static bool s_ss_force;                  // бегущие часы включены двойным нажатием PWR
static int s_back = 0;                   // каким был экран до уведомления: 0 светил, 1/2 сон, 3 погашен PWR
static lv_obj_t *s_fr, *l_fr_name, *l_fr_icon, *s_fr_check;   // «Файл получен»
static uint32_t s_fr_ms;
static int s_fr_count;
static bool s_gesture = false;           // был свайп — следующее «касание» не считаем
static int s_brightness = -1;
static int s_shift_min = -1;
static int s_cal_month = -1, s_cal_year = 0;
// Уголок в календаре: касание числа подсвечивает его, путь от номера недели и от дня недели до него
static lv_obj_t *s_cal_hb, *s_cal_vb, *s_cal_sel;   // полоса строки, полоса столбца, кружок числа
static lv_obj_t *s_cal_hd[7], *s_cal_wk[6];         // подписи дней недели и номера недель
static int s_cal_col0, s_cal_days, s_cal_rows, s_cal_today, s_cal_pick;

static const char *WDAY_FULL[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *WDAY[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *MONTH[] = { "January", "February", "March", "April", "May", "June", "July",
                               "August", "September", "October", "November", "December" };
static const char *MONTH_UP[] = { "JANUARY", "FEBRUARY", "MARCH", "APRIL", "MAY", "JUNE", "JULY",
                                  "AUGUST", "SEPTEMBER", "OCTOBER", "NOVEMBER", "DECEMBER" };

static void set_brightness(int pct)
{
    if (pct == s_brightness) return;
    s_brightness = pct;
    display_brightness_set(pct);
}

static lv_obj_t *mk_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, "");
    return l;
}

static lv_obj_t *mk_box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

// ---------------------------------------------------------------- экраны открываются и закрываются сразу
// Выезды убраны: полная перерисовка экрана по QSPI шла рывками. Закрытый экран сразу прячется,
// а удаляется чуть позже: его могли закрыть из его же обработчика касания.
static void gone(lv_obj_t *o)
{
    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    lv_obj_delete_async(o);
}

// ---------------------------------------------------------------- цифры фиксированной ширины
// Шрифт Inter пропорциональный: «1» уже «0». Каждая цифра в своей ячейке, чтобы время не «прыгало».
typedef struct { lv_obj_t *d[4]; lv_obj_t *colon; } digits_t;

static lv_obj_t *mk_digits(lv_obj_t *parent, digits_t *dg, const lv_font_t *font, int slot_w, int colon_w,
                           int h, lv_color_t color, lv_color_t colon_color)
{
    lv_obj_t *row = mk_box(parent);
    lv_obj_set_size(row, slot_w * 4 + colon_w, h);
    for (int i = 0; i < 5; i++) {
        lv_obj_t *l = mk_label(row, font, i == 2 ? colon_color : color);
        int x = i < 2 ? i * slot_w : i == 2 ? 2 * slot_w : 2 * slot_w + colon_w + (i - 3) * slot_w;
        lv_obj_set_width(l, i == 2 ? colon_w : slot_w);
        lv_obj_set_pos(l, x, 0);
        if (i == 2) { lv_label_set_text(l, ":"); dg->colon = l; }
        else dg->d[i < 2 ? i : i - 1] = l;
    }
    return row;
}

static void set_digits(digits_t *dg, const char *hhmm)      // "HHMM"
{
    for (int i = 0; i < 4; i++) {
        char c[2] = { hhmm[i], 0 };
        if (strcmp(lv_label_get_text(dg->d[i]), c) != 0) lv_label_set_text(dg->d[i], c);
    }
}

// ---------------------------------------------------------------- строка UTC (галочка «Show UTC»)
static void utc_fill(lv_obj_t *l, bool time_ok)
{
    bool usb = s_usb_btn && !lv_obj_has_flag(s_usb_btn, LV_OBJ_FLAG_HIDDEN);   // кнопка флешки на этом месте
    if (!s_utc || !time_ok || usb) {
        if (!lv_obj_has_flag(l, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    char buf[24];
    time_t now = time(NULL);
    struct tm u;
    gmtime_r(&now, &u);
    snprintf(buf, sizeof(buf), "UTC %02d:%02d", u.tm_hour, u.tm_min);
    if (strcmp(lv_label_get_text(l), buf) != 0) lv_label_set_text(l, buf);
    if (lv_obj_has_flag(l, LV_OBJ_FLAG_HIDDEN)) lv_obj_remove_flag(l, LV_OBJ_FLAG_HIDDEN);
}

// ---------------------------------------------------------------- циферблат 0: в стиле iOS
#define TICK_L  452     // сторона квадрата с рисками
#define TICK_O  14      // отступ от края
static struct {
    lv_obj_t *ticks, *month, *wday, *env, *utc;
    digits_t dg;
    int tick_sec;
} F0;

static void tick_area(lv_obj_t *obj, int i, lv_area_t *a)
{
    float f = (float)i / 60.0f * 4 * TICK_L + TICK_L / 2.0f;
    if (f >= 4 * TICK_L) f -= 4 * TICK_L;
    bool major = i % 5 == 0;
    int len = major ? 18 : 10, th = major ? 3 : 2;
    int x, y, w, h;
    if (f < TICK_L) { x = TICK_O + (int)f - th / 2; y = TICK_O; w = th; h = len; }
    else if (f < 2 * TICK_L) { f -= TICK_L; x = TICK_O + TICK_L - len; y = TICK_O + (int)f - th / 2; w = len; h = th; }
    else if (f < 3 * TICK_L) { f -= 2 * TICK_L; x = TICK_O + TICK_L - (int)f - th / 2; y = TICK_O + TICK_L - len; w = th; h = len; }
    else { f -= 3 * TICK_L; x = TICK_O; y = TICK_O + TICK_L - (int)f - th / 2; w = len; h = th; }
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    a->x1 = c.x1 + x; a->y1 = c.y1 + y;
    a->x2 = a->x1 + w - 1; a->y2 = a->y1 + h - 1;
}

static void ticks_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.radius = 1;
    for (int i = 0; i < 60; i++) {
        lv_area_t a;
        tick_area(obj, i, &a);
        d.bg_color = (F0.tick_sec >= 0 && i <= F0.tick_sec) ? C_IOS_RED
                   : (i % 5 == 0 ? lv_color_hex(0x8E8E93) : C_LINE);
        lv_draw_rect(layer, &d, &a);
    }
}

static void face0_build(lv_obj_t *p)
{
    memset(&F0, 0, sizeof(F0));
    F0.tick_sec = -1;
    F0.ticks = mk_box(p);
    lv_obj_set_size(F0.ticks, 480, 480);
    lv_obj_add_event_cb(F0.ticks, ticks_draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    F0.month = mk_label(p, &font_cube_28, C_IOS_RED);
    lv_obj_set_style_text_letter_space(F0.month, 3, 0);
    lv_obj_align(F0.month, LV_ALIGN_TOP_MID, 0, 130);
    // цифры (высота 98 px от верха строки) — точно по центру экрана, на уровне рисок «3» и «9»
    lv_obj_t *row = mk_digits(p, &F0.dg, &font_clk_thin, 82, 36, 104, C_TIME, C_TIME);
    lv_obj_align(row, LV_ALIGN_TOP_MID, 0, 240 - 49);

    // день недели и число — под временем
    F0.wday = mk_label(p, &font_cube_34, C_GREY);
    lv_obj_align(F0.wday, LV_ALIGN_TOP_MID, 0, 312);
    F0.utc = mk_label(p, &lv_font_montserrat_24, C_GREY);     // тот же Montserrat Medium, 24 px
    lv_obj_align(F0.utc, LV_ALIGN_TOP_MID, 0, 358);
    F0.env = mk_label(p, &font_cube_20, C_GREY);
    lv_label_set_text(F0.env, "— °C      — hPa");      // заполнится, когда подключим датчик BME280
    lv_obj_align(F0.env, LV_ALIGN_BOTTOM_MID, 0, -66);
}

static void face0_update(const struct tm *tm, bool time_ok)
{
    char buf[32];
    utc_fill(F0.utc, time_ok);
    if (!time_ok) {
        set_digits(&F0.dg, "----");
        lv_label_set_text(F0.month, "");
        lv_label_set_text(F0.wday, "");
        if (F0.tick_sec != -1) { F0.tick_sec = -1; lv_obj_invalidate(F0.ticks); }
        return;
    }
    snprintf(buf, sizeof(buf), "%02d%02d", tm->tm_hour, tm->tm_min);
    set_digits(&F0.dg, buf);
    lv_label_set_text(F0.month, MONTH_UP[tm->tm_mon]);
    snprintf(buf, sizeof(buf), "%s, %d", WDAY_FULL[tm->tm_wday], tm->tm_mday);
    lv_label_set_text(F0.wday, buf);
    int s = tm->tm_sec;
    if (s != F0.tick_sec) {
        bool full = F0.tick_sec < 0 || s < F0.tick_sec || s - F0.tick_sec > 1;
        int prev = F0.tick_sec;
        F0.tick_sec = s;
        if (full) lv_obj_invalidate(F0.ticks);
        else {
            for (int i = prev + 1; i <= s; i++) {       // перерисовываем только новую риску
                lv_area_t a;
                tick_area(F0.ticks, i, &a);
                lv_obj_invalidate_area(F0.ticks, &a);
            }
        }
    }
}

static void face0_env_visible(bool on, bool date_on)
{
    if (on) lv_obj_remove_flag(F0.env, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(F0.env, LV_OBJ_FLAG_HIDDEN);
    if (date_on) lv_obj_remove_flag(F0.wday, LV_OBJ_FLAG_HIDDEN);   // кнопка USB-флешки встаёт на место даты
    else lv_obj_add_flag(F0.wday, LV_OBJ_FLAG_HIDDEN);
}

// ---------------------------------------------------------------- циферблат 1: минимум
static struct { lv_obj_t *date, *utc; digits_t dg; } F1;

static void face1_build(lv_obj_t *p)
{
    memset(&F1, 0, sizeof(F1));
    lv_obj_t *row = mk_digits(p, &F1.dg, &font_clk_light, 100, 47, 130, C_TIME, C_TIME);
    lv_obj_align(row, LV_ALIGN_CENTER, 0, -26);
    F1.date = mk_label(p, &font_cube_28, C_GREY);
    lv_obj_align(F1.date, LV_ALIGN_CENTER, 0, 68);
    F1.utc = mk_label(p, &font_cube_34, C_GREY);
    lv_obj_align(F1.utc, LV_ALIGN_CENTER, 0, 116);
}

static void face1_update(const struct tm *tm, bool time_ok)
{
    char buf[48];
    utc_fill(F1.utc, time_ok);
    if (!time_ok) { set_digits(&F1.dg, "----"); lv_label_set_text(F1.date, ""); return; }
    snprintf(buf, sizeof(buf), "%02d%02d", tm->tm_hour, tm->tm_min);
    set_digits(&F1.dg, buf);
    snprintf(buf, sizeof(buf), "%s, %d %s", WDAY[tm->tm_wday], tm->tm_mday, MONTH[tm->tm_mon]);
    lv_label_set_text(F1.date, buf);
}

// ---------------------------------------------------------------- циферблат 2: пиксельные цифры
// Цифры 5×7 из квадратиков 14 px (часы белые, минуты цветные, погасшие клетки еле видны), под ними крупная дата,
// полоска из 60 квадратиков — секунды текущей минуты, ниже UTC. Рисуем сами, без шрифта.
#define PX_C    14                              // шаг клетки
#define PX_G    2                               // зазор между клетками
#define PX_DW   (5 * PX_C)                      // ширина цифры
#define PX_W    (4 * PX_DW + 5 * PX_C)          // 4 цифры, 3 промежутка, двоеточие с промежутком = 350
#define PX_H    (7 * PX_C)
#define PX_Y    96
#define PXS_P   6                               // шаг квадратика секунд
#define PXS_W   (60 * PXS_P)
#define PXS_Y   284

static const uint8_t PX_GLYPH[11][7] = {        // строки по 5 бит, старший слева
    { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E }, { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E },
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F }, { 0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E },
    { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 }, { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E },
    { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E }, { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 },
    { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E }, { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C },
    { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 },                                   // «-» пока нет времени
};

static struct { lv_obj_t *dig, *bar, *date, *utc, *env; char hm[4]; int sec; } F2;

static void px_rect(lv_layer_t *layer, int x, int y, int w, int h, lv_color_t c)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = c;
    d.bg_opa = LV_OPA_COVER;
    d.radius = 0;
    lv_area_t a = { x, y, x + w - 1, y + h - 1 };
    lv_draw_rect(layer, &d, &a);
}

static void px_dig_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    lv_color_t hc = C_TIME, mc = C_IOS_RED;
    int x = c.x1;
    for (int i = 0; i < 4; i++) {
        int g = F2.hm[i] >= '0' && F2.hm[i] <= '9' ? F2.hm[i] - '0' : 10;
        for (int r = 0; r < 7; r++)
            for (int k = 0; k < 5; k++) {
                if (PX_GLYPH[g][r] & (0x10 >> k))            // только горящие клетки: погасшие не светятся вовсе
                    px_rect(layer, x + k * PX_C, c.y1 + r * PX_C, PX_C - PX_G, PX_C - PX_G, i < 2 ? hc : mc);
            }
        x += PX_DW + PX_C;
        if (i == 1) {                                        // двоеточие: две серые клетки
            px_rect(layer, x, c.y1 + 2 * PX_C, PX_C - PX_G, PX_C - PX_G, C_MUTED);
            px_rect(layer, x, c.y1 + 4 * PX_C, PX_C - PX_G, PX_C - PX_G, C_MUTED);
            x += 2 * PX_C;
        }
    }
}

static void px_bar_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    lv_color_t on = C_IOS_RED, off = C_LINE;
    for (int i = 0; i < 60; i++) px_rect(layer, c.x1 + i * PXS_P, c.y1, PXS_P - 2, 7, i < F2.sec ? on : off);
}

static void face2_build(lv_obj_t *p)
{
    memset(&F2, 0, sizeof(F2));
    memset(F2.hm, '-', 4);
    F2.sec = -1;
    F2.dig = mk_box(p);
    lv_obj_set_size(F2.dig, PX_W, PX_H);
    lv_obj_set_pos(F2.dig, (480 - PX_W) / 2, PX_Y);
    lv_obj_add_event_cb(F2.dig, px_dig_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    F2.date = mk_label(p, &font_cube_34, C_TEXT);
    lv_obj_align(F2.date, LV_ALIGN_TOP_MID, 0, 222);
    F2.bar = mk_box(p);
    lv_obj_set_size(F2.bar, PXS_W, 7);
    lv_obj_set_pos(F2.bar, (480 - PXS_W) / 2, PXS_Y);
    lv_obj_add_event_cb(F2.bar, px_bar_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    F2.utc = mk_label(p, &font_cube_34, C_GREY);
    lv_obj_align(F2.utc, LV_ALIGN_TOP_MID, 0, 312);
    F2.env = mk_label(p, &font_cube_34, C_GREY);           // «23.4°   41% RH   1013 hPa ↑» — крупно, вместо общей мелкой строки
    lv_label_set_recolor(F2.env, true);
    lv_label_set_text(F2.env, "");
    lv_obj_align(F2.env, LV_ALIGN_TOP_MID, 0, 372);
}

static void face2_update(const struct tm *tm, bool time_ok)
{
    char buf[48];
    utc_fill(F2.utc, time_ok);
    char hm[5] = "----";
    if (time_ok) snprintf(hm, sizeof(hm), "%02d%02d", tm->tm_hour % 100, tm->tm_min % 100);
    if (memcmp(hm, F2.hm, 4) != 0) {
        memcpy(F2.hm, hm, 4);
        // каждую минуту цифры встают в следующую из 16 позиций (сетка 4×4, шаг 4 px): квадратики не горят на одном месте
        int k = time_ok ? (tm->tm_hour * 60 + tm->tm_min) % 16 : 0;
        lv_obj_set_pos(F2.dig, (480 - PX_W) / 2 + (k % 4) * 4 - 6, PX_Y + (k / 4) * 4 - 6);
        lv_obj_invalidate(F2.dig);
    }
    int sec = time_ok ? tm->tm_sec + 1 : 0;                  // 1..60: квадратик загорается в начале своей секунды
    if (sec > 60) sec = 60;
    if (sec != F2.sec) { F2.sec = sec; lv_obj_invalidate(F2.bar); }
    if (!time_ok) buf[0] = 0;
    else {
        snprintf(buf, sizeof(buf), "%s, %d %.3s", WDAY[tm->tm_wday], tm->tm_mday, MONTH[tm->tm_mon]);
        for (char *q = buf; *q; q++) if (*q >= 'a' && *q <= 'z') *q -= 32;   // MON, 21 DEC
    }
    if (strcmp(lv_label_get_text(F2.date), buf) != 0) lv_label_set_text(F2.date, buf);
}

// ---------------------------------------------------------------- циферблат 3: датчики
// Время как на «iOS», под ним дата (и UTC), черта, крупная температура, внизу влажность и давление со стрелкой.
static struct { digits_t dg; lv_obj_t *date, *line, *tbig, *tsmall, *trow, *hum, *press, *edge; int sec; } F3;

// Полоска секунд по краю экрана: скруглённый квадрат, старт сверху по центру, по часовой стрелке, круг за минуту
#define EDGE_O  20      // отступ от края: сдвиг против выгорания до 8 px + рамка корпуса закрывает край экрана
#define EDGE_R  40      // радиус скругления углов
#define EDGE_W  3       // толщина
#define EDGE_S  (480 - 2 * EDGE_O - 2 * EDGE_R)          // прямой участок стороны
#define EDGE_A  (1.5707963f * EDGE_R)                    // длина четверти окружности угла
#define EDGE_LEN (4 * EDGE_S + 4 * EDGE_A)

// точка на контуре на расстоянии d от верхней середины (координаты внутри объекта)
static void edge_point(float d, float *x, float *y)
{
    const float lo = EDGE_O, hi = 480 - EDGE_O, c0 = EDGE_O + EDGE_R, c1 = 480 - EDGE_O - EDGE_R, h = EDGE_S / 2.0f;
    if (d < h) { *x = 240 + d; *y = lo; return; }
    d -= h;
    // по очереди: угол, сторона — четыре раза (правый верх, правый низ, левый низ, левый верх)
    static const float cx[4] = { 1, 1, 0, 0 }, cy[4] = { 0, 1, 1, 0 };
    for (int k = 0; k < 4; k++) {
        float ox = cx[k] ? c1 : c0, oy = cy[k] ? c1 : c0;
        if (d < EDGE_A) {
            float a = (-90.0f + 90.0f * k + d / EDGE_A * 90.0f) * 0.017453293f;
            *x = ox + EDGE_R * cosf(a); *y = oy + EDGE_R * sinf(a);
            return;
        }
        d -= EDGE_A;
        float side = k == 3 ? h : EDGE_S;
        if (d < side || k == 3) {
            if (k == 0) { *x = hi; *y = c0 + d; }
            else if (k == 1) { *x = c1 - d; *y = hi; }
            else if (k == 2) { *x = lo; *y = c1 - d; }
            else { *x = c0 + d; *y = lo; }
            return;
        }
        d -= side;
    }
}

static void edge_seg(lv_layer_t *layer, const lv_area_t *c, float d0, float d1, lv_color_t col)
{
    // прямые куски — одной линией, углы — ломаной; режем по границам участков
    const float h = EDGE_S / 2.0f;
    float b[10];
    int n = 0;
    b[n++] = 0; b[n++] = h;
    for (int k = 0; k < 4; k++) { b[n] = b[n - 1] + EDGE_A; n++; if (k < 3) { b[n] = b[n - 1] + EDGE_S; n++; } }
    // b: 0, h, h+A, h+A+S, ... ; последний участок до EDGE_LEN
    for (int i = 0; i < n; i++) {
        float s0 = b[i], s1 = i + 1 < n ? b[i + 1] : EDGE_LEN;
        float a0 = d0 > s0 ? d0 : s0, a1 = d1 < s1 ? d1 : s1;
        if (a1 <= a0) continue;
        bool corner = (i % 2) == 1 && i < 9;      // нечётные участки — углы
        if (corner) {
            // угол — ломаной из коротких отрезков (дуга LVGL у отметки 0° рисовалась с мусором, сборка 179)
            int steps = (int)ceilf((a1 - a0) / 5.0f);
            if (steps < 1) steps = 1;
            lv_draw_line_dsc_t ld;
            lv_draw_line_dsc_init(&ld);
            ld.color = col; ld.width = EDGE_W; ld.round_start = 1; ld.round_end = 1;
            float px, py;
            edge_point(a0, &px, &py);
            for (int q = 1; q <= steps; q++) {
                float x, y;
                edge_point(a0 + (a1 - a0) * q / steps, &x, &y);
                ld.p1.x = c->x1 + lroundf(px); ld.p1.y = c->y1 + lroundf(py);
                ld.p2.x = c->x1 + lroundf(x); ld.p2.y = c->y1 + lroundf(y);
                lv_draw_line(layer, &ld);
                px = x; py = y;
            }
        } else {
            float x0, y0, x1, y1;
            edge_point(a0, &x0, &y0);
            edge_point(a1, &x1, &y1);
            lv_draw_line_dsc_t ld;
            lv_draw_line_dsc_init(&ld);
            ld.color = col; ld.width = EDGE_W; ld.round_start = 1; ld.round_end = 1;
            ld.p1.x = c->x1 + x0; ld.p1.y = c->y1 + y0;
            ld.p2.x = c->x1 + x1; ld.p2.y = c->y1 + y1;
            lv_draw_line(layer, &ld);
        }
    }
}

static float edge_done(void) { return F3.sec < 0 ? 0 : (F3.sec + 1) / 60.0f * EDGE_LEN; }

static void edge_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    float done = edge_done();
    if (done < EDGE_LEN) edge_seg(layer, &c, done, EDGE_LEN, C_LINE);
    if (done > 0) edge_seg(layer, &c, 0, done, C_IOS_RED);
}

// перерисовать только кусок контура между d0 и d1 (а не весь экран)
static void edge_invalidate(float d0, float d1)
{
    lv_area_t c;
    lv_obj_get_coords(F3.edge, &c);
    float mnx = 1e9f, mny = 1e9f, mxx = -1e9f, mxy = -1e9f;
    for (float d = d0;; d += 4) {
        if (d > d1) d = d1;
        float x, y;
        edge_point(d, &x, &y);
        mnx = fminf(mnx, x);
        mxx = fmaxf(mxx, x);
        mny = fminf(mny, y);
        mxy = fmaxf(mxy, y);
        if (d >= d1) break;
    }
    lv_area_t a = { c.x1 + (int)mnx - 4, c.y1 + (int)mny - 4, c.x1 + (int)mxx + 4, c.y1 + (int)mxy + 4 };
    lv_obj_invalidate_area(F3.edge, &a);
}

static void edge_set(int sec)
{
    if (sec == F3.sec) return;
    float old = edge_done();
    int prev = F3.sec;
    F3.sec = sec;
    if (prev < 0 || sec < 0 || sec < prev) {
        // новая минута: перерисовать четыре полосы по краям
        lv_area_t c;
        lv_obj_get_coords(F3.edge, &c);
        const int b = EDGE_O + EDGE_R + 6;
        lv_area_t s[4] = { { c.x1, c.y1, c.x2, c.y1 + b }, { c.x1, c.y2 - b, c.x2, c.y2 },
                           { c.x1, c.y1, c.x1 + b, c.y2 }, { c.x2 - b, c.y1, c.x2, c.y2 } };
        for (int i = 0; i < 4; i++) lv_obj_invalidate_area(F3.edge, &s[i]);
    } else {
        edge_invalidate(old, edge_done());
    }
}

static void face3_build(lv_obj_t *p)
{
    memset(&F3, 0, sizeof(F3));
    F3.sec = -1;
    F3.edge = mk_box(p);
    lv_obj_set_size(F3.edge, 480, 480);
    lv_obj_add_event_cb(F3.edge, edge_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_t *row = mk_digits(p, &F3.dg, &font_clk_thin, 82, 36, 104, C_TIME, C_TIME);
    lv_obj_align(row, LV_ALIGN_TOP_MID, 0, 108);
    F3.date = mk_label(p, &font_cube_28, C_GREY);
    lv_obj_align(F3.date, LV_ALIGN_TOP_MID, 0, 220);
    F3.line = mk_box(p);
    lv_obj_set_size(F3.line, 280, 2);
    lv_obj_set_style_bg_color(F3.line, C_LINE, 0);
    lv_obj_set_style_bg_opa(F3.line, LV_OPA_COVER, 0);
    lv_obj_align(F3.line, LV_ALIGN_TOP_MID, 0, 266);
    // «23» крупно + «.4°» мельче сверху справа — в одной строке по центру
    F3.trow = mk_box(p);
    lv_obj_set_size(F3.trow, LV_SIZE_CONTENT, 116);
    lv_obj_set_flex_flow(F3.trow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(F3.trow, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_align(F3.trow, LV_ALIGN_TOP_MID, 0, 278);
    F3.tbig = mk_label(F3.trow, &font_clk_saver, C_TEXT);
    F3.tsmall = mk_label(F3.trow, &font_cube_44, C_TEXT);
    lv_obj_set_style_pad_top(F3.tsmall, 6, 0);
    lv_obj_set_style_pad_left(F3.tsmall, 4, 0);
    F3.hum = mk_label(p, &font_cube_28, C_GREY);        // не используется: влажность в одной строке с давлением
    lv_obj_add_flag(F3.hum, LV_OBJ_FLAG_HIDDEN);
    F3.press = mk_label(p, &font_cube_28, C_GREY);      // «41%      1013 hPa ↑» по центру
    lv_label_set_recolor(F3.press, true);
    lv_obj_align(F3.press, LV_ALIGN_TOP_MID, 0, 400);
}

static void face3_update(const struct tm *tm, bool time_ok)
{
    char buf[64];
    edge_set(time_ok ? tm->tm_sec : -1);
    if (!time_ok) { set_digits(&F3.dg, "----"); lv_label_set_text(F3.date, ""); }
    else {
        snprintf(buf, sizeof(buf), "%02d%02d", tm->tm_hour, tm->tm_min);
        set_digits(&F3.dg, buf);
        int n = snprintf(buf, sizeof(buf), "%s, %d %.3s", WDAY[tm->tm_wday], tm->tm_mday, MONTH[tm->tm_mon]);
        bool usb = s_usb_btn && !lv_obj_has_flag(s_usb_btn, LV_OBJ_FLAG_HIDDEN);
        if (s_utc && !usb) {
            time_t now = time(NULL);
            struct tm u;
            gmtime_r(&now, &u);
            snprintf(buf + n, sizeof(buf) - n, "    UTC %02d:%02d", u.tm_hour, u.tm_min);
        }
        if (strcmp(lv_label_get_text(F3.date), buf) != 0) lv_label_set_text(F3.date, buf);
    }
    // температура: целая часть крупно, десятые и «°» мельче
    char big[8], small[16];
    if (sensors_env_ok()) {
        int tt = (int)lroundf(sensors_temp() * 10);
        snprintf(big, sizeof(big), "%s%d", tt < 0 ? "-" : "", abs(tt) / 10);
        snprintf(small, sizeof(small), ".%d°", abs(tt) % 10);
    } else {
        strcpy(big, "--");
        strcpy(small, "°");
    }
    if (strcmp(lv_label_get_text(F3.tbig), big) != 0) lv_label_set_text(F3.tbig, big);
    if (strcmp(lv_label_get_text(F3.tsmall), small) != 0) lv_label_set_text(F3.tsmall, small);
    char hum[16] = "";
    if (sensors_has_hum()) snprintf(hum, sizeof(hum), "%d%%      ", (int)lroundf(sensors_hum()));
    else if (!sensors_env_ok()) strcpy(hum, "--%      ");
    if (sensors_env_ok()) {
        int tr = sensors_press_trend();
        char acc[8];
        lv_color_t a = C_IOS_RED;
        snprintf(acc, sizeof(acc), "%02X%02X%02X", a.red, a.green, a.blue);
        const char *arrow = tr > 0 ? "↑" : tr < 0 ? "↓" : tr == 0 ? "→" : "";
        if (*arrow) snprintf(buf, sizeof(buf), "%s%d hPa #%s %s#", hum, (int)lroundf(sensors_press()), acc, arrow);
        else snprintf(buf, sizeof(buf), "%s%d hPa", hum, (int)lroundf(sensors_press()));
    } else {
        snprintf(buf, sizeof(buf), "%s---- hPa", hum);
    }
    if (strcmp(lv_label_get_text(F3.press), buf) != 0) lv_label_set_text(F3.press, buf);
    bool usb = s_usb_btn && !lv_obj_has_flag(s_usb_btn, LV_OBJ_FLAG_HIDDEN);
    if (usb) lv_obj_add_flag(F3.trow, LV_OBJ_FLAG_HIDDEN);       // кнопка USB-флешки встаёт на это место
    else lv_obj_remove_flag(F3.trow, LV_OBJ_FLAG_HIDDEN);
}

static void face_build(int face)
{
    if (s_face_obj) {
        lv_obj_delete(s_face_obj);
    }
    s_face_obj = mk_box(s_main);
    lv_obj_set_size(s_face_obj, 480, 480);
    lv_obj_move_background(s_face_obj);
    if (face == 0) face0_build(s_face_obj);
    else if (face == 1) face1_build(s_face_obj);
    else if (face == 3) face3_build(s_face_obj);
    else face2_build(s_face_obj);
    s_face_built = face;
    ESP_LOGI(TAG, "Clock face %d", face);
}

// Мигающее двоеточие («Минимум» и перекидные): полсекунды видно, полсекунды нет
static void blink_timer_cb(lv_timer_t *t)
{
    lv_obj_t *c = s_face_built == 1 ? F1.dg.colon : NULL;
    if (!c) return;
    struct timeval tv;
    gettimeofday(&tv, NULL);
    struct tm tm;
    lv_opa_t opa = (!clock_local(&tm) || tv.tv_usec < 500000) ? LV_OPA_COVER : LV_OPA_TRANSP;
    if (lv_obj_get_style_text_opa(c, 0) != opa) lv_obj_set_style_text_opa(c, opa, 0);
}

// ---------------------------------------------------------------- календарь
// anim = true — закрыли касанием/свайпом (удалить позже); false — сразу (пересоздание, сон)
static void cal_close(bool anim)
{
    if (!s_cal) return;
    lv_obj_t *o = s_cal;
    s_cal = NULL;
    if (anim) gone(o);
    else lv_obj_delete(o);
}

static int days_in_month(int y, int m)      // m 0..11
{
    static const int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 1 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return d[m];
}

static int dow_sun0(int y, int m, int d)     // m 0..11, 0 = воскресенье (формула Сакамото)
{
    static const int T[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 2) y--;
    return (y + y / 4 - y / 100 + y / 400 + T[m] + d) % 7;
}

static int iso_week(int y, int m, int d)     // номер недели по ISO 8601 (неделя с понедельника)
{
    int doy = d;
    for (int i = 0; i < m; i++) doy += days_in_month(y, i);
    int wd = dow_sun0(y, m, d); if (wd == 0) wd = 7;
    int w = (doy - wd + 10) / 7;
    if (w < 1) {
        int py = y - 1, j1 = dow_sun0(py, 0, 1);
        bool leap = days_in_month(py, 1) == 29;
        return (j1 == 4 || (leap && j1 == 3)) ? 53 : 52;
    }
    int j1 = dow_sun0(y, 0, 1);
    bool leap = days_in_month(y, 1) == 29;
    int weeks = (j1 == 4 || (leap && j1 == 3)) ? 53 : 52;
    return w > weeks ? 1 : w;
}

static void tap_cb(lv_event_t *e);
static void cal_open(int year, int month);

static void cal_step(int d)                  // d = +1 следующий месяц, -1 предыдущий
{
    if (!s_cal) return;
    int m = s_cal_month + d, y = s_cal_year;
    if (m > 11) { m = 0; y++; }
    if (m < 0) { m = 11; y--; }
    cal_open(y, m);
}

static void cal_step_async(void *arg) { cal_step((int)(intptr_t)arg); }

static void press_cb(lv_event_t *e);

static void cal_arrow_cb(lv_event_t *e)      // стрелки ‹ › у названия месяца
{
    if (s_gesture) { s_gesture = false; return; }   // это был свайп — он закрывает календарь
    // календарь пересоздаётся — не удаляем объект внутри его же события
    lv_async_call(cal_step_async, lv_event_get_user_data(e));
}

// Месяц листается только стрелками. Стрелка та же, а нажимать можно весь верхний угол (150×130,
// невидимо). Касание числа — перекрестие (см. cal_tap_cb), назад к часам — свайпом.
#define CAL_ZW 150
#define CAL_ZH 130
static void cal_arrow(bool right, const char *sym, int d)
{
    lv_obj_t *b = mk_box(s_cal);
    lv_obj_set_size(b, CAL_ZW, CAL_ZH);
    lv_obj_set_pos(b, right ? 480 - CAL_ZW : 0, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_opa(b, LV_OPA_50, LV_STATE_PRESSED);
    lv_obj_add_event_cb(b, press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(b, cal_arrow_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)d);
    lv_obj_t *l = mk_label(b, &font_cube_28, C_GREY);
    lv_label_set_text(l, sym);
    // на прежнем месте: центр стрелки в 50 px от края и на 52 px от верха
    lv_obj_align(l, LV_ALIGN_CENTER, right ? CAL_ZW / 2 - 50 : 50 - CAL_ZW / 2, 52 - CAL_ZH / 2);
}

// Сетка: слева колонка номеров недель, 7 столбцов по 56, строки по 52 от y 132, подписи дней на y 92
#define CAL_WW 36
#define CAL_CW 56
#define CAL_CH 52
#define CAL_XW ((480 - CAL_WW - 7 * CAL_CW) / 2)
#define CAL_X0 (CAL_XW + CAL_WW)
#define CAL_Y0 132
#define CAL_HY 92

static lv_obj_t *cal_band(void)
{
    lv_obj_t *b = mk_box(s_cal);
    lv_obj_set_style_radius(b, 14, 0);
    lv_obj_set_style_bg_color(b, C_IOS_RED, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_20, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN);
    return b;
}

// Показать перекрестие для числа d (0 — убрать)
static void cal_pick(int d)
{
    if (s_cal_pick) {                                   // вернуть прежние цвета подписям
        int i = s_cal_col0 + s_cal_pick - 1, c = i % 7, r = i / 7;
        lv_obj_set_style_text_color(s_cal_hd[c], c >= 5 ? C_DIM2 : C_GREY, 0);
        if (r < 6 && s_cal_wk[r]) lv_obj_set_style_text_color(s_cal_wk[r], C_DIM2, 0);
    }
    s_cal_pick = d;
    if (!d) {
        lv_obj_add_flag(s_cal_hb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_cal_vb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_cal_sel, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    int i = s_cal_col0 + d - 1, c = i % 7, r = i / 7;
    int x = CAL_X0 + c * CAL_CW, y = CAL_Y0 + r * CAL_CH;
    // уголок: от номера недели вправо до числа и от дня недели вниз до числа — сходятся на нём
    lv_obj_set_pos(s_cal_hb, CAL_XW - 4, y + 2);
    lv_obj_set_size(s_cal_hb, x + CAL_CW - 2 - (CAL_XW - 4), CAL_CH - 4);
    lv_obj_set_pos(s_cal_vb, x + 2, CAL_HY - 8);
    lv_obj_set_size(s_cal_vb, CAL_CW - 4, y + CAL_CH - 2 - (CAL_HY - 8));
    lv_obj_remove_flag(s_cal_hb, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_cal_vb, LV_OBJ_FLAG_HIDDEN);
    if (d == s_cal_today) lv_obj_add_flag(s_cal_sel, LV_OBJ_FLAG_HIDDEN);   // у сегодня уже свой кружок
    else {
        lv_obj_set_pos(s_cal_sel, x + (CAL_CW - 46) / 2, y + (CAL_CH - 46) / 2);
        lv_obj_remove_flag(s_cal_sel, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_style_text_color(s_cal_hd[c], C_IOS_RED, 0);
    if (r < 6 && s_cal_wk[r]) lv_obj_set_style_text_color(s_cal_wk[r], C_IOS_RED, 0);
}

// Касание в календаре: число — перекрестие (то же число ещё раз — убрать), мимо чисел — убрать.
// Календарь касанием не закрывается: только свайпом или сам, если его не трогать.
static void cal_tap_cb(lv_event_t *e)
{
    if (s_gesture) { s_gesture = false; return; }       // это был свайп
    if (alarm_ringing()) { alarm_dismiss(); return; }
    if (!ui_is_awake()) { ui_wake(); return; }
    lv_point_t p;
    lv_indev_get_point(lv_indev_active(), &p);
    int d = 0;
    if (p.x >= CAL_X0 && p.x < CAL_X0 + 7 * CAL_CW && p.y >= CAL_Y0 && p.y < CAL_Y0 + s_cal_rows * CAL_CH) {
        int i = (p.y - CAL_Y0) / CAL_CH * 7 + (p.x - CAL_X0) / CAL_CW;
        d = i - s_cal_col0 + 1;
        if (d < 1 || d > s_cal_days) d = 0;
    }
    cal_pick(d == s_cal_pick ? 0 : d);
}

static void cal_open(int year, int month)
{
    cal_close(false);
    struct tm now;
    bool ok = clock_local(&now);
    if (!ok) return;
    s_cal_year = year; s_cal_month = month;
    s_cal = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_cal);
    lv_obj_set_size(s_cal, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_cal, C_BG, 0);
    lv_obj_set_style_bg_opa(s_cal, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_cal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_cal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_cal, press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_cal, cal_tap_cb, LV_EVENT_SHORT_CLICKED, NULL);

    char buf[40];
    lv_obj_t *t = mk_label(s_cal, &font_cube_28, C_IOS_RED);
    lv_obj_set_style_text_letter_space(t, 3, 0);
    snprintf(buf, sizeof(buf), "%s %d", MONTH_UP[month], year);
    lv_label_set_text(t, buf);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 34);
    cal_arrow(false, LV_SYMBOL_LEFT, -1);
    cal_arrow(true, LV_SYMBOL_RIGHT, +1);

    static const char *HDR[] = { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" };
    // слева узкая колонка с номерами недель
    const int ww = CAL_WW, cw = CAL_CW, ch = CAL_CH, xw = CAL_XW, x0 = CAL_X0, y0 = CAL_Y0;
    int col = (dow_sun0(year, month, 1) + 6) % 7;       // день недели 1-го числа, понедельник = 0
    int n = days_in_month(year, month);
    bool this_month = now.tm_year + 1900 == year && now.tm_mon == month;
    s_cal_col0 = col;
    s_cal_days = n;
    s_cal_rows = (col + n + 6) / 7;
    s_cal_today = this_month ? now.tm_mday : 0;
    s_cal_pick = 0;
    memset(s_cal_wk, 0, sizeof(s_cal_wk));
    // перекрестие — под числами: создаём раньше них, пока скрыто
    s_cal_hb = cal_band();
    s_cal_vb = cal_band();
    s_cal_sel = mk_box(s_cal);
    lv_obj_set_size(s_cal_sel, 46, 46);
    lv_obj_set_style_radius(s_cal_sel, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_cal_sel, C_IOS_RED, 0);
    lv_obj_set_style_bg_opa(s_cal_sel, LV_OPA_50, 0);
    lv_obj_add_flag(s_cal_sel, LV_OBJ_FLAG_HIDDEN);
    for (int c = 0; c < 7; c++) {
        lv_obj_t *l = mk_label(s_cal, &font_cube_20, c >= 5 ? C_DIM2 : C_GREY);
        lv_label_set_text(l, HDR[c]);
        lv_obj_set_width(l, cw);
        lv_obj_set_pos(l, x0 + c * cw, CAL_HY);
        s_cal_hd[c] = l;
    }
    for (int d = 1, row = 0; d <= n; d++) {
        int x = x0 + col * cw, y = y0 + row * ch;
        bool today = this_month && d == now.tm_mday;
        if (col == 0 || d == 1) {                           // номер недели в начале строки
            lv_obj_t *wl = mk_label(s_cal, &font_cube_20, C_DIM2);
            snprintf(buf, sizeof(buf), "%d", iso_week(year, month, d));
            lv_label_set_text(wl, buf);
            lv_obj_set_width(wl, ww);
            lv_obj_set_pos(wl, xw, y + (ch - 22) / 2);
            if (row < 6) s_cal_wk[row] = wl;
        }
        if (today) {
            lv_obj_t *dot = mk_box(s_cal);
            lv_obj_set_size(dot, 46, 46);
            lv_obj_set_pos(dot, x + (cw - 46) / 2, y + (ch - 46) / 2);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(dot, C_IOS_RED, 0);
            lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        }
        lv_obj_t *l = mk_label(s_cal, &font_cube_28, today ? C_ON_ACC : col >= 5 ? lv_color_hex(0x8E8E93) : C_TEXT);
        snprintf(buf, sizeof(buf), "%d", d);
        lv_label_set_text(l, buf);
        lv_obj_set_width(l, cw);
        lv_obj_set_pos(l, x, y + (ch - 30) / 2);
        if (++col == 7) { col = 0; row++; }
    }
}

// ---------------------------------------------------------------- касания
static void usb_btn_cb(lv_event_t *e)
{
    storage_usb_toggle();
    lv_display_trigger_activity(NULL);
}

// Тема «Авто»: тёмная с s_thf до s_tht (время задаётся на сайте, по умолчанию 22:00–07:00)
static bool is_night(const struct tm *tm, bool ok)
{
    if (!ok || s_thf == s_tht) return false;
    int m = tm->tm_hour * 60 + tm->tm_min;
    return s_thf < s_tht ? (m >= s_thf && m < s_tht) : (m >= s_thf || m < s_tht);
}

// Авто-яркость: от Min в темноте до Max при 1000 лк и ярче, по логарифму (10 лк ≈ треть, 100 лк ≈ две трети пути).
// Ползунок в шторке при включённом авто сдвигает всю кривую (s_aboff), как на iPhone.
// Идём к цели плавно, не больше 3 % за полсекунды, и не дёргаемся из-за мелких колебаний.
static float abr_base(void)
{
    float f = log10f(sensors_lux() + 1.0f) / 3.0f;
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    return s_abmn + (s_abmx - s_abmn) * f;
}

static void abr_step(void)
{
    if (!s_abr || !sensors_lux_ok()) { s_abr_cur = -1; return; }
    float tgt = abr_base() + s_aboff;
    if (tgt < 5) tgt = 5;
    if (tgt > 100) tgt = 100;
    if (s_abr_cur < 0) { s_abr_cur = tgt; return; }
    float d = tgt - s_abr_cur;
    if (fabsf(d) < 2.0f) return;
    s_abr_cur += d > 3 ? 3 : d < -3 ? -3 : d;
}

static int bright_normal(void)
{
    return ui_bright_now();
}

// ---------------------------------------------------------------- приложения iPhone: свой значок и цвет
// (iPhone присылает только идентификатор приложения, картинку — нет; рисуем простые символы)
static void app_info(const char *id, const char **sym, lv_color_t *col, char *name, int nlen)
{
    static const struct { const char *id; const char *sym; uint32_t col; const char *name; } A[] = {
        { "ph.telegra.Telegraph",      SYM_PLANE,  0x2AABEE, "Telegram" },
        { "org.telegram",              SYM_PLANE,  0x2AABEE, "Telegram" },
        { "net.whatsapp.WhatsApp",     SYM_CHAT,   0x25D366, "WhatsApp" },
        { "com.apple.MobileSMS",       SYM_CHAT,   0x34C759, "Messages" },
        { "com.facebook.Messenger",    SYM_CHAT,   0x0A84FF, "Messenger" },
        { "com.viber",                 SYM_PHONE,  0x7360F2, "Viber" },
        { "com.apple.mobilephone",     SYM_PHONE,  0x34C759, "Phone" },
        { "com.apple.facetime",        SYM_PHONE,  0x34C759, "FaceTime" },
        { "com.apple.mobilemail",      SYM_MAIL,   0x0A84FF, "Mail" },
        { "com.google.Gmail",          SYM_MAIL,   0xEA4335, "Gmail" },
        { "com.microsoft.Office.Outlook", SYM_MAIL, 0x0078D4, "Outlook" },
        { "com.apple.mobilecal",       SYM_CAL,    0xFF3B30, "Calendar" },
        { "com.apple.reminders",       SYM_CAL,    0xFF9500, "Reminders" },
        { "com.burbn.instagram",       SYM_CAMERA, 0xE1306C, "Instagram" },
        { "com.apple.Music",           SYM_MUSIC,  0xFF375F, "Music" },
        { "com.spotify.client",        SYM_MUSIC,  0x1DB954, "Spotify" },
    };
    for (size_t i = 0; i < sizeof(A) / sizeof(A[0]); i++) {
        if (strncmp(id, A[i].id, strlen(A[i].id)) == 0) {
            *sym = A[i].sym; *col = lv_color_hex(A[i].col);
            snprintf(name, nlen, "%s", A[i].name);
            return;
        }
    }
    *sym = SYM_BELL; *col = lv_color_hex(0x636366);
    const char *dot = strrchr(id, '.');                 // com.example.MyApp → MyApp
    snprintf(name, nlen, "%s", dot ? dot + 1 : id);
}

// ---------------------------------------------------------------- пропущенные уведомления
// Каждое уведомление считается, пока не откроешь список (свайп вверх). Касание по уведомлению
// на весь экран — значит, увидел: его не считаем.
static void missed_add(const char *app)
{
    for (int i = 0; i < s_miss_cnt; i++) {
        if (!strcmp(s_miss[i].app, app)) { s_miss[i].n++; s_miss_dirty = true; return; }
    }
    if (s_miss_cnt < 4) {
        strlcpy(s_miss[s_miss_cnt].app, app, sizeof(s_miss[0].app));
        s_miss[s_miss_cnt++].n = 1;
    } else {
        s_miss_other++;
    }
    s_miss_dirty = true;
}

static void missed_sub(const char *app)
{
    for (int i = 0; i < s_miss_cnt; i++) {
        if (strcmp(s_miss[i].app, app)) continue;
        if (--s_miss[i].n <= 0) {
            memmove(&s_miss[i], &s_miss[i + 1], sizeof(s_miss[0]) * (s_miss_cnt - i - 1));
            s_miss_cnt--;
        }
        s_miss_dirty = true;
        return;
    }
}

static void missed_clear(void)
{
    if (!s_miss_cnt && !s_miss_other) return;
    s_miss_cnt = 0;
    s_miss_other = 0;
    s_miss_dirty = true;
}

static void app_info(const char *id, const char **sym, lv_color_t *col, char *name, int nlen);

// Ряд под верхней строкой: кружок цвета приложения с белым значком и число
static void missed_draw(void)
{
    s_miss_dirty = false;
    if (!s_miss_row) return;
    lv_obj_clean(s_miss_row);
    for (int i = 0; i < s_miss_cnt; i++) {
        const char *sym; lv_color_t col; char name[24];
        app_info(s_miss[i].app, &sym, &col, name, sizeof(name));
        lv_obj_t *c = mk_box(s_miss_row);
        lv_obj_set_size(c, 30, 30);
        lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(c, col, 0);
        lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        lv_obj_t *ic = mk_label(c, &font_sym_18, lv_color_white());
        lv_label_set_text(ic, sym);
        lv_obj_center(ic);
        lv_obj_t *n = mk_label(s_miss_row, &font_cube_20, C_MUTED);
        lv_label_set_text_fmt(n, "%d", s_miss[i].n);
        lv_obj_set_style_pad_right(n, 10, 0);
    }
    if (s_miss_other) {
        lv_obj_t *n = mk_label(s_miss_row, &font_cube_20, C_MUTED);
        lv_label_set_text_fmt(n, "+%d", s_miss_other);
    }
    if (s_miss_cnt || s_miss_other) lv_obj_remove_flag(s_miss_row, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_miss_row, LV_OBJ_FLAG_HIDDEN);
}

// ---------------------------------------------------------------- уровень Wi-Fi: значок из 3 дуг
static lv_obj_t *wsig_arc(lv_obj_t *p, int r)
{
    lv_obj_t *a = lv_arc_create(p);
    lv_obj_set_size(a, 2 * r, 2 * r);
    lv_obj_set_pos(a, 18 - r, 22 - r);                  // общий центр (18, 22) — внизу значка
    lv_arc_set_bg_angles(a, 225, 315);                  // верхняя четверть, «веер» вверх
    lv_arc_set_range(a, 0, 1);
    lv_arc_set_value(a, 0);
    lv_obj_remove_style(a, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(a, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(a, 0, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(a, LV_OPA_TRANSP, LV_PART_INDICATOR);
    return a;
}

static void wsig_build(lv_obj_t *p)
{
    s_wsig = mk_box(p);
    lv_obj_set_size(s_wsig, 36, 24);
    lv_obj_t *dot = mk_box(s_wsig);
    lv_obj_set_size(dot, 5, 5);
    lv_obj_set_pos(dot, 16, 18);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, C_MUTED, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    s_wsig_arc[0] = wsig_arc(s_wsig, 8);
    s_wsig_arc[1] = wsig_arc(s_wsig, 13);
    s_wsig_arc[2] = wsig_arc(s_wsig, 18);
    lv_obj_add_flag(s_wsig, LV_OBJ_FLAG_HIDDEN);
    s_wlvl = -1;
}

// Bluetooth справа от Wi-Fi: iPhone подключён — обычный значок (цвет как у Wi-Fi); Bluetooth включён, а
// iPhone нет (или кубик сам выключил Bluetooth после сбоев) — перечёркнутый; выключил сам — значка нет.
static lv_obj_t *s_bt, *l_bt_sym, *s_bt_cut, *s_bt_slash;
static int s_bt_st = -1;
static const lv_point_precise_t s_bt_pts[2] = { { 3, 3 }, { 21, 23 } };

static lv_obj_t *bt_line(lv_obj_t *p, int w)
{
    lv_obj_t *l = lv_line_create(p);
    lv_line_set_points(l, s_bt_pts, 2);
    lv_obj_set_style_line_width(l, w, 0);
    lv_obj_set_style_line_rounded(l, true, 0);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

static void bt_build(lv_obj_t *p)
{
    s_bt = mk_box(p);
    lv_obj_set_size(s_bt, 24, 26);                     // сразу за значком Wi-Fi (строка s_srow сама ставит по порядку)
    l_bt_sym = mk_label(s_bt, &font_cube_20, C_MUTED);
    lv_label_set_text(l_bt_sym, LV_SYMBOL_BLUETOOTH);
    lv_obj_center(l_bt_sym);
    s_bt_cut = bt_line(s_bt, 7);                       // зазор вокруг черты, как у iPhone
    s_bt_slash = bt_line(s_bt, 3);
    lv_obj_add_flag(s_bt, LV_OBJ_FLAG_HIDDEN);
    s_bt_st = -1;
}

// 0 — не показывать, 1 — iPhone подключён, 2 — перечёркнутый
static void bt_set(int v)
{
    if (!s_bt || v == s_bt_st) return;
    s_bt_st = v;
    if (!v) { lv_obj_add_flag(s_bt, LV_OBJ_FLAG_HIDDEN); return; }
    lv_obj_remove_flag(s_bt, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_text_color(l_bt_sym, C_MUTED, 0);
    lv_obj_set_style_line_color(s_bt_cut, C_BG, 0);
    lv_obj_set_style_line_color(s_bt_slash, C_MUTED, 0);
    if (v == 2) { lv_obj_remove_flag(s_bt_cut, LV_OBJ_FLAG_HIDDEN); lv_obj_remove_flag(s_bt_slash, LV_OBJ_FLAG_HIDDEN); }
    else { lv_obj_add_flag(s_bt_cut, LV_OBJ_FLAG_HIDDEN); lv_obj_add_flag(s_bt_slash, LV_OBJ_FLAG_HIDDEN); }
}

// 3 — отлично/хорошо (от -60 dBm), 2 — средне (от -70), 1 — слабо; 0 — значок не нужен
static void wsig_set(int lvl)
{
    if (!s_wsig || lvl == s_wlvl) return;
    s_wlvl = lvl;
    if (!lvl) { lv_obj_add_flag(s_wsig, LV_OBJ_FLAG_HIDDEN); return; }
    lv_obj_remove_flag(s_wsig, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < 3; i++)
        lv_obj_set_style_arc_color(s_wsig_arc[i], i < lvl ? C_MUTED : C_LINE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(lv_obj_get_child(s_wsig, 0), C_MUTED, 0);
}

// ---------------------------------------------------------------- уведомление на весь экран
static uint32_t s_nt_call;                    // входящий звонок на экране (номер уведомления iPhone), 0 — нет

static void nt_close(void)
{
    if (!s_nt) return;
    lv_obj_delete(s_nt);
    s_nt = NULL;
    s_nt_call = 0;
}

static void missed_sub(const char *app);
static void nt_tap_cb(lv_event_t *e) { missed_sub(s_nt_app); nt_close(); s_back = 0; }

static void call_btn_cb(lv_event_t *e)        // «Принять» / «Отклонить» — команда iPhone, экран закрывается
{
    ble_call_action(s_nt_call, lv_event_get_user_data(e) != NULL);
    nt_close();
    s_back = 0;
}

static void call_btn(lv_obj_t *p, bool accept)
{
    lv_obj_t *b = mk_box(p);
    lv_obj_set_size(b, 104, 104);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(accept ? 0x34C759 : 0xFF3B30), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(b, 16);
    lv_obj_add_event_cb(b, call_btn_cb, LV_EVENT_CLICKED, accept ? (void *)1 : NULL);
    lv_obj_align(b, LV_ALIGN_BOTTOM_MID, accept ? 110 : -110, -76);
    lv_obj_t *ic = mk_label(b, &font_sym_56, lv_color_white());
    lv_label_set_text(ic, SYM_PHONE);
    lv_obj_center(ic);
    if (!accept) {                                // трубка «положена» — как на iPhone
        lv_obj_set_style_transform_pivot_x(ic, LV_PCT(50), 0);
        lv_obj_set_style_transform_pivot_y(ic, LV_PCT(50), 0);
        lv_obj_set_style_transform_rotation(ic, 2250, 0);
    }
    lv_obj_t *l = mk_label(p, &font_cube_20, C_GREY);
    lv_label_set_text(l, accept ? "Accept" : "Decline");
    lv_obj_align_to(l, b, LV_ALIGN_OUT_BOTTOM_MID, 0, 10);
}

// Входящий звонок: значок, «Incoming call», имя звонящего и две кнопки. Висит, пока звонок идёт
// (до CALL_SHOW_MS); тап мимо кнопок окно не закрывает, чтобы случайно не потерять кнопки.
static void call_show(const ble_ntf_t *n)
{
    nt_close();
    strlcpy(s_nt_app, n->app, sizeof(s_nt_app));
    s_nt_call = n->uid;
    s_nt = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_nt);
    lv_obj_set_size(s_nt, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_nt, C_BG, 0);
    lv_obj_set_style_bg_opa(s_nt, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_nt, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_nt, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *c = mk_box(s_nt);
    lv_obj_set_size(c, 96, 96);
    lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(c, lv_color_hex(0x34C759), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_align(c, LV_ALIGN_TOP_MID, 0, 40);
    lv_obj_t *ic = mk_label(c, &font_sym_56, lv_color_white());
    lv_label_set_text(ic, SYM_PHONE);
    lv_obj_center(ic);
    lv_obj_t *an = mk_label(s_nt, &font_cube_20, C_GREY);
    lv_label_set_text(an, "Incoming call");
    lv_obj_align(an, LV_ALIGN_TOP_MID, 0, 150);
    lv_obj_t *t = mk_label(s_nt, &font_cube_28, C_TEXT);          // с русскими буквами (34 — только латиница)
    lv_label_set_text(t, n->title[0] ? n->title : "Unknown");
    lv_obj_set_width(t, 420);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 186);
    call_btn(s_nt, false);
    call_btn(s_nt, true);
}

// ---------------------------------------------------------------- экран до/после уведомления
// Уведомление или «Файл получен» будят экран (и ночью, только тусклее). Если до этого экран спал
// (приглушён, погашен по таймеру или кнопкой PWR), то после автозакрытия он сразу возвращается в сон.
static int sleep_state(void) { return s_screen_off ? 3 : s_sleep; }

static void overlay_wake(void)
{
    if (!s_nt && !s_fr) s_back = sleep_state();
    s_screen_off = false;
    s_ovr = 0;
    s_sleep = 0;
    lv_display_trigger_activity(NULL);
}

static void overlay_done(void)               // окно закрылось само
{
    if (s_nt || s_fr) return;
    if (s_back == 3) s_screen_off = true;
    else if (s_back) { s_ovr = s_back; s_ovr_ms = app_millis(); }
    s_back = 0;
}

static void nt_show(const ble_ntf_t *n, int mode)
{
    nt_close();
    strlcpy(s_nt_app, n->app, sizeof(s_nt_app));
    const char *sym; lv_color_t col; char name[24];
    app_info(n->app, &sym, &col, name, sizeof(name));
    s_nt = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_nt);
    lv_obj_set_size(s_nt, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_nt, C_BG, 0);
    lv_obj_set_style_bg_opa(s_nt, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_nt, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_nt, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_nt, nt_tap_cb, LV_EVENT_CLICKED, NULL);
    int d = mode == 0 ? 230 : 112;
    lv_obj_t *c = mk_box(s_nt);
    lv_obj_set_size(c, d, d);
    lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(c, col, 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_t *ic = mk_label(c, mode == 0 ? &font_sym_100 : &font_sym_56, lv_color_white());
    lv_label_set_text(ic, sym);
    lv_obj_center(ic);
    lv_obj_t *an = mk_label(s_nt, &font_cube_20, C_GREY);
    lv_label_set_text(an, name);
    if (mode == 0) {                                     // только значок
        lv_obj_align(c, LV_ALIGN_CENTER, 0, -20);
        lv_obj_align_to(an, c, LV_ALIGN_OUT_BOTTOM_MID, 0, 22);
        return;
    }
    lv_obj_align(c, LV_ALIGN_TOP_MID, 0, 44);            // значок + текст
    lv_obj_align(an, LV_ALIGN_TOP_MID, 0, 166);
    lv_obj_t *t = mk_label(s_nt, &font_cube_28, C_TEXT);
    lv_label_set_text(t, n->title[0] ? n->title : name);
    lv_obj_set_width(t, 420);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 200);
    lv_obj_t *m = mk_label(s_nt, &font_cube_28, C_MSG);
    lv_label_set_text(m, n->msg);
    lv_obj_set_size(m, 420, 35 * 4);
    lv_label_set_long_mode(m, LV_LABEL_LONG_DOT);
    lv_obj_align(m, LV_ALIGN_TOP_MID, 0, 246);
}

// ---------------------------------------------------------------- «Файл получен»
// Зелёный круг с рисующейся галочкой, имя файла и значок источника (телефон / компьютер), ~3 с.
static portMUX_TYPE s_fr_mux = portMUX_INITIALIZER_UNLOCKED;
static struct { int n; bool phone; char name[64]; } s_fr_pend;
static lv_point_precise_t s_fr_pts[3];
static char s_fr_name[64];

static void utf8_trim(char *t)                // не оставлять обрезанную русскую букву в конце
{
    size_t n = strlen(t), i = n;
    while (i > 0 && ((unsigned char)t[i - 1] & 0xC0) == 0x80) i--;
    if (i == 0) return;
    unsigned char c = (unsigned char)t[i - 1];
    size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    if (n - (i - 1) < need) t[i - 1] = 0;
}

static int s_newf;                            // новых файлов (значок на часах), сбрасывает список файлов на странице

void ui_newfiles_clear(void)
{
    portENTER_CRITICAL(&s_fr_mux);
    s_newf = 0;
    portEXIT_CRITICAL(&s_fr_mux);
}

void ui_file_received(const char *name, bool phone)       // из задач веб-сервера и USB
{
    if (!name) return;
    if (!s_frcv) {
        portENTER_CRITICAL(&s_fr_mux);
        s_newf++;
        portEXIT_CRITICAL(&s_fr_mux);
        return;
    }
    const char *b = strrchr(name, '/');
    if (b) name = b + 1;
    char tmp[64];
    strlcpy(tmp, name, sizeof(tmp));
    utf8_trim(tmp);
    portENTER_CRITICAL(&s_fr_mux);
    s_newf++;
    s_fr_pend.n++;
    s_fr_pend.phone = phone;
    memcpy(s_fr_pend.name, tmp, sizeof(tmp));
    portEXIT_CRITICAL(&s_fr_mux);
}

void ui_text_received(bool phone)                          // «Send text» на странице — та же галочка
{
    if (!s_frcv) return;
    portENTER_CRITICAL(&s_fr_mux);
    s_fr_pend.n++;
    s_fr_pend.phone = phone;
    strlcpy(s_fr_pend.name, "Text received", sizeof(s_fr_pend.name));
    portEXIT_CRITICAL(&s_fr_mux);
}

static void fr_close(void)
{
    if (!s_fr) return;
    lv_obj_delete(s_fr);                      // анимации детей удаляются вместе с ними
    s_fr = NULL; l_fr_name = NULL; l_fr_icon = NULL; s_fr_check = NULL;
}

static void fr_tap_cb(lv_event_t *e) { fr_close(); s_back = 0; }

static void fr_circle_anim(void *o, int32_t v) { lv_obj_set_size(o, v, v); }

static void fr_check_anim(void *o, int32_t v)          // v 0..1000: сначала короткий штрих, потом длинный
{
    static const int X[3] = { 48, 75, 124 }, Y[3] = { 90, 117, 62 };
    int n;
    s_fr_pts[0].x = X[0]; s_fr_pts[0].y = Y[0];
    if (v <= 350) {
        s_fr_pts[1].x = X[0] + (X[1] - X[0]) * v / 350;
        s_fr_pts[1].y = Y[0] + (Y[1] - Y[0]) * v / 350;
        n = 2;
    } else {
        s_fr_pts[1].x = X[1]; s_fr_pts[1].y = Y[1];
        s_fr_pts[2].x = X[1] + (X[2] - X[1]) * (v - 350) / 650;
        s_fr_pts[2].y = Y[1] + (Y[2] - Y[1]) * (v - 350) / 650;
        n = 3;
    }
    lv_line_set_points(o, s_fr_pts, n);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void fr_text(bool phone)
{
    char buf[80];
    if (s_fr_count > 1 && strcmp(s_fr_name, "Text received") != 0) snprintf(buf, sizeof(buf), "%d files", s_fr_count);
    else snprintf(buf, sizeof(buf), "%s", s_fr_name);
    lv_label_set_text(l_fr_name, buf);
    lv_label_set_text(l_fr_icon, phone ? "\xEF\x8F\x8D" : "\xEF\x84\x89");   // F3CD телефон, F109 ноутбук
}

static void fr_show(bool phone)
{
    if (s_fr) { fr_text(phone); return; }     // ещё файлы, пока окно открыто — только счётчик
    s_fr = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_fr);
    lv_obj_set_size(s_fr, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_fr, C_BG, 0);
    lv_obj_set_style_bg_opa(s_fr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_fr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_fr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_fr, fr_tap_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *c = mk_box(s_fr);
    lv_obj_set_size(c, 40, 40);
    lv_obj_align(c, LV_ALIGN_CENTER, 0, -40);
    lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(c, lv_color_hex(0x30D158), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, c);
    lv_anim_set_exec_cb(&a, fr_circle_anim);
    lv_anim_set_values(&a, 40, 170);
    lv_anim_set_duration(&a, 220);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);

    s_fr_check = lv_line_create(s_fr);
    lv_obj_remove_flag(s_fr_check, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(s_fr_check, 155, 115);               // там, где круг станет 170×170
    lv_obj_set_size(s_fr_check, 170, 170);
    lv_obj_set_style_line_width(s_fr_check, 14, 0);
    lv_obj_set_style_line_rounded(s_fr_check, true, 0);
    lv_obj_set_style_line_color(s_fr_check, lv_color_white(), 0);
    lv_obj_add_flag(s_fr_check, LV_OBJ_FLAG_HIDDEN);
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_fr_check);
    lv_anim_set_exec_cb(&a, fr_check_anim);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_delay(&a, 200);
    lv_anim_set_duration(&a, 380);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);

    l_fr_icon = mk_label(s_fr, &font_sym_34, C_GREY);          // откуда: телефон или компьютер
    lv_obj_align(l_fr_icon, LV_ALIGN_TOP_MID, 0, 302);
    l_fr_name = mk_label(s_fr, &font_cube_28, C_TEXT);
    lv_obj_set_width(l_fr_name, 400);
    lv_label_set_long_mode(l_fr_name, LV_LABEL_LONG_DOT);
    lv_obj_align(l_fr_name, LV_ALIGN_TOP_MID, 0, 352);
    fr_text(phone);
}

// ---------------------------------------------------------------- плеер (музыка с iPhone)
static void pl_btn_cb(lv_event_t *e)
{
    int cmd = (int)(intptr_t)lv_event_get_user_data(e);
    ble_music_cmd(cmd);
    if (cmd == 2 && P.play) {                            // сразу меняем значок, не дожидаясь iPhone
        bool playing = strcmp(lv_label_get_text(P.play), SYM_PAUSE) == 0;
        lv_label_set_text(P.play, playing ? SYM_PLAY : SYM_PAUSE);
    }
}

static lv_obj_t *pl_btn(lv_obj_t *p, int cx, int cy, int w, int h, const char *sym, int cmd, bool round)
{
    lv_obj_t *b = mk_box(p);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, cx - w / 2, cy - h / 2);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, pl_btn_cb, LV_EVENT_CLICKED, (void *)(intptr_t)cmd);
    lv_obj_set_style_opa(b, LV_OPA_60, LV_STATE_PRESSED);
    if (round) {
        lv_obj_t *c = mk_box(b);
        lv_obj_set_size(c, 92, 92);
        lv_obj_center(c);
        lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(c, C_STRONG, 0);
        lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    }
    lv_obj_t *l = mk_label(b, &font_sym_56, round ? C_ON_STRONG : C_STRONG);
    lv_label_set_text(l, sym);
    lv_obj_center(l);
    return l;
}

// anim = true — закрыли свайпом (удалить позже); false — сразу (пересоздание при смене вида/темы)
static void pl_close(bool anim)
{
    if (!s_pl) return;
    lv_obj_t *o = s_pl;
    s_pl = NULL;
    s_pl_auto = false;
    memset(&P, 0, sizeof(P));
    if (anim) gone(o);
    else lv_obj_delete(o);
}

static int vol_steps(float v);
static uint32_t s_volsl_ms;               // когда отпустили ползунок громкости плеера

static void pl_vol_cb(lv_event_t *e)      // «Кольцо»: отпустили ползунок — iPhone делает столько шагов громкости
{
    ble_music_t m;
    ble_music_get(&m);
    s_volsl_ms = app_millis();
    if (!m.connected || !m.ams) return;
    ble_music_vol_steps(lv_slider_get_value(P.volsl) - vol_steps(m.volume));
}

// Невидимая зона над ползунком: вся свободная полоса справа до края экрана. Палец в зоне — уровень
// считаем по высоте самой полоски (выше неё — максимум, ниже — ноль), так что полоска идёт за пальцем.
static void pl_volz_cb(lv_event_t *e)
{
    if (!P.volsl) return;
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_RELEASED || c == LV_EVENT_PRESS_LOST) { pl_vol_cb(e); return; }
    lv_point_t pt;
    lv_indev_get_point(lv_indev_active(), &pt);
    lv_area_t a;
    lv_obj_get_coords(P.volsl, &a);
    int h = lv_area_get_height(&a);
    if (h <= 0) return;
    int v = ((a.y2 - pt.y) * 16 + h / 2) / h;
    v = v < 0 ? 0 : v > 16 ? 16 : v;
    if (lv_slider_get_value(P.volsl) != v) lv_slider_set_value(P.volsl, v, LV_ANIM_OFF);
}

// постоянный ползунок громкости справа: тонкая полоска (вид прежний), а нажимать можно широкую полосу
// zx..480 по ширине и zy..zy+zh по высоте (не заходя на кнопки и подписи)
static void pl_volsl(lv_obj_t *b, int x, int y, int h, int zx, int zy, int zh)
{
    P.volsl = lv_slider_create(b);
    lv_obj_set_size(P.volsl, 10, h);
    lv_obj_set_pos(P.volsl, x, y);
    lv_slider_set_range(P.volsl, 0, 16);
    lv_slider_set_value(P.volsl, 8, LV_ANIM_OFF);
    lv_obj_set_style_radius(P.volsl, 5, LV_PART_MAIN);
    lv_obj_set_style_radius(P.volsl, 5, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(P.volsl, C_LINE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(P.volsl, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(P.volsl, C_STRONG, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(P.volsl, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(P.volsl, 0, LV_PART_KNOB);
    lv_obj_remove_flag(P.volsl, LV_OBJ_FLAG_CLICKABLE);         // нажимают зону поверх
    P.volz = mk_box(b);
    lv_obj_set_size(P.volz, 480 - zx, zh);
    lv_obj_set_pos(P.volz, zx, zy);
    lv_obj_add_flag(P.volz, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(P.volz, LV_OBJ_FLAG_GESTURE_BUBBLE);     // вверх/вниз по ней — не шторка и не список
    lv_obj_add_event_cb(P.volz, pl_volz_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(P.volz, pl_volz_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(P.volz, pl_volz_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(P.volz, pl_volz_cb, LV_EVENT_PRESS_LOST, NULL);
}

static void pl_open(void)
{
    bool au = s_pl_auto;                  // перерисовка (тема, вид) — плеер остаётся «сам открытым»
    pl_close(false);
    s_pl_auto = au;
    ble_cfg_t cfg;
    ble_cfg_get(&cfg);
    s_pl_style = cfg.pstyle;
    s_pl = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_pl);
    lv_obj_set_size(s_pl, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_pl, C_BG, 0);
    lv_obj_set_style_bg_opa(s_pl, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_pl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_pl, LV_OBJ_FLAG_CLICKABLE);

    P.msg = mk_label(s_pl, &font_cube_28, C_GREY);
    lv_obj_set_width(P.msg, 400);
    lv_label_set_long_mode(P.msg, LV_LABEL_LONG_WRAP);
    lv_obj_align(P.msg, LV_ALIGN_CENTER, 0, 0);

    P.body = mk_box(s_pl);
    lv_obj_set_size(P.body, 480, 480);
    lv_obj_t *b = P.body;
    if (s_pl_style == 0) {                               // «Кольцо»
        P.app = mk_label(b, &font_cube_20, C_IOS_RED);
        lv_obj_set_pos(P.app, 44, 30);
        P.arc = lv_arc_create(b);
        lv_obj_set_size(P.arc, 300, 300);
        lv_obj_set_pos(P.arc, 90, 52);
        lv_arc_set_rotation(P.arc, 270);
        lv_arc_set_bg_angles(P.arc, 0, 360);
        lv_arc_set_range(P.arc, 0, 1000);
        lv_arc_set_value(P.arc, 0);
        lv_obj_remove_style(P.arc, NULL, LV_PART_KNOB);
        lv_obj_remove_flag(P.arc, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_arc_width(P.arc, 6, LV_PART_MAIN);
        lv_obj_set_style_arc_width(P.arc, 6, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(P.arc, C_CARD, LV_PART_MAIN);
        lv_obj_set_style_arc_color(P.arc, C_IOS_RED, LV_PART_INDICATOR);
        P.clock = mk_label(b, &font_clk_64, C_TEXT);                // в центре кольца — который час
        lv_obj_align(P.clock, LV_ALIGN_TOP_MID, 0, 116);
        P.time = mk_label(b, &font_cube_20, C_DIM2);                // под ним «0:50 / 4:08»
        lv_obj_align(P.time, LV_ALIGN_TOP_MID, 0, 170);
        P.title = mk_label(b, &font_cube_28, C_TEXT);
        lv_obj_set_width(P.title, 236);
        lv_label_set_long_mode(P.title, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_align(P.title, LV_ALIGN_TOP_MID, 0, 206);
        P.artist = mk_label(b, &font_cube_20, C_GREY);
        lv_obj_set_width(P.artist, 220);
        lv_label_set_long_mode(P.artist, LV_LABEL_LONG_DOT);
        lv_obj_align(P.artist, LV_ALIGN_TOP_MID, 0, 246);
        pl_btn(b, 112, 414, 120, 110, SYM_PREV, 4, false);
        P.play = pl_btn(b, 240, 414, 120, 110, SYM_PAUSE, 2, true);
        pl_btn(b, 368, 414, 120, 110, SYM_NEXT, 3, false);
        pl_volsl(b, 436, 110, 220, 400, 30, 322);          // зона до кнопки «вперёд» (она с y 359)
    } else if (s_pl_style == 2) {                        // «Часы»: крупное время сверху, плеер на карточке
        // часы — прямо на экране плеера: видны, даже когда музыка не играет
        P.clock = mk_label(s_pl, &font_clk_thin, C_TEXT);           // Inter 200, 132 px, как у циферблата iOS
        lv_obj_align(P.clock, LV_ALIGN_TOP_MID, 0, 52);
        lv_obj_align(P.msg, LV_ALIGN_CENTER, 0, 90);
        lv_obj_t *card = mk_box(b);
        lv_obj_set_size(card, 392, 252);             // справа место под ползунок громкости
        lv_obj_set_pos(card, 20, 202);
        lv_obj_set_style_radius(card, 24, 0);
        lv_obj_set_style_bg_color(card, C_CARD, 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        P.title = mk_label(b, &font_cube_28, C_TEXT);               // одна строка, длинное — бегущей строкой
        lv_obj_set_width(P.title, 344);
        lv_label_set_long_mode(P.title, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_align(P.title, LV_ALIGN_TOP_MID, -24, 222);
        P.artist = mk_label(b, &font_cube_20, C_GREY);              // одна строка с «…»
        lv_obj_set_size(P.artist, 330, lv_font_get_line_height(&font_cube_20));
        lv_label_set_long_mode(P.artist, LV_LABEL_LONG_DOT);
        lv_obj_align(P.artist, LV_ALIGN_TOP_MID, -24, 264);
        P.bar = lv_bar_create(b);
        lv_obj_set_size(P.bar, 312, 6);
        lv_obj_set_pos(P.bar, 60, 304);
        lv_bar_set_range(P.bar, 0, 1000);
        lv_obj_set_style_bg_color(P.bar, TH(0x4A4A4E, 0xC7C7CC), LV_PART_MAIN);   // дорожка заметнее на карточке
        lv_obj_set_style_bg_color(P.bar, C_IOS_RED, LV_PART_INDICATOR);
        // прошло / осталось — одинаковые рамки на одной линии
        P.time = mk_label(b, &font_cube_20, C_MUTED);
        lv_obj_set_size(P.time, 150, lv_font_get_line_height(&font_cube_20));
        lv_obj_set_pos(P.time, 60, 318);
        P.left = mk_label(b, &font_cube_20, C_MUTED);
        lv_obj_set_size(P.left, 150, lv_font_get_line_height(&font_cube_20));
        lv_obj_set_style_text_align(P.left, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(P.left, 372 - 150, 318);
        pl_btn(b, 108, 398, 120, 96, SYM_PREV, 4, false);
        P.play = pl_btn(b, 216, 398, 110, 96, SYM_PAUSE, 2, true);
        pl_btn(b, 324, 398, 120, 96, SYM_NEXT, 3, false);
        pl_volsl(b, 440, 212, 220, 414, 140, 330);
    } else {                                             // «Карточка»
        P.clock = mk_label(b, &font_cube_20, C_MUTED);
        lv_obj_set_pos(P.clock, 44, 30);
        P.app = mk_label(b, &font_cube_20, C_MUTED);
        lv_obj_align(P.app, LV_ALIGN_TOP_RIGHT, -44, 30);
        lv_obj_t *sq = mk_box(b);
        lv_obj_set_size(sq, 116, 116);
        lv_obj_set_pos(sq, 44, 84);
        lv_obj_set_style_radius(sq, 26, 0);
        lv_obj_set_style_bg_color(sq, C_IOS_RED, 0);
        lv_obj_set_style_bg_grad_color(sq, lv_color_darken(C_IOS_RED, LV_OPA_50), 0);
        lv_obj_set_style_bg_grad_dir(sq, LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_bg_opa(sq, LV_OPA_COVER, 0);
        lv_obj_t *ic = mk_label(sq, &font_sym_56, lv_color_white());
        lv_label_set_text(ic, SYM_MUSIC);
        lv_obj_center(ic);
        P.title = mk_label(b, &font_cube_28, C_TEXT);
        lv_obj_set_size(P.title, 222, 72);
        lv_label_set_long_mode(P.title, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(P.title, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_pos(P.title, 180, 90);
        P.artist = mk_label(b, &font_cube_20, C_GREY);
        lv_obj_set_width(P.artist, 222);
        lv_label_set_long_mode(P.artist, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(P.artist, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_pos(P.artist, 180, 168);
        P.bar = lv_bar_create(b);
        lv_obj_set_size(P.bar, 352, 8);
        lv_obj_set_pos(P.bar, 44, 252);
        lv_bar_set_range(P.bar, 0, 1000);
        lv_obj_set_style_bg_color(P.bar, C_LINE, LV_PART_MAIN);
        lv_obj_set_style_bg_color(P.bar, C_STRONG, LV_PART_INDICATOR);
        P.time = mk_label(b, &font_cube_20, C_MUTED);
        lv_obj_set_pos(P.time, 44, 272);
        P.left = mk_label(b, &font_cube_20, C_MUTED);
        lv_obj_align(P.left, LV_ALIGN_TOP_RIGHT, -84, 272);
        pl_btn(b, 112, 392, 130, 120, SYM_PREV, 4, false);
        P.play = pl_btn(b, 240, 392, 130, 120, SYM_PAUSE, 2, false);
        pl_btn(b, 368, 392, 130, 120, SYM_NEXT, 3, false);
        pl_volsl(b, 440, 84, 216, 406, 60, 266);           // под названием приложения, над кнопкой «вперёд»
    }
    if (!P.volsl) {                      // (во всех видах громкость — постоянным ползунком)
        // полоска громкости справа (видна 2 с после нажатия KEY/BOOT)
        P.vol = mk_box(s_pl);
        lv_obj_set_size(P.vol, 8, 240);
        lv_obj_set_pos(P.vol, 462, 120);
        lv_obj_set_style_radius(P.vol, 4, 0);
        lv_obj_set_style_bg_color(P.vol, C_CARD, 0);
        lv_obj_set_style_bg_opa(P.vol, LV_OPA_COVER, 0);
        lv_obj_set_style_clip_corner(P.vol, true, 0);
        P.vol_ind = mk_box(P.vol);
        lv_obj_set_width(P.vol_ind, 8);
        lv_obj_set_style_bg_color(P.vol_ind, C_STRONG, 0);
        lv_obj_set_style_bg_opa(P.vol_ind, LV_OPA_COVER, 0);
        lv_obj_add_flag(P.vol, LV_OBJ_FLAG_HIDDEN);
    }
}

static void fmt_t(char *b, int n, float sec)
{
    int s = sec < 0 ? 0 : (int)sec;
    snprintf(b, n, "%d:%02d", s / 60, s % 60);
}

static void pl_update(const struct tm *tm, bool time_ok)
{
    ble_music_t m;
    ble_music_get(&m);
    char buf[48];
    const char *msg = NULL;
    if (!ble_enabled()) msg = "Bluetooth is off.\nTurn it on in the CubiX menu\non the CubiX page";
    else if (!m.connected) msg = LV_SYMBOL_BLUETOOTH "  Not connected\n\niPhone: Settings \xE2\x86\x92 Bluetooth \xE2\x86\x92 CubiX";
    else if (!m.title[0]) msg = LV_SYMBOL_AUDIO "  Nothing playing";
    if (msg) {
        lv_label_set_text(P.msg, msg);
        lv_obj_remove_flag(P.msg, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(P.body, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(P.msg, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(P.body, LV_OBJ_FLAG_HIDDEN);
    }
    if (time_ok) { snprintf(buf, sizeof(buf), "%02d:%02d", tm->tm_hour, tm->tm_min); lv_label_set_text(P.clock, buf); }
    if (P.app) {
        if (s_pl_style == 0) snprintf(buf, sizeof(buf), LV_SYMBOL_AUDIO " %s", m.player[0] ? m.player : "Music");
        else snprintf(buf, sizeof(buf), "%s", m.player);
        lv_label_set_text(P.app, buf);
    }
    if (strcmp(lv_label_get_text(P.title), m.title) != 0) lv_label_set_text(P.title, m.title);
    if (strcmp(lv_label_get_text(P.artist), m.artist) != 0) lv_label_set_text(P.artist, m.artist);
    float el = m.elapsed + (m.state == 1 ? (app_millis() - m.stamp_ms) / 1000.0f * (m.rate > 0 ? m.rate : 1) : 0);
    if (m.duration > 0 && el > m.duration) el = m.duration;
    int prog = m.duration > 0 ? (int)(el * 1000 / m.duration) : 0;
    fmt_t(buf, sizeof(buf), el);
    char t2[24];
    fmt_t(t2, sizeof(t2), m.duration);
    if (s_pl_style == 0) {                                // «Кольцо»: «0:50 / 4:08» под часами
        char t1[24];
        strlcpy(t1, buf, sizeof(t1));
        snprintf(buf, sizeof(buf), "%s / %s", t1, t2);
        lv_label_set_text(P.time, buf);
        lv_arc_set_value(P.arc, prog);
    } else {
        lv_label_set_text(P.time, buf);
        fmt_t(t2, sizeof(t2), m.duration - el);
        snprintf(buf, sizeof(buf), "-%s", t2);
        lv_label_set_text(P.left, buf);
        lv_bar_set_value(P.bar, prog, LV_ANIM_OFF);
    }
    lv_label_set_text(P.play, m.state == 1 ? SYM_PAUSE : SYM_PLAY);
    if (P.volsl) {                       // «Кольцо»: ползунок следует за громкостью iPhone (кроме момента, когда его тянут)
        if (m.volume >= 0 && !(P.volz && lv_obj_has_state(P.volz, LV_STATE_PRESSED)) && app_millis() - s_volsl_ms > 1500)
            lv_slider_set_value(P.volsl, vol_steps(m.volume), LV_ANIM_OFF);
        return;
    }
    bool vol = m.volume >= 0 && app_millis() - m.volume_ms < 2000;
    if (vol) {
        int h = (int)(m.volume * 240);
        lv_obj_set_height(P.vol_ind, h);
        lv_obj_set_y(P.vol_ind, 240 - h);
        lv_obj_remove_flag(P.vol, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(P.vol, LV_OBJ_FLAG_HIDDEN);
    }
}

bool ui_player_open(void) { return s_pl != NULL; }

// ---------------------------------------------------------------- громкость у кнопок
// Нажали KEY/BOOT в плеере: у края экрана напротив кнопок (вверху справа, с учётом поворота) на секунду появляется
// полоска громкости и «вдавливается» внутрь, как будто кнопка продавила экран.
#define EV_LEN   150
#define EV_TH    10
#define EV_SHOW_MS 1400
static lv_obj_t *s_ev, *s_ev_fill;
static uint32_t s_ev_ms;
static int s_ev_rot = -1;

static void ev_geom(int inset, int th)
{
    // в координатах интерфейса: физический верх при повороте 0 — верх, 180 — низ, 90/270 — бок
    int r = display_rotation(), x, y, w, h;
    const int along = 480 - 40 - EV_LEN;                 // ближе к правому верхнему углу (там кнопки)
    if (r == 0)        { w = EV_LEN; h = th; x = along; y = inset; }
    else if (r == 180) { w = EV_LEN; h = th; x = 40; y = 480 - inset - th; }
    else if (r == 90)  { w = th; h = EV_LEN; x = inset; y = 40; }
    else               { w = th; h = EV_LEN; x = 480 - inset - th; y = along; }
    lv_obj_set_pos(s_ev, x, y);
    lv_obj_set_size(s_ev, w, h);
    s_ev_rot = r;
}

static void ev_anim_cb(void *var, int32_t v)            // 0..1000: вдавливается и возвращается
{
    int k = v < 500 ? v : 1000 - v;                       // 0..500..0
    ev_geom(6 + k * 10 / 500, EV_TH + k * 6 / 500);
}

static void ev_fill(void)
{
    ble_music_t m;
    ble_music_get(&m);
    float f = m.volume < 0 ? 0 : m.volume > 1 ? 1 : m.volume;
    bool horiz = s_ev_rot == 0 || s_ev_rot == 180;
    int len = (int)(f * EV_LEN);
    // громкость растёт от кнопки «тише» к «громче»: при повороте 0 — слева направо
    if (horiz) {
        lv_obj_set_size(s_ev_fill, len, LV_PCT(100));
        lv_obj_set_align(s_ev_fill, s_ev_rot == 0 ? LV_ALIGN_LEFT_MID : LV_ALIGN_RIGHT_MID);
    } else {
        lv_obj_set_size(s_ev_fill, LV_PCT(100), len);
        lv_obj_set_align(s_ev_fill, s_ev_rot == 90 ? LV_ALIGN_TOP_MID : LV_ALIGN_BOTTOM_MID);
    }
}

void ui_vol_flash(void)
{
    if (!s_ev) {
        s_ev = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(s_ev);
        lv_obj_set_style_radius(s_ev, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_clip_corner(s_ev, true, 0);
        lv_obj_set_style_bg_opa(s_ev, LV_OPA_COVER, 0);
        lv_obj_remove_flag(s_ev, LV_OBJ_FLAG_CLICKABLE);
        s_ev_fill = lv_obj_create(s_ev);
        lv_obj_remove_style_all(s_ev_fill);
        lv_obj_set_style_bg_opa(s_ev_fill, LV_OPA_COVER, 0);
        lv_obj_remove_flag(s_ev_fill, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_set_style_bg_color(s_ev, C_LINE, 0);
    lv_obj_set_style_bg_color(s_ev_fill, C_TEXT, 0);
    lv_obj_remove_flag(s_ev, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_ev);
    ev_geom(6, EV_TH);
    ev_fill();
    lv_anim_delete(s_ev, ev_anim_cb);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_ev);
    lv_anim_set_exec_cb(&a, ev_anim_cb);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_duration(&a, 220);
    lv_anim_start(&a);
    s_ev_ms = app_millis();
}

static void ev_tick(void)                                // из ui_update: громкость догоняет iPhone, потом прячемся
{
    if (!s_ev || lv_obj_has_flag(s_ev, LV_OBJ_FLAG_HIDDEN)) return;
    if (app_millis() - s_ev_ms > EV_SHOW_MS || !s_pl) { lv_obj_add_flag(s_ev, LV_OBJ_FLAG_HIDDEN); return; }
    ev_fill();
}

// ---------------------------------------------------------------- шторка: яркость, звук, USB
// Отдельный экран на весь дисплей (фон сплошной, часов за ним не видно), карточка по центру.
// Закрывается касанием по пустому месту, свайпом вверх или сама через 8 с.
static lv_obj_t *s_shade_auto;

static void shade_close(bool anim)
{
    if (!s_shade) return;
    lv_obj_t *pg = s_shade_pg;
    s_shade = NULL; s_shade_pg = NULL; s_shade_sw = NULL; l_shade_ico = NULL; l_shade_snd = NULL; l_shade_usb = NULL; s_shade_auto = NULL;
    if (anim) gone(pg);
    else lv_obj_delete(pg);
}

static void shade_pg_cb(lv_event_t *e)               // касание по пустому месту вокруг карточки — закрыть
{
    if (s_gesture) { s_gesture = false; return; }
    if (lv_event_get_target(e) == lv_event_get_current_target(e)) shade_close(true);
}

// Громкость iPhone: точно выставить нельзя, поэтому на отпускание шлём нужное число шагов «громче/тише»
static int vol_steps(float v) { return v < 0 ? 8 : (int)(v * 16 + 0.5f); }

static lv_obj_t *shade_slider(int y, int min, int max, int val)
{
    lv_obj_t *sl = lv_slider_create(s_shade);
    lv_obj_set_size(sl, 376, 18);
    lv_obj_align(sl, LV_ALIGN_TOP_MID, 0, y);
    lv_slider_set_range(sl, min, max);
    lv_slider_set_value(sl, val, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(sl, C_LINE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sl, C_STRONG, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(sl, C_STRONG, LV_PART_KNOB);
    lv_obj_set_style_pad_all(sl, 8, LV_PART_KNOB);
    lv_obj_set_ext_click_area(sl, 24);
    lv_obj_remove_flag(sl, LV_OBJ_FLAG_GESTURE_BUBBLE);
    return sl;
}

static void shade_fill_auto(void)
{
    if (!s_shade_auto) return;
    lv_obj_set_style_bg_color(s_shade_auto, s_abr ? lv_color_hex(s_light ? ACC_L[s_acc] : ACC_D[s_acc]) : C_LINE, 0);
    lv_obj_t *al = lv_obj_get_child(s_shade_auto, 0);
    if (al) lv_obj_set_style_text_color(al, s_abr && !s_light && s_acc == 9 ? lv_color_black() : C_TEXT, 0);
}

static void shade_auto_cb(lv_event_t *e)
{
    lv_obj_t *sl = lv_event_get_user_data(e);
    s_abr = !s_abr;
    s_abr_cur = -1;
    if (s_abr) abr_step();
    settings_save();
    shade_fill_auto();
    set_brightness(bright_normal());
    if (sl) lv_slider_set_value(sl, ui_bright_now(), LV_ANIM_OFF);
}

static void shade_slider_cb(lv_event_t *e)
{
    lv_obj_t *sl = lv_event_get_target(e);
    int v = lv_slider_get_value(sl);
    if (s_abr && sensors_lux_ok()) {       // авто включено: ползунок сдвигает кривую, авто остаётся
        int off = v - (int)(abr_base() + 0.5f);
        s_aboff = off < -95 ? -95 : off > 95 ? 95 : off;
        s_abr_cur = v;
    } else {
        s_br_day = v;
        s_abr = false; s_abr_cur = -1;
    }
    set_brightness(bright_normal());
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) settings_save();
}

static void shade_fill_sound(void)          // переключатель включён = звук есть; выключил — кубик молчит совсем
{
    if (!l_shade_snd) return;
    bool on = !audio_muted();
    const char *ico = on ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_MUTE, *txt = on ? "Sound on" : "Sound off";
    if (strcmp(lv_label_get_text(l_shade_ico), ico) != 0) lv_label_set_text(l_shade_ico, ico);
    if (strcmp(lv_label_get_text(l_shade_snd), txt) != 0) lv_label_set_text(l_shade_snd, txt);
    if (on) lv_obj_add_state(s_shade_sw, LV_STATE_CHECKED);
    else lv_obj_remove_state(s_shade_sw, LV_STATE_CHECKED);
}

static void shade_switch_cb(lv_event_t *e)
{
    audio_set_muted(!lv_obj_has_state(s_shade_sw, LV_STATE_CHECKED));
    shade_fill_sound();
}

// «Reconnect to computer» (только в режиме «Телефон»): Windows усыпила кубик — нажал, и он снова виден,
// без выдёргивания кабеля. Само переподключение делает главный цикл (там можно ждать полсекунды).
static void shade_usb_cb(lv_event_t *e)
{
    usb_mtp_reconnect();
    if (l_shade_usb) lv_label_set_text(l_shade_usb, "Reconnecting\u2026");
}

// В строках шторки значок стоит у x 32, а текст — всегда с x 78: «Sound on», «Sound off» и
// «Reconnect to computer» начинаются ровно в одну линию, как бы ни отличалась ширина значков.
#define SHADE_ICO_X 32
#define SHADE_TXT_X 78
static void shade_open(void)
{
    shade_close(false);
    const bool usb = usb_mtp_active();
    s_shade_pg = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_shade_pg);
    lv_obj_set_size(s_shade_pg, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_shade_pg, C_BG, 0);
    lv_obj_set_style_bg_opa(s_shade_pg, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_shade_pg, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_shade_pg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_shade_pg, press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_shade_pg, shade_pg_cb, LV_EVENT_SHORT_CLICKED, NULL);
    s_shade = lv_obj_create(s_shade_pg);
    lv_obj_remove_style_all(s_shade);
    lv_obj_set_size(s_shade, 440, usb ? 292 : 210);
    lv_obj_center(s_shade);                                 // по центру экрана
    lv_obj_set_style_bg_color(s_shade, C_CARD, 0);
    lv_obj_set_style_border_width(s_shade, s_light ? 1 : 0, 0);   // светлая тема: тонкая рамка
    lv_obj_set_style_border_color(s_shade, C_LINE, 0);
    lv_obj_set_style_bg_opa(s_shade, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_shade, 30, 0);
    lv_obj_remove_flag(s_shade, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_shade, LV_OBJ_FLAG_CLICKABLE);       // касания по шторке не уходят на часы

    lv_obj_t *t = mk_label(s_shade, &font_cube_20, C_GREY);
    lv_label_set_text(t, "Brightness");
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 32, 26);
    lv_obj_t *sl = shade_slider(70, 5, 100, ui_bright_now());
    lv_obj_add_event_cb(sl, shade_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(sl, shade_slider_cb, LV_EVENT_RELEASED, NULL);
    if (sensors_lux_ok()) {                                  // «Auto» справа от заголовка — только если есть датчик света
        s_shade_auto = mk_box(s_shade);
        lv_obj_set_size(s_shade_auto, 76, 34);
        lv_obj_align(s_shade_auto, LV_ALIGN_TOP_RIGHT, -32, 18);
        lv_obj_set_style_radius(s_shade_auto, 17, 0);
        lv_obj_set_style_bg_opa(s_shade_auto, LV_OPA_COVER, 0);
        lv_obj_add_flag(s_shade_auto, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(s_shade_auto, 14);
        lv_obj_remove_flag(s_shade_auto, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_t *al = mk_label(s_shade_auto, &font_cube_20, C_TEXT);
        lv_label_set_text(al, "Auto");
        lv_obj_center(al);
        lv_obj_add_event_cb(s_shade_auto, shade_auto_cb, LV_EVENT_CLICKED, sl);
        shade_fill_auto();
    }

    const int dy = 0;

    lv_obj_t *line = mk_box(s_shade);
    lv_obj_set_size(line, 376, 1);
    lv_obj_align(line, LV_ALIGN_TOP_MID, 0, 116 + dy);
    lv_obj_set_style_bg_color(line, C_LINE, 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);

    l_shade_ico = mk_label(s_shade, &font_cube_28, C_TEXT);
    lv_label_set_text(l_shade_ico, "");
    lv_obj_align(l_shade_ico, LV_ALIGN_TOP_LEFT, SHADE_ICO_X, 144 + dy);
    l_shade_snd = mk_label(s_shade, &font_cube_28, C_TEXT);
    lv_label_set_text(l_shade_snd, "");
    lv_obj_set_style_text_align(l_shade_snd, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_align(l_shade_snd, LV_ALIGN_TOP_LEFT, SHADE_TXT_X, 144 + dy);
    s_shade_sw = lv_switch_create(s_shade);
    lv_obj_set_size(s_shade_sw, 76, 42);
    lv_obj_align(s_shade_sw, LV_ALIGN_TOP_RIGHT, -32, 138 + dy);
    lv_obj_set_style_bg_color(s_shade_sw, C_LINE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_shade_sw, lv_color_hex(0x30D158), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_ext_click_area(s_shade_sw, 16);
    lv_obj_add_event_cb(s_shade_sw, shade_switch_cb, LV_EVENT_VALUE_CHANGED, NULL);
    shade_fill_sound();

    if (!usb) return;
    line = mk_box(s_shade);
    lv_obj_set_size(line, 376, 1);
    lv_obj_align(line, LV_ALIGN_TOP_MID, 0, 208);
    lv_obj_set_style_bg_color(line, C_LINE, 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    lv_obj_t *row = mk_box(s_shade);                   // вся строка — кнопка, палец не промахнётся
    lv_obj_set_size(row, 424, 72);                      // широкая: текст не обрезается
    lv_obj_align(row, LV_ALIGN_TOP_MID, 0, 212);
    lv_obj_set_style_radius(row, 18, 0);
    lv_obj_set_style_bg_color(row, C_LINE, LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);       // свайп вверх по строке закрывает шторку, как везде
    lv_obj_add_event_cb(row, shade_usb_cb, LV_EVENT_CLICKED, NULL);
    const int rx = (440 - 424) / 2;                     // строка начинается на 8 px правее края шторки
    lv_obj_t *ic = mk_label(row, &font_cube_28, C_TEXT);
    lv_label_set_text(ic, LV_SYMBOL_USB);
    lv_obj_align(ic, LV_ALIGN_LEFT_MID, SHADE_ICO_X - rx, 0);
    l_shade_usb = mk_label(row, &font_cube_28, C_TEXT);
    lv_label_set_text(l_shade_usb, "Reconnect to computer");
    lv_obj_align(l_shade_usb, LV_ALIGN_LEFT_MID, SHADE_TXT_X - rx, 0);   // ровно под «Sound on»
}

// ---------------------------------------------------------------- список уведомлений (свайп вверх)
// Открывается сразу на весь экран: последние 10 уведомлений с iPhone крупными плитками (листаются пальцем), касание по
// плитке убирает её, «Clear» — все. Закрывается касанием по заголовку/пустому месту или сам через 30 с.
#define NL_AUTOCLOSE_MS (30 * 1000)
#define NL_SHOW BLE_NTF_KEEP
static lv_obj_t *s_nl, *s_nl_box;
static void press_cb(lv_event_t *e);
static void nl_fill(void);

static void nl_close(void)
{
    if (!s_nl) return;
    lv_obj_t *o = s_nl;
    s_nl = NULL; s_nl_box = NULL;
    gone(o);
}

static void nl_bg_cb(lv_event_t *e)
{
    if (s_gesture) { s_gesture = false; return; }
    nl_close();
}

static void nl_refill_async(void *arg) { nl_fill(); }   // не удаляем объект внутри его же обработчика

static void nl_item_cb(lv_event_t *e)
{
    if (s_gesture) { s_gesture = false; return; }
    ble_ntf_remove((int)(intptr_t)lv_event_get_user_data(e));
    lv_async_call(nl_refill_async, NULL);
}

static void nl_clear_cb(lv_event_t *e)
{
    if (s_gesture) { s_gesture = false; return; }
    ble_ntf_clear();
    lv_async_call(nl_refill_async, NULL);
}

static void nl_fill(void)
{
    if (!s_nl_box) return;
    lv_obj_clean(s_nl_box);
    // 10 уведомлений ≈ 3 КБ — берём во внешней памяти (PSRAM) на время рисования, внутреннюю не трогаем
    ble_ntf_t *rec = heap_caps_malloc(sizeof(ble_ntf_t) * NL_SHOW, MALLOC_CAP_SPIRAM);
    if (!rec) return;
    int n = ble_ntf_recent(rec, NL_SHOW);
    if (n == 0) {
        lv_obj_t *e = mk_label(s_nl_box, &font_cube_28, C_GREY);
        lv_label_set_text(e, "No notifications");
        lv_obj_add_flag(e, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_align(e, LV_ALIGN_CENTER, 0, -60);
        heap_caps_free(rec);
        return;
    }
    uint32_t now = app_millis();
    for (int i = 0; i < n; i++) {
        const char *sym; lv_color_t col; char name[24], ago[12];
        app_info(rec[i].app, &sym, &col, name, sizeof(name));
        uint32_t m = (now - rec[i].ms) / 60000;
        if (m < 1) snprintf(ago, sizeof(ago), "now");
        else if (m < 60) snprintf(ago, sizeof(ago), "%lum", (unsigned long)m);
        else snprintf(ago, sizeof(ago), "%luh", (unsigned long)(m / 60));
        // плитка: значок + приложение + время, ниже крупно «от кого», под ним весь текст
        lv_obj_t *it = mk_box(s_nl_box);
        lv_obj_set_size(it, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_min_height(it, 180, 0);
        lv_obj_set_style_radius(it, 26, 0);
        lv_obj_set_style_bg_color(it, C_CARD, 0);
        lv_obj_set_style_bg_opa(it, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_all(it, 20, 0);
        lv_obj_set_style_pad_row(it, 8, 0);
        lv_obj_set_flex_flow(it, LV_FLEX_FLOW_COLUMN);
        lv_obj_add_flag(it, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(it, press_cb, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(it, nl_item_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *row = mk_box(it);
        lv_obj_set_size(row, LV_PCT(100), 44);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 12, 0);
        lv_obj_t *ic = mk_box(row);
        lv_obj_set_size(ic, 44, 44);
        lv_obj_set_style_radius(ic, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(ic, col, 0);
        lv_obj_set_style_bg_opa(ic, LV_OPA_COVER, 0);
        lv_obj_t *il = mk_label(ic, &font_sym_26, lv_color_white());
        lv_label_set_text(il, sym);
        lv_obj_center(il);
        lv_obj_t *an = mk_label(row, &font_cube_20, C_GREY);
        lv_label_set_text(an, name);
        lv_obj_set_style_text_align(an, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_flex_grow(an, 1);
        lv_label_set_long_mode(an, LV_LABEL_LONG_DOT);
        lv_obj_set_height(an, lv_font_get_line_height(&font_cube_20));
        lv_obj_t *a = mk_label(row, &font_cube_20, C_DIM2);
        lv_label_set_text(a, ago);

        if (rec[i].title[0]) {
            lv_obj_t *t = mk_label(it, &font_cube_28, C_TEXT);
            lv_label_set_text(t, rec[i].title);
            lv_obj_set_size(t, LV_PCT(100), lv_font_get_line_height(&font_cube_28));
            lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
            lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_LEFT, 0);
        }
        lv_obj_t *msg = mk_label(it, &font_cube_20, C_MSG);
        lv_label_set_text(msg, rec[i].msg);
        lv_obj_set_width(msg, LV_PCT(100));                 // весь текст (до 160 знаков — 4–5 строк)
        lv_label_set_long_mode(msg, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(msg, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_line_space(msg, 4, 0);
    }
    heap_caps_free(rec);
}

static void nl_open(void)
{
    if (s_nl) return;
    missed_clear();                                     // список открыт — всё увидел
    s_nl = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_nl);
    lv_obj_set_size(s_nl, 480, 480);
    lv_obj_set_style_bg_color(s_nl, C_BG, 0);
    lv_obj_set_style_bg_opa(s_nl, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_nl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_nl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_nl, press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_nl, nl_bg_cb, LV_EVENT_SHORT_CLICKED, NULL);

    lv_obj_t *h = mk_label(s_nl, &font_cube_28, C_TEXT);
    lv_label_set_text(h, "Notifications");
    lv_obj_set_pos(h, 32, 38);
    lv_obj_t *cb = mk_box(s_nl);                         // «Clear» — крупная, под палец
    lv_obj_set_size(cb, 150, 62);
    lv_obj_set_pos(cb, 480 - 24 - 150, 22);
    lv_obj_set_style_radius(cb, 31, 0);
    lv_obj_set_style_bg_color(cb, C_CARD, 0);
    lv_obj_set_style_bg_opa(cb, LV_OPA_COVER, 0);
    lv_obj_add_flag(cb, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(cb, 14);
    lv_obj_add_event_cb(cb, press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(cb, nl_clear_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_t *cl = mk_label(cb, &font_cube_28, C_TEXT);
    lv_label_set_text(cl, "Clear");
    lv_obj_center(cl);

    s_nl_box = mk_box(s_nl);                             // плитки листаются пальцем вверх-вниз
    lv_obj_set_size(s_nl_box, 440, 480 - 100);
    lv_obj_set_pos(s_nl_box, 20, 100);
    lv_obj_add_flag(s_nl_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_nl_box, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_nl_box, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_flex_flow(s_nl_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_nl_box, 12, 0);
    lv_obj_set_style_pad_bottom(s_nl_box, 24, 0);
    nl_fill();

}

#include "ui_files.inc"

// ---------------------------------------------------------------- будильник звонит
static void ring_tap_cb(lv_event_t *e)
{
    alarm_dismiss();
}

static void ring_show(bool on)
{
    if (!on) {
        if (s_ring) { lv_obj_delete(s_ring); s_ring = NULL; l_ring_time = NULL; }
        return;
    }
    if (s_ring) return;
    shade_close(false);
    cal_close(false);
    nt_close();
    nl_close();
    fl_close();
    if (s_qr_open) ui_toggle_qr();
    s_ring = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_ring);
    lv_obj_set_size(s_ring, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_ring, C_BG, 0);
    lv_obj_set_style_bg_opa(s_ring, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_ring, ring_tap_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *t = mk_label(s_ring, &font_cube_28, C_IOS_RED);
    lv_obj_set_style_text_letter_space(t, 3, 0);
    lv_label_set_text(t, LV_SYMBOL_BELL "  ALARM");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 96);
    char lbl[ALARM_LABEL_MAX];
    bool has = alarm_ring_label(lbl, sizeof(lbl));           // подпись с сайта («Вахта», «Таблетки»…)
    l_ring_time = mk_label(s_ring, &font_clk_light, C_TEXT);
    lv_obj_align(l_ring_time, LV_ALIGN_CENTER, 0, has ? -16 : 0);
    if (has) {
        lv_obj_t *l = mk_label(s_ring, &font_cube_28, C_TEXT);
        lv_label_set_text(l, lbl);
        lv_obj_set_width(l, 420);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_align(l, LV_ALIGN_CENTER, 0, 78);
    }
    lv_obj_t *h = mk_label(s_ring, &font_cube_20, C_GREY);
    lv_label_set_text(h, "Tap to stop\nKEY: snooze 5 min");
    lv_obj_align(h, LV_ALIGN_BOTTOM_MID, 0, has ? -60 : -70);
}

static void tap_cb(lv_event_t *e)
{
    if (s_gesture) { s_gesture = false; return; }     // это был свайп
    if (alarm_ringing()) { alarm_dismiss(); return; }
    if (!ui_is_awake()) { ui_wake(); return; }        // первое касание погасшего экрана только будит его
    if (s_shade) { shade_close(true); return; }
    if (s_cal) return;                                // календарь касанием не закрывается (только свайпом)
    if (s_qr_open) ui_toggle_qr();                    // QR открывается кнопкой KEY, касание закрывает
}

static void press_cb(lv_event_t *e)
{
    s_gesture = false;
}

static void long_cb(lv_event_t *e)
{
    s_gesture = true;                                    // отпускание после долгого нажатия — не касание
}

static void gesture_cb(lv_event_t *e)
{
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
    s_gesture = true;
    if (!ui_is_awake()) { ui_wake(); return; }
    if (alarm_ringing()) return;
    if (s_fl) return;                                                                    // Files: свайпы — только у строк (удаление)
    if (s_qr_open) {                                                                     // QR: вниз — спрятать
        if (dir == LV_DIR_BOTTOM) ui_toggle_qr();
        return;
    }
    if (s_nt) { nt_close(); s_back = 0; return; }
    if (s_fr) { fr_close(); s_back = 0; return; }
    if (s_nl) {                                                                          // уведомления: вниз — спрятать
        if (dir == LV_DIR_BOTTOM) nl_close();
        return;
    }
    if (s_pl) {                                                                          // плеер: вправо — к часам
        if (dir == LV_DIR_RIGHT) pl_close(true);
        return;
    }
    if (s_shade) {                                                                       // шторка: вверх — закрыть
        if (dir == LV_DIR_TOP) shade_close(true);
        return;
    }
    if (s_cal) {                                                                         // календарь: месяц — только стрелками,
        cal_close(true);                                                                 // любой свайп — к часам
        return;
    }
    if (dir == LV_DIR_RIGHT) {
        struct tm tm;
        if (clock_local(&tm)) {
            cal_open(tm.tm_year + 1900, tm.tm_mon);
        }
    } else if (dir == LV_DIR_BOTTOM) {
        shade_open();                                                                    // вниз — шторка
    } else if (dir == LV_DIR_LEFT) {
        pl_open();                                                                   // влево — плеер
        s_pl_auto = false;
    } else if (dir == LV_DIR_TOP) {
        nl_open();                                                                       // вверх — уведомления
    }
}

// Батарея — тонкая серая полоска: длина — заряд. Заряжается — молния в разрыве посередине;
// меньше 15 % без зарядки — полоска красная. Без батареи — значок USB вместо полоски.
#define BATT_W   90
#define BATT_H   8
static void batt_build(lv_obj_t *p)
{
    s_batt = mk_box(p);
    lv_obj_set_size(s_batt, BATT_W, 24);
    lv_obj_align(s_batt, LV_ALIGN_TOP_MID, 0, 42);       // ниже риски «12 часов»
    s_batt_bar = lv_bar_create(s_batt);
    lv_obj_remove_style_all(s_batt_bar);
    lv_obj_set_size(s_batt_bar, BATT_W, BATT_H);
    lv_obj_center(s_batt_bar);
    lv_bar_set_range(s_batt_bar, 0, 100);
    lv_obj_set_style_radius(s_batt_bar, BATT_H / 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_batt_bar, BATT_H / 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_batt_bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_batt_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    l_bolt = mk_label(s_batt, &font_cube_20, C_MUTED);
    lv_label_set_text(l_bolt, LV_SYMBOL_CHARGE);
    lv_obj_set_style_bg_opa(l_bolt, LV_OPA_COVER, 0);    // фон экрана вокруг молнии — разрыв полоски
    lv_obj_set_style_pad_hor(l_bolt, 5, 0);
    lv_obj_center(l_bolt);
    lv_obj_add_flag(l_bolt, LV_OBJ_FLAG_HIDDEN);
    l_batt = mk_label(s_batt, &font_cube_20, C_MUTED);
    lv_label_set_text(l_batt, LV_SYMBOL_USB);
    lv_obj_center(l_batt);
    lv_obj_add_flag(l_batt, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_batt, LV_OBJ_FLAG_HIDDEN);
}

static void show_if(lv_obj_t *o, bool on)
{
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void batt_update(const app_state_t *st)
{
    show_if(s_batt, st->pmu_ok);
    if (!st->pmu_ok) return;
    bool chg = st->batt_present && st->charging;
    int pct = st->batt_percent < 0 ? 0 : st->batt_percent > 100 ? 100 : st->batt_percent;
    show_if(s_batt_bar, st->batt_present);
    show_if(l_batt, !st->batt_present);
    show_if(l_bolt, chg);
    lv_bar_set_value(s_batt_bar, pct < 10 ? 10 : pct, LV_ANIM_OFF);     // короче кружка полоска не рисуется совсем
    bool low = !chg && pct < 15;
    lv_obj_set_style_bg_color(s_batt_bar, C_LINE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_batt_bar, low ? C_RED : C_MUTED, LV_PART_INDICATOR);
    lv_obj_set_style_text_color(l_bolt, C_MUTED, 0);
    lv_obj_set_style_bg_color(l_bolt, C_BG, 0);
}

// ---------------------------------------------------------------- заставка при включении
// Белый кубик с QR (как логотип на сайте) на чёрном: плавно «загорается» яркостью самого экрана
// (без перерисовки — не дёргается), держится до 2 с, пока запускаются BT и Wi-Fi. Картинка 300×300
// в оттенках серого (L8) лежит во флеше, в память не копируется.
#define SPLASH_PX 300
#define SPLASH_MS 2000
#define SPLASH_FADE_MS 700
extern const uint8_t s_splash_l8[] asm("_binary_splash_l8_start");
static lv_obj_t *s_splash;
static uint32_t s_splash_t0;

static void splash_tick(lv_timer_t *t)
{
    uint32_t e = app_millis() - s_splash_t0;
    int target = bright_normal();
    if (e >= SPLASH_MS) {
        lv_timer_delete(t);
        lv_obj_delete(s_splash);
        s_splash = NULL;
        set_brightness(target);                         // дальше яркостью снова управляет ui_update
        return;
    }
    if (e < SPLASH_FADE_MS) {
        float k = (float)e / SPLASH_FADE_MS;
        set_brightness((int)(target * k * k + 0.5f));   // медленно в начале — глаз видит плавнее
    } else {
        set_brightness(target);
    }
}

static void splash_show(void)
{
    static lv_image_dsc_t dsc;
    dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc.header.cf = LV_COLOR_FORMAT_L8;
    dsc.header.w = SPLASH_PX;
    dsc.header.h = SPLASH_PX;
    dsc.header.stride = SPLASH_PX;
    dsc.data_size = SPLASH_PX * SPLASH_PX;
    dsc.data = s_splash_l8;
    s_splash = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_splash);
    lv_obj_set_size(s_splash, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_splash, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_splash, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_splash, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *img = lv_image_create(s_splash);
    lv_image_set_src(img, &dsc);
    lv_obj_center(img);
    s_splash_t0 = app_millis();
    s_brightness = 0;
    display_brightness_set(0);                          // экран включён на 100% ещё при запуске — гасим
    lv_timer_create(splash_tick, 30, NULL);
}

void ui_init(void)
{
    settings_load();
    s_scr = lv_screen_active();
    lv_obj_set_style_bg_color(s_scr, C_BG, 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_scr, tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(s_scr, press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_scr, long_cb, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(s_scr, gesture_cb, LV_EVENT_GESTURE, NULL);

    s_main = mk_box(s_scr);
    lv_obj_set_size(s_main, 480, 480);

    // Верхняя строка: Wi-Fi, Bluetooth и USB слева (подряд, скрытые не оставляют дырок),
    // полоска батареи по центру («12 часов»), будильник справа
    s_srow = mk_box(s_main);
    lv_obj_set_size(s_srow, 172, 28);
    lv_obj_set_pos(s_srow, 40, 38);
    lv_obj_set_flex_flow(s_srow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_srow, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_srow, 6, 0);
    l_wifi = mk_label(s_srow, &font_cube_20, C_MUTED);
    lv_obj_set_width(l_wifi, 172);                             // текст «Setup»/«↻ сеть» — пока нет Wi-Fi
    lv_label_set_long_mode(l_wifi, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(l_wifi, LV_TEXT_ALIGN_LEFT, 0);
    batt_build(s_main);
    l_bell = mk_label(s_main, &font_cube_20, C_MUTED);       // ближайший будильник и «без звука» — справа
    lv_obj_align(l_bell, LV_ALIGN_TOP_RIGHT, -40, 40);
    lv_label_set_recolor(l_bell, true);                        // «без звука» — красным (#FF3B30 …#)
    l_env = mk_label(s_main, &font_cube_20, C_GREY);
    lv_obj_align(l_env, LV_ALIGN_BOTTOM_MID, 0, -66);
    lv_obj_add_flag(l_env, LV_OBJ_FLAG_HIDDEN);
    l_newf = mk_label(s_main, &font_cube_20, C_ACCENT);      // новые файлы — слева от будильника
    lv_obj_add_flag(l_newf, LV_OBJ_FLAG_CLICKABLE);               // касание значка — список файлов
    lv_obj_set_ext_click_area(l_newf, 24);
    lv_obj_add_event_cb(l_newf, press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(l_newf, newf_tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
    wsig_build(s_srow);                                        // уровень Wi-Fi вместо значка, когда подключены
    bt_build(s_srow);                                          // Bluetooth — справа от Wi-Fi
    l_usbi = mk_label(s_srow, &font_cube_20, C_MUTED);        // USB — компьютер открыл кубик (режим «Телефон»)
    lv_label_set_text(l_usbi, LV_SYMBOL_USB);
    lv_obj_add_flag(l_usbi, LV_OBJ_FLAG_HIDDEN);
    s_usbi_st = -1;
    s_miss_row = mk_box(s_main);                               // пропущенные уведомления — под полоской
    lv_obj_set_size(s_miss_row, 440, 32);
    lv_obj_align(s_miss_row, LV_ALIGN_TOP_MID, 0, 70);
    lv_obj_set_flex_flow(s_miss_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_miss_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_miss_row, 6, 0);
    lv_obj_add_flag(s_miss_row, LV_OBJ_FLAG_HIDDEN);

    l_hint = mk_label(s_main, &font_cube_20, C_MUTED);
    lv_obj_set_width(l_hint, 380);
    lv_label_set_long_mode(l_hint, LV_LABEL_LONG_WRAP);
    lv_obj_align(l_hint, LV_ALIGN_BOTTOM_MID, 0, -46);

    // Кнопка USB-флешки: видна, только когда кубик подключён к компьютеру как флешка
    s_usb_btn = lv_button_create(s_main);
    lv_obj_set_size(s_usb_btn, 300, 56);
    lv_obj_align(s_usb_btn, LV_ALIGN_BOTTOM_MID, 0, -100);
    lv_obj_set_style_radius(s_usb_btn, 28, 0);
    lv_obj_set_style_bg_color(s_usb_btn, C_ACCENT, 0);
    lv_obj_set_style_shadow_width(s_usb_btn, 0, 0);
    lv_obj_add_event_cb(s_usb_btn, usb_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(s_usb_btn, LV_OBJ_FLAG_HIDDEN);
    l_usb_btn = mk_label(s_usb_btn, &font_cube_20, lv_color_white());
    lv_obj_center(l_usb_btn);

    face_build(s_face);

    // Слой с QR-кодом (белый фон, чтобы телефон легко считал)
    s_qr_layer = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_qr_layer);
    lv_obj_set_size(s_qr_layer, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_qr_layer, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(s_qr_layer, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_qr_layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_qr_layer, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_qr_layer, tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(s_qr_layer, press_cb, LV_EVENT_PRESSED, NULL);
    l_qr_time = mk_label(s_qr_layer, &font_cube_28, lv_color_black());
    lv_obj_align(l_qr_time, LV_ALIGN_TOP_MID, 0, 22);
    s_qr = lv_qrcode_create(s_qr_layer);
    lv_qrcode_set_size(s_qr, 290);
    lv_qrcode_set_dark_color(s_qr, lv_color_black());
    lv_qrcode_set_light_color(s_qr, lv_color_white());
    lv_obj_align(s_qr, LV_ALIGN_CENTER, 0, -6);
    lv_obj_remove_flag(s_qr, LV_OBJ_FLAG_CLICKABLE);
    l_qr_ip = mk_label(s_qr_layer, &font_cube_28, lv_color_black());
    lv_obj_align(l_qr_ip, LV_ALIGN_BOTTOM_MID, 0, -50);
    l_qr_caption = mk_label(s_qr_layer, &font_cube_20, lv_color_hex(0x555B66));
    lv_obj_set_width(l_qr_caption, 440);
    lv_label_set_long_mode(l_qr_caption, LV_LABEL_LONG_DOT);
    lv_obj_align(l_qr_caption, LV_ALIGN_BOTTOM_MID, 0, -20);

    // Слой «Обновление прошивки»
    s_ota_layer = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_ota_layer);
    lv_obj_set_size(s_ota_layer, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_ota_layer, C_BG, 0);
    lv_obj_set_style_bg_opa(s_ota_layer, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_ota_layer, LV_OBJ_FLAG_HIDDEN);
    l_ota = mk_label(s_ota_layer, &font_cube_28, C_TEXT);
    lv_obj_align(l_ota, LV_ALIGN_CENTER, 0, -40);
    s_ota_bar = lv_bar_create(s_ota_layer);
    lv_obj_set_size(s_ota_bar, 360, 14);
    lv_obj_align(s_ota_bar, LV_ALIGN_CENTER, 0, 20);
    lv_obj_set_style_bg_color(s_ota_bar, C_LINE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_ota_bar, C_ACCENT, LV_PART_INDICATOR);
    lv_bar_set_range(s_ota_bar, 0, 100);

    lv_timer_create(blink_timer_cb, 100, NULL);
    if (!health_planned_start()) splash_show();    // после ночного / «мало памяти» перезапуска — без заставки
    else set_brightness(bright_normal());
    ui_update();
}

static void fill_qr(const app_state_t *st)
{
    char data[160], ip[64], cap[160];
    if (st->mode == NET_CONNECTED) {
        snprintf(data, sizeof(data), "http://%s/", st->ip);
        snprintf(ip, sizeof(ip), "%s", st->ip);
        snprintf(cap, sizeof(cap), "Network %s", st->ssid);
    } else {
        // QR для подключения к точке доступа кубика (камера iPhone/Android понимает такой формат)
        snprintf(data, sizeof(data), "WIFI:T:WPA;S:%s;P:%s;;", st->ap_ssid, st->ap_pass);
        snprintf(ip, sizeof(ip), "192.168.4.1");
        snprintf(cap, sizeof(cap), "Network %s, password %s", st->ap_ssid, st->ap_pass);
    }
    static char last[160];
    if (strcmp(last, data) != 0) {          // перерисовываем QR только если адрес изменился
        snprintf(last, sizeof(last), "%s", data);
        lv_qrcode_update(s_qr, data, strlen(data));
    }
    lv_label_set_text(l_qr_ip, ip);
    lv_label_set_text(l_qr_caption, cap);
}

// ---------------------------------------------------------------- часы при погасшем экране
// Чёрный экран с маленькими тусклыми цифрами; раз в минуту они перескакивают на новое место.
#define SCHED_IDLE_MS (30 * 1000)
static lv_obj_t *s_ss, *l_ss, *l_ss_date, *l_ss_utc, *s_ss_px;
static int s_ss_ut = -1;                 // строка UTC сейчас: 1 видна, 0 скрыта
static int s_ss_min = -1;
static int s_ss_auto = 0;                // текущий цвет в режиме Авто (0..9)
static int s_ss_style = -1;              // стиль, в котором часы сейчас нарисованы
static int s_ss_size = -1;               // размер, под который всё разложено
static char s_ss_hm[4];                  // цифры для пиксельного/точечного стиля
static int s_ss_cell = 12;               // клетка пиксельных/точечных цифр, px
static int s_ss_y, s_ss_vy = 1;          // плавный дрейф вверх-вниз
static int s_ss_x, s_ss_vx = 1;          // и вбок от центра, −SS_SIDE…+SS_SIDE
static int s_ss_xn;                      // шагов по вертикали с последнего шага вбок
static int s_ss_gh;                      // высота группы «время + дата»
static uint32_t s_ss_step_ms;

#define SS_DRIFT_MS 2000                 // раз в 2 с — на 1 px
#define SS_EDGE     24                   // отступ сверху и снизу, px
#define SS_SIDE     12                   // сдвиг вбок от центра, px (около 1 мм)
#define SS_SIDE_DIV 7                    // вбок — 1 px на 7 шагов по вертикали (раз в 14 с)

static void saver_tap_cb(lv_event_t *e) { ui_wake(); }

static lv_color_t saver_color(void)
{
    static const uint32_t SS_COL[3] = { 0x8E8E93, 0xC7C7CC, 0xF2F2F7 };      // Low / Medium / High
    if (s_ssc >= 1 && s_ssc <= 10) return lv_color_hex(ACC_D[s_ssc - 1]);
    if (s_ssc == 11) return lv_color_hex(ACC_D[s_ss_auto]);
    return lv_color_hex(SS_COL[2]);                         // белый; тусклость — ползунком яркости
}

// пиксели — квадратики (зазор ~1/6 клетки); точки — кружки в половину клетки (светится в 3–4 раза меньше площади)
static void saver_px_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(obj, &c);
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = saver_color();
    d.bg_opa = LV_OPA_COVER;
    const int C = s_ss_cell;
    const bool dots = s_ss_style == 2;
    int gap = C / 6 < 2 ? 2 : C / 6;
    const int sz = dots ? C / 2 : C - gap, in = dots ? (C - C / 2) / 2 : 0;
    d.radius = dots ? LV_RADIUS_CIRCLE : 0;
    int x = c.x1;
    for (int i = 0; i < 4; i++) {
        int g = s_ss_hm[i] >= '0' && s_ss_hm[i] <= '9' ? s_ss_hm[i] - '0' : 10;
        for (int r = 0; r < 7; r++)
            for (int k = 0; k < 5; k++)
                if (PX_GLYPH[g][r] & (0x10 >> k)) {
                    lv_area_t a = { x + k * C + in, c.y1 + r * C + in, 0, 0 };
                    a.x2 = a.x1 + sz - 1; a.y2 = a.y1 + sz - 1;
                    lv_draw_rect(layer, &d, &a);
                }
        x += 6 * C;
        if (i == 1) {
            for (int r = 2; r <= 4; r += 2) {
                lv_area_t a = { x + in, c.y1 + r * C + in, 0, 0 };
                a.x2 = a.x1 + sz - 1; a.y2 = a.y1 + sz - 1;
                lv_draw_rect(layer, &d, &a);
            }
            x += 2 * C;
        }
    }
}

// Раскладка: время по центру (размер — ползунок на сайте), под ним дата; дата не шире времени (сжимается).
// Ещё ниже, если включено, UTC — в 0,7 размера даты.
// Плывёт вверх-вниз и медленно вбок вокруг центра: вертикальные штрихи цифр не стоят на одних столбцах.
static void saver_place(void)
{
    lv_obj_update_layout(s_ss);
    int w0 = lv_obj_get_width(l_ss), h0 = lv_obj_get_height(l_ss);      // тонкие цифры в полный размер
    int tw, th;
    if (s_ss_px) {
        int c = (w0 * s_ssz / 100 + 12) / 25;                // пиксельные — той же ширины, что тонкие
        if (c < 4) c = 4;
        if (c != s_ss_cell) { s_ss_cell = c; lv_obj_invalidate(s_ss_px); }
        tw = 25 * c; th = 7 * c;
        lv_obj_set_size(s_ss_px, tw, th);
    } else {
        tw = w0 * s_ssz / 100; th = h0 * s_ssz / 100;
        lv_obj_set_style_transform_scale(l_ss, 256 * s_ssz / 100, 0);
    }
    const char *dt = lv_label_get_text(l_ss_date);
    int dw = lv_obj_get_width(l_ss_date), dh = lv_obj_get_height(l_ss_date);
    int ds = 256;                                            // масштаб даты: не шире времени
    if (dt && dt[0] && dw > tw) ds = 256 * tw / dw;
    lv_obj_set_style_transform_scale(l_ss_date, ds, 0);
    int vdw = dw * ds / 256, vdh = dt && dt[0] ? dh * ds / 256 : 0;
    const int GAP = s_ss_px ? s_ss_cell : 6;
    bool ut = lv_label_get_text(l_ss_utc)[0] != 0;
    int us = ds * 7 / 10, uh = lv_obj_get_height(l_ss_utc) * us / 256, uw = lv_obj_get_width(l_ss_utc) * us / 256;
    lv_obj_set_style_transform_scale(l_ss_utc, us, 0);
    s_ss_gh = th + (vdh ? GAP + vdh : 0) + (ut ? 4 + uh : 0);
    int ymin = SS_EDGE, ymax = 480 - SS_EDGE - s_ss_gh;
    if (ymax < ymin) ymax = ymin;
    if (s_ss_y < ymin) { s_ss_y = ymin; s_ss_vy = 1; }
    if (s_ss_y > ymax) { s_ss_y = ymax; s_ss_vy = -1; }
    lv_obj_set_pos(s_ss_px ? s_ss_px : l_ss, (480 - tw) / 2 + s_ss_x, s_ss_y);
    lv_obj_set_pos(l_ss_date, (480 - vdw) / 2 + s_ss_x, s_ss_y + th + GAP);
    lv_obj_set_pos(l_ss_utc, (480 - uw) / 2 + s_ss_x, s_ss_y + th + GAP + vdh + 4);
}

static void saver_show(bool on, const struct tm *tm, bool time_ok)
{
    if (!on || (s_ss && s_ss_style != s_sss)) {
        if (s_ss) { lv_obj_delete(s_ss); s_ss = NULL; l_ss = NULL; l_ss_date = NULL; l_ss_utc = NULL; s_ss_px = NULL; s_ss_min = -1; s_ss_ut = -1; s_ss_style = -1; }
        if (!on) return;
    }
    if (!s_ss) {
        s_ss = lv_obj_create(s_scr);
        lv_obj_remove_style_all(s_ss);
        lv_obj_set_size(s_ss, 480, 480);
        lv_obj_set_style_bg_color(s_ss, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(s_ss, LV_OPA_COVER, 0);
        lv_obj_remove_flag(s_ss, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(s_ss, LV_OBJ_FLAG_CLICKABLE);        // касание будит (и не нажимает то, что под ним)
        lv_obj_add_event_cb(s_ss, saver_tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
        s_ss_style = s_sss;
        l_ss = mk_label(s_ss, &font_clk_saver, lv_color_hex(0x8E8E93));
        lv_obj_set_style_transform_pivot_x(l_ss, 0, 0);
        lv_obj_set_style_transform_pivot_y(l_ss, 0, 0);
        if (s_ss_style != 0) {
            lv_obj_add_flag(l_ss, LV_OBJ_FLAG_HIDDEN);       // остаётся как мерка ширины
            s_ss_px = mk_box(s_ss);
            lv_obj_add_event_cb(s_ss_px, saver_px_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
            memset(s_ss_hm, '-', 4);
        }
        l_ss_date = mk_label(s_ss, &font_ss_date, lv_color_hex(0x8E8E93));
        lv_obj_set_style_text_opa(l_ss_date, LV_OPA_80, 0);  // чуть тусклее времени
        lv_obj_set_style_transform_pivot_x(l_ss_date, 0, 0);
        lv_obj_set_style_transform_pivot_y(l_ss_date, 0, 0);
        l_ss_utc = mk_label(s_ss, &font_ss_date, lv_color_hex(0x8E8E93));
        lv_obj_set_style_text_opa(l_ss_utc, LV_OPA_80, 0);
        lv_obj_set_style_transform_pivot_x(l_ss_utc, 0, 0);
        lv_obj_set_style_transform_pivot_y(l_ss_utc, 0, 0);
        uint32_t r = esp_random();                           // старт в случайном месте и в случайную сторону
        s_ss_y = SS_EDGE + (r & 0xFFFF) % 256;
        s_ss_vy = (r & 0x10000) ? 1 : -1;
        s_ss_x = (int)((r >> 18) % (2 * SS_SIDE + 1)) - SS_SIDE;
        s_ss_vx = (r & 0x20000) ? 1 : -1;
        s_ss_xn = 0;
        s_ss_step_ms = app_millis();
        s_ss_size = -1;
    }
    // тусклые часы всегда сверху: плеер мог открыться сам (пошла музыка) или пересоздаться при смене темы
    if (lv_obj_get_index(s_ss) != (int32_t)lv_obj_get_child_count(s_scr) - 1) lv_obj_move_foreground(s_ss);
    int key = time_ok ? tm->tm_hour * 60 + tm->tm_min : -2;
    bool moved = s_ss_size != s_ssz;
    int ut = s_ssut && time_ok;
    if (key != s_ss_min || ut != s_ss_ut) {
        char ubuf[16] = "";
        time_t now_s = time(NULL);
        struct tm u;
        if (ut && gmtime_r(&now_s, &u)) snprintf(ubuf, sizeof(ubuf), "UTC %02d:%02d", u.tm_hour, u.tm_min);
        lv_label_set_text(l_ss_utc, ubuf);
        s_ss_ut = ut;
        moved = true;
    }
    if (key != s_ss_min) {
        if (s_ss_min != -1) s_ss_auto = (s_ss_auto + 1) % 10;     // Авто: каждую минуту следующий цвет
        s_ss_min = key;
        char buf[8], dbuf[48];
        static const char *WD[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
        static const char *MO[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
        if (time_ok) {
            snprintf(buf, sizeof(buf), "%02d:%02d", tm->tm_hour, tm->tm_min);
            int n = snprintf(dbuf, sizeof(dbuf), "%s, %d %s", WD[tm->tm_wday % 7], tm->tm_mday, MO[tm->tm_mon % 12]);
            if (s_sstp && sensors_env_ok() && n > 0 && n < (int)sizeof(dbuf))
                snprintf(dbuf + n, sizeof(dbuf) - n, " \xC2\xB7 %.1f\xC2\xB0", sensors_temp());     // « · 23.2°»
        } else {
            snprintf(buf, sizeof(buf), "--:--");
            dbuf[0] = 0;
        }
        lv_label_set_text(l_ss, buf);
        lv_label_set_text(l_ss_date, dbuf);
        if (s_ss_px) {
            s_ss_hm[0] = buf[0]; s_ss_hm[1] = buf[1]; s_ss_hm[2] = buf[3]; s_ss_hm[3] = buf[4];
            lv_obj_invalidate(s_ss_px);
        }
        moved = true;
    }
    // медленный дрейф: на 1 px раз в 2 с вверх-вниз и раз в 14 с вбок, отскок от краёв — нагрузка
    // размазана по экрану, ни одна точка не горит подолгу
    uint32_t now = app_millis();
    if (now - s_ss_step_ms >= SS_DRIFT_MS) {
        s_ss_step_ms = now;
        s_ss_y += s_ss_vy;
        if (++s_ss_xn >= SS_SIDE_DIV) {
            s_ss_xn = 0;
            if (s_ss_x >= SS_SIDE) s_ss_vx = -1;
            else if (s_ss_x <= -SS_SIDE) s_ss_vx = 1;
            s_ss_x += s_ss_vx;
        }
        moved = true;
    }
    if (moved) { s_ss_size = s_ssz; saver_place(); }
    lv_color_t c = saver_color();
    if (!lv_color_eq(lv_obj_get_style_text_color(l_ss, 0), c)) {
        lv_obj_set_style_text_color(l_ss, c, 0);
        lv_obj_set_style_text_color(l_ss_date, c, 0);
        lv_obj_set_style_text_color(l_ss_utc, c, 0);
        if (s_ss_px) lv_obj_invalidate(s_ss_px);
    }
}

// Смена темы: фон, верхняя строка, OTA, циферблат заново; шторка/календарь/список закрываются, плеер пересоздаётся
static void theme_apply(bool light)
{
    s_light = light;
    s_miss_dirty = true;                                // ряд пропущенных и значок Wi-Fi — в новых цветах
    s_wlvl = -1;
    s_bt_st = -1;
    s_usbi_st = -1;
    lv_obj_set_style_bg_color(s_scr, C_BG, 0);
    lv_obj_set_style_text_color(l_wifi, C_MUTED, 0);
    lv_obj_set_style_text_color(l_batt, C_MUTED, 0);
    lv_obj_set_style_text_color(l_bell, C_MUTED, 0);
    if (l_env) lv_obj_set_style_text_color(l_env, C_GREY, 0);
    lv_obj_set_style_bg_color(s_ota_layer, C_BG, 0);
    lv_obj_set_style_text_color(l_ota, C_TEXT, 0);
    lv_obj_set_style_bg_color(s_ota_bar, C_LINE, LV_PART_MAIN);
    shade_close(false);
    cal_close(false);
    nl_close();
    if (s_pl) pl_open();
    face_build(s_face);
    ESP_LOGI(TAG, "Theme %s", light ? "light" : "dark");
}

void ui_update(void)
{
    app_state_t st;
    app_state_get(&st);
    char buf[256];

    if (s_face_built != s_face) face_build(s_face);    // сменили циферблат (в настройках или долгим нажатием)

    // Wi-Fi: при подключении только значок (имя сети — на экране с QR)
    switch (st.mode) {
    case NET_CONNECTED:
        if (lv_label_get_text(l_wifi)[0]) lv_label_set_text(l_wifi, "");
        lv_obj_set_style_text_color(l_wifi, C_MUTED, 0);
        break;
    case NET_CONNECTING:
        snprintf(buf, sizeof(buf), LV_SYMBOL_REFRESH " %s", st.ssid);
        lv_label_set_text(l_wifi, buf);
        lv_obj_set_style_text_color(l_wifi, C_WARN, 0);
        break;
    case NET_SETUP_AP:
        lv_label_set_text(l_wifi, LV_SYMBOL_SETTINGS " Setup");
        lv_obj_set_style_text_color(l_wifi, C_WARN, 0);
        break;
    default:
        lv_label_set_text(l_wifi, LV_SYMBOL_WIFI " …");
        break;
    }
    wsig_set(st.mode != NET_CONNECTED ? 0 : st.rssi >= -60 ? 3 : st.rssi >= -70 ? 2 : 1);
    {
        ble_music_t bm;
        ble_music_get(&bm);
        // пока Wi-Fi не подключён, на его месте текст — значок Bluetooth не показываем
        bt_set(st.mode != NET_CONNECTED ? 0 : ble_enabled() ? (bm.connected ? 1 : 2) : ble_auto_off() ? 2 : 0);
    }
    {
        bool empty = !lv_label_get_text(l_wifi)[0];       // пустая подпись Wi-Fi не занимает место в строке
        if (empty != lv_obj_has_flag(l_wifi, LV_OBJ_FLAG_HIDDEN)) {
            if (empty) lv_obj_add_flag(l_wifi, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_remove_flag(l_wifi, LV_OBJ_FLAG_HIDDEN);
        }
        // значок USB вместо строки «Connected to computer» (пока на месте Wi-Fi текст, ему места нет)
        int u = empty && storage_usb_state() == USB_MTP;
        if (u != s_usbi_st) {
            s_usbi_st = u;
            lv_obj_set_style_text_color(l_usbi, C_MUTED, 0);
            if (u) lv_obj_remove_flag(l_usbi, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(l_usbi, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (s_miss_dirty) missed_draw();

    batt_update(&st);                                  // полоска батареи

    // Часы
    struct tm tm;
    uint32_t now = app_millis();
    bool time_ok = clock_local(&tm);
    {
        bool want = s_theme == 1 || (s_theme == 2 && time_ok && !is_night(&tm, time_ok));   // авто: светлая днём
        if (want != s_light) theme_apply(want);
        static int acc_shown = -1;                      // сменили цвет темы (или «цветное время») в веб-меню — перерисовать
        int acc_now = s_acc + (s_ctime ? 100 : 0);
        if (acc_shown < 0) acc_shown = acc_now;
        else if (acc_shown != acc_now) { acc_shown = acc_now; theme_apply(s_light); }
    }
    if (s_face_built == 0) face0_update(&tm, time_ok);
    else if (s_face_built == 1) face1_update(&tm, time_ok);
    else if (s_face_built == 3) face3_update(&tm, time_ok);
    else face2_update(&tm, time_ok);
    if (time_ok) {
        snprintf(buf, sizeof(buf), "%02d:%02d", tm.tm_hour, tm.tm_min);
        lv_label_set_text(l_qr_time, buf);
        // Раз в минуту чуть сдвигаем картинку (до ±8 px), чтобы цифры не выжгли AMOLED
        if (tm.tm_min != s_shift_min) {
            s_shift_min = tm.tm_min;
            static const int8_t P[] = { 0, 4, 8, 4, 0, -4, -8, -4 };
            lv_obj_set_pos(s_main, P[tm.tm_min % 8], P[(tm.tm_min / 8 + 2) % 8]);
        }
    } else {
        lv_label_set_text(l_qr_time, "");
    }

    // Подсказки и кнопка USB-флешки
    usb_state_t us = storage_usb_state();
    bool hint = true;
    if (us == USB_PC || us == USB_CUBE) {
        lv_obj_remove_flag(s_usb_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_color(l_hint, C_MUTED, 0);
        lv_label_set_text(l_usb_btn, us == USB_PC ? LV_SYMBOL_REFRESH "  Refresh" : LV_SYMBOL_USB "  Give to computer");
        lv_label_set_text(l_hint, us == USB_PC ? "Files are with the computer.\nRefresh only after copying is done"
                                               : "Files are with CubiX.\nThe computer cannot see them now");
    } else {
        lv_obj_add_flag(s_usb_btn, LV_OBJ_FLAG_HIDDEN);
        if (!time_ok) {
            lv_label_set_text(l_hint, st.mode == NET_CONNECTED ? "Setting time…" : "Time not set: open the\nCubiX page on your phone");
        } else if (st.storage_sd_bad) {
            lv_label_set_text(l_hint, LV_SYMBOL_WARNING " microSD not readable (needs FAT32):\nformat it in Settings on the CubiX page");
        } else if (!st.storage_ok) {
            lv_label_set_text(l_hint, LV_SYMBOL_WARNING " Storage not available");
        } else if (!st.storage_sd) {
            lv_label_set_text(l_hint, LV_SYMBOL_SD_CARD " No microSD card:\nfiles in internal memory");
        } else {
            lv_label_set_text(l_hint, "");
            hint = false;
        }
        lv_obj_set_style_text_color(l_hint, st.storage_ok && st.storage_sd ? C_MUTED : C_WARN, 0);
    }
    // на циферблате iOS строка температуры уступает место кнопке USB и подсказкам
    bool usb_btn = !lv_obj_has_flag(s_usb_btn, LV_OBJ_FLAG_HIDDEN);
    // строка «°C / hPa» появится, когда подключим датчик BME280 (пока прячем, чтобы не было прочерков)
    if (s_face_built == 0) face0_env_visible(false, !usb_btn);
    // «Датчики»: строка влажности/давления уступает место подсказке и кнопке USB
    if (s_face_built == 3) {
        if (usb_btn || hint) lv_obj_add_flag(F3.press, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(F3.press, LV_OBJ_FLAG_HIDDEN);
    }
    // Температура, влажность, давление — внизу на любом циферблате (если датчик есть и место свободно)
    {
        bool show = sensors_env_ok() && !usb_btn && !hint && s_face_built != 3 && s_face_built != 2;   // на «Датчиках» и «Пикселях» своя строка
        if (s_face_built == 2 && F2.env) {
            buf[0] = 0;
            if (sensors_env_ok() && !usb_btn && !hint) {
                int tt = (int)lroundf(sensors_temp() * 10);
                int n = snprintf(buf, sizeof(buf), "%s%d.%d\xC2\xB0   ", tt < 0 ? "-" : "", abs(tt) / 10, abs(tt) % 10);
                if (sensors_has_hum()) n += snprintf(buf + n, sizeof(buf) - n, "%d%% RH   ", (int)lroundf(sensors_hum()));
                n += snprintf(buf + n, sizeof(buf) - n, "%d hPa", (int)lroundf(sensors_press()));
                int tr = sensors_press_trend();
                const char *arrow = tr > 0 ? "\xE2\x86\x91" : tr < 0 ? "\xE2\x86\x93" : tr == 0 ? "\xE2\x86\x92" : "";
                if (*arrow) {
                    lv_color_t a = C_IOS_RED;
                    snprintf(buf + n, sizeof(buf) - n, " #%02X%02X%02X %s#", a.red, a.green, a.blue, arrow);
                }
            }
            if (strcmp(lv_label_get_text(F2.env), buf) != 0) lv_label_set_text(F2.env, buf);
        }
        if (show) {
            float t = sensors_temp();
            int tt = (int)lroundf(t * 10);
            if (sensors_has_hum())
                snprintf(buf, sizeof(buf), "%d.%d°C     %d%%     %d hPa", tt / 10, abs(tt % 10), (int)lroundf(sensors_hum()), (int)lroundf(sensors_press()));
            else
                snprintf(buf, sizeof(buf), "%d.%d°C     %d hPa", tt / 10, abs(tt % 10), (int)lroundf(sensors_press()));
            if (t < 0 && tt / 10 == 0) memmove(buf + 1, buf, strlen(buf) + 1), buf[0] = '-';
            if (strcmp(lv_label_get_text(l_env), buf) != 0) lv_label_set_text(l_env, buf);
            lv_obj_remove_flag(l_env, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(l_env, LV_OBJ_FLAG_HIDDEN);
        }
    }

    // Новые файлы: значок с числом слева от батареи (пропадает, когда открыли список файлов на странице)
    // Будильник: значок с ближайшим временем, экран звонка; перед ним — перечёркнутый динамик, если «Sound off»
    {
        char t[8];
        const char *mu = audio_muted() ? "#FF3B30 " LV_SYMBOL_MUTE "#" : "";
        const char *sp = audio_muted() ? "     " : "";
        if (alarm_snoozed()) snprintf(buf, sizeof(buf), "%s%s" LV_SYMBOL_BELL " snooze", mu, sp);
        else if (alarm_next(t, sizeof(t))) snprintf(buf, sizeof(buf), "%s%s" LV_SYMBOL_BELL " %s", mu, sp, t);
        else snprintf(buf, sizeof(buf), "%s", mu);
        if (strcmp(lv_label_get_text(l_bell), buf) != 0) lv_label_set_text(l_bell, buf);
    }
    // Новые файлы — слева от будильника (или в правом углу, если будильника нет)
    {
        int nf;
        portENTER_CRITICAL(&s_fr_mux);
        nf = s_newf;
        portEXIT_CRITICAL(&s_fr_mux);
        if (nf > 99) nf = 99;
        if (nf) snprintf(buf, sizeof(buf), LV_SYMBOL_FILE " %d", nf);
        else buf[0] = 0;
        static char last_b[40];
        bool chg = strcmp(lv_label_get_text(l_newf), buf) != 0;
        if (chg) lv_label_set_text(l_newf, buf);
        if (nf && (chg || strcmp(last_b, lv_label_get_text(l_bell)) != 0)) {   // будильник сменил ширину
            strlcpy(last_b, lv_label_get_text(l_bell), sizeof(last_b));
            lv_obj_update_layout(l_bell);
            if (last_b[0]) lv_obj_align_to(l_newf, l_bell, LV_ALIGN_OUT_LEFT_MID, -16, 0);
            else lv_obj_align(l_newf, LV_ALIGN_TOP_RIGHT, -40, 40);
        }
    }
    bool ringing = alarm_ringing();
    // «Файл получен» — ~3 с, тихий звук (ночью без звука); пачка файлов — «N files»
    {
        int fn; bool phone;
        portENTER_CRITICAL(&s_fr_mux);
        fn = s_fr_pend.n;
        s_fr_pend.n = 0;
        phone = s_fr_pend.phone;
        if (fn) memcpy(s_fr_name, s_fr_pend.name, sizeof(s_fr_name));
        portEXIT_CRITICAL(&s_fr_mux);
        if (fn && s_frcv && !ringing && !st.ota_running) {
            bool first = !s_fr;
            overlay_wake();
            s_fr_count = first ? fn : s_fr_count + fn;
            fr_show(phone);
            s_fr_ms = now;
            if (first && !audio_busy() && !audio_muted()) {         // ночью тоже: тишина — «Sound off» в шторке
                ble_cfg_t cfg;
                ble_cfg_get(&cfg);
                audio_play_file(cfg.nsf, AUDIO_BELL, false);
            }
        }
        if (s_fr) lv_obj_move_foreground(s_fr);
        if (s_fr && now - s_fr_ms > FR_SHOW_MS) { fr_close(); overlay_done(); }
    }
    // уведомление с iPhone — на весь экран на 5 секунд, со звуком (ночью тихо и тусклее)
    {
        ble_ntf_t n;
        if (ble_ntf_pop(&n) && !ringing && !st.ota_running) {
            ble_cfg_t cfg;
            ble_cfg_get(&cfg);
            overlay_wake();
            if (n.call && ble_call_active(n.uid)) {
                call_show(&n);                            // пропущенный звонок iPhone пришлёт отдельным уведомлением
            } else {
                missed_add(n.app);
                nt_show(&n, cfg.nmode);
            }
            s_nt_ms = now;
            if (cfg.nsnd && !audio_busy() && !audio_muted())
                audio_play_file(cfg.nsf, AUDIO_BELL, false);
        }
        if (s_nt) lv_obj_move_foreground(s_nt);
        if (s_nt && (s_nt_call ? now - s_nt_ms > CALL_SHOW_MS || !ble_call_active(s_nt_call)
                               : now - s_nt_ms > NTF_SHOW_MS)) { nt_close(); overlay_done(); }
    }
    if (s_pl) {
        ble_cfg_t cfg;
        ble_cfg_get(&cfg);
        if (cfg.pstyle != s_pl_style) pl_open();           // сменили вид плеера на странице
        pl_update(&tm, time_ok);
    }
    ring_show(ringing);
    if (ringing) {
        s_screen_off = false;
        lv_display_trigger_activity(NULL);
        if (time_ok) {
            snprintf(buf, sizeof(buf), "%02d:%02d", tm.tm_hour, tm.tm_min);
            lv_label_set_text(l_ring_time, buf);
        }
        static bool blink;
        blink = !blink;                                   // время мигает: белое / красное
        lv_obj_set_style_text_color(l_ring_time, blink ? C_TEXT : C_IOS_RED, 0);
        lv_obj_move_foreground(s_ring);
    }

    // Обновление прошивки
    if (st.ota_running) {
        lv_obj_remove_flag(s_ota_layer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_ota_layer);
        snprintf(buf, sizeof(buf), "Updating firmware… %d%%", st.ota_percent);
        lv_label_set_text(l_ota, buf);
        lv_bar_set_value(s_ota_bar, st.ota_percent, LV_ANIM_OFF);
        lv_display_trigger_activity(NULL);
    } else {
        lv_obj_add_flag(s_ota_layer, LV_OBJ_FLAG_HIDDEN);
    }

    // QR: обновляем данные (сеть могла смениться) и закрываем сам через 30 с
    if (s_qr_open) {
        fill_qr(&st);
        if (now - s_qr_opened_ms > QR_AUTOCLOSE_MS) ui_toggle_qr();
    }

    // Календарь закрывается сам через 15 с без касаний
    uint32_t idle_ms = lv_display_get_inactive_time(NULL);
    if (s_cal && idle_ms > CAL_AUTOCLOSE_MS) cal_close(true);
    if (s_shade && idle_ms > SHADE_AUTOCLOSE_MS) shade_close(true);
    // Плеер сам открывается, когда на iPhone пошла музыка (если ничего другого не открыто),
    // пока играет — не закрывается; после паузы: сам открытый — через минуту, открытый рукой — через 2 мин без касаний
    {
        static bool was_play, pend;
        static uint32_t stop_ms;                                   // когда музыка встала (0 — ещё не играла)
        ble_music_t mu;
        ble_music_get(&mu);
        bool playing = mu.connected && mu.ams && mu.state == 1;
        if (playing && !was_play && (stop_ms == 0 || now - stop_ms > 3000)) pend = true;   // короткие паузы между треками не в счёт
        if (!playing && was_play) stop_ms = now ? now : 1;
        was_play = playing;
        if (!playing || s_pl) pend = false;
        if (pend) {
            ble_cfg_t cfg;
            ble_cfg_get(&cfg);
            if (!cfg.pauto) pend = false;
            else if (!s_cal && !s_shade && !s_nl && !s_fl && !s_qr_open && !s_nt && !s_fr && !ringing && !st.ota_running) {
                pl_open();
                s_pl_auto = true;
                pend = false;
            }
        }
        if (s_pl && !playing) {
            bool paused_long = stop_ms == 0 || now - stop_ms > PLAYER_AUTOCLOSE_AUTO_MS;
            if (s_pl_auto ? (paused_long && idle_ms > PLAYER_AUTOCLOSE_AUTO_MS) : idle_ms > PLAYER_AUTOCLOSE_MS) pl_close(true);
        }
    }
    if (s_nl && idle_ms > NL_AUTOCLOSE_MS) nl_close();
    ev_tick();
    fl_idle_close(idle_ms);
    if (s_shade) shade_fill_sound();

    // Яркость: AMOLED боится выгорания — приглушаем и гасим экран, когда им не пользуются
    abr_step();
    int normal = bright_normal();
    if (s_ovr && idle_ms < now - s_ovr_ms) s_ovr = 0;     // после возврата в сон экран тронули
    int lvl = 0;
    if (s_off_s && idle_ms > (uint32_t)s_off_s * 1000) lvl = 2;
    else if (s_dim_s && idle_ms > (uint32_t)s_dim_s * 1000) lvl = 1;
    // расписание (например 23:00–07:00): экран чёрный, касание будит на 30 с
    bool sched = false;
    if (s_sch && time_ok && s_sch_from != s_sch_to) {
        int m = tm.tm_hour * 60 + tm.tm_min;
        sched = s_sch_from < s_sch_to ? (m >= s_sch_from && m < s_sch_to) : (m >= s_sch_from || m < s_sch_to);
        if (sched && idle_ms > SCHED_IDLE_MS) lvl = 2;
    }
    if (s_ovr > lvl) lvl = s_ovr;
    if (s_qr_open || s_nt || s_fr || s_nl) lvl = 0;
    s_sleep = lvl;
    if (s_ss_force && lvl != 2) s_ss_force = false;      // экран тронули — режим кончился
    bool saver = !ringing && !s_screen_off && lvl == 2 && ((s_saver && !sched) || s_ss_force);
    // на батарее бегущие часы горят 10 минут, потом экран чёрный; на зарядке — сколько угодно
    static uint32_t ss_since;
    if (!saver) ss_since = 0;
    else if (!st.pmu_ok || st.usb_power || !ss_since) ss_since = now | 1;
    else if (now - ss_since > SAVER_BATT_MS) saver = false;
    saver_show(saver, &tm, time_ok);
    if (s_splash) {
        // заставка сама ведёт яркость (плавное появление)
    } else if (ringing) {
        set_brightness(100);
    } else if (s_screen_off) {
        set_brightness(0);
    } else if (saver) {
        int d = normal * s_ssbr / 100;                        // ползунок яркости бегущих часов
        set_brightness(d < BRIGHT_MIN + 1 ? BRIGHT_MIN + 1 : d);
    } else if (lvl == 2) {
        set_brightness(0);
    } else if (lvl == 1) {
        int d = normal * s_dimp / 100;      // в простое — доля обычной яркости (25/50/75%)
        set_brightness(d < BRIGHT_MIN ? BRIGHT_MIN : d);
    } else {
        set_brightness(normal);
    }
}

void ui_toggle_qr(void)
{
    s_qr_open = !s_qr_open;
    if (s_qr_open) {
        cal_close(false);
        shade_close(false);
        nl_close();
        app_state_t st;
        app_state_get(&st);
        fill_qr(&st);
        s_qr_opened_ms = app_millis();
        lv_obj_set_y(s_qr_layer, 0);
        lv_obj_remove_flag(s_qr_layer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_qr_layer);
        s_screen_off = false;
        s_sleep = 0; s_ovr = 0;
        lv_display_trigger_activity(NULL);
        set_brightness(bright_normal());
    } else {
        lv_obj_add_flag(s_qr_layer, LV_OBJ_FLAG_HIDDEN);
        set_brightness(bright_normal());
    }
}

// Двойное нажатие PWR: сразу бегущие часы (даже если в настройках выключены или идёт расписание)
void ui_saver_now(void)
{
    if (s_qr_open) ui_toggle_qr();
    cal_close(false);
    shade_close(false);
    nl_close();
    s_screen_off = false;
    s_ss_force = true;
    s_ovr = 2;
    s_ovr_ms = app_millis();
}

void ui_wake(void)
{
    s_ss_force = false;
    s_screen_off = false;
    s_sleep = 0; s_ovr = 0; s_back = 0;
    lv_display_trigger_activity(NULL);
    set_brightness(bright_normal());
}

bool ui_cal_step(int d)
{
    if (!s_cal) return false;
    if (!ui_is_awake()) { ui_wake(); return true; }   // погасший экран кнопка только будит
    cal_step(d);
    lv_display_trigger_activity(NULL);
    return true;
}

bool ui_is_awake(void)
{
    return !s_screen_off && s_sleep == 0;
}

bool ui_is_lit(void)                     // экран виден: светится или приглушён (не погашен)
{
    return !s_screen_off && s_sleep < 2;
}

void ui_toggle_screen(void)
{
    if (!s_screen_off && s_sleep == 2) { ui_wake(); return; }   // уже тёмный по таймеру — PWR будит
    s_screen_off = !s_screen_off;
    if (s_screen_off) {
        if (s_qr_open) ui_toggle_qr();
        cal_close(false);
        shade_close(false);
        nl_close();
        set_brightness(0);
    } else {
        ui_wake();
    }
}
