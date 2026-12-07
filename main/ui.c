// Экран кубика: большие часы; касание (или KEY) — QR-код для страницы обмена файлами.
#include "ui.h"
#include "display.h"
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "esp_log.h"
#include "app_state.h"
#include "clock.h"
#include "storage.h"

LV_FONT_DECLARE(font_cube_20);
LV_FONT_DECLARE(font_cube_28);
LV_FONT_DECLARE(font_cube_clock);

#define C_BG      lv_color_hex(0x000000)
#define C_TEXT    lv_color_hex(0xF2F2F2)
#define C_MUTED   lv_color_hex(0x8A8F98)
#define C_ACCENT  lv_color_hex(0x4F8CFF)
#define C_GREEN   lv_color_hex(0x3FB950)
#define C_WARN    lv_color_hex(0xF0B429)
#define C_RED     lv_color_hex(0xF85149)

#define BRIGHT_NORMAL   70      // % яркости
#define BRIGHT_DIM      5       // % в режиме ожидания
#define DIM_AFTER_MS    (3 * 60 * 1000)
#define QR_AUTOCLOSE_MS (90 * 1000)

static lv_obj_t *s_scr;
static lv_obj_t *s_main;                                    // экран часов (сдвигается против выгорания)
static lv_obj_t *l_wifi, *l_batt, *l_time, *l_date, *l_hint, *s_usb_btn, *l_usb_btn;
static lv_obj_t *s_qr_layer, *s_qr, *l_qr_time, *l_qr_ip, *l_qr_caption;
static lv_obj_t *s_ota_layer, *l_ota, *s_ota_bar;
static bool s_qr_open = false;
static uint32_t s_qr_opened_ms = 0;
static bool s_screen_off = false;
static int s_brightness = -1;
static int s_shift_min = -1;

static const char *WDAY[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *MONTH[] = { "January", "February", "March", "April", "May", "June", "July",
                               "August", "September", "October", "November", "December" };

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

static void usb_btn_cb(lv_event_t *e)
{
    storage_usb_toggle();
    lv_display_trigger_activity(NULL);
}

static void tap_cb(lv_event_t *e)
{
    if (!ui_is_awake()) ui_wake();      // первое касание приглушённого экрана только будит его
    else ui_toggle_qr();
}

void ui_init(void)
{
    s_scr = lv_screen_active();
    lv_obj_set_style_bg_color(s_scr, C_BG, 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_scr, tap_cb, LV_EVENT_CLICKED, NULL);

    s_main = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_main);
    lv_obj_set_size(s_main, LV_PCT(100), LV_PCT(100));
    lv_obj_remove_flag(s_main, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    // Верхняя строка: Wi-Fi слева, батарея справа
    l_wifi = mk_label(s_main, &font_cube_20, C_MUTED);
    lv_obj_align(l_wifi, LV_ALIGN_TOP_LEFT, 34, 26);
    lv_obj_set_width(l_wifi, 260);
    lv_label_set_long_mode(l_wifi, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(l_wifi, LV_TEXT_ALIGN_LEFT, 0);
    l_batt = mk_label(s_main, &font_cube_20, C_MUTED);
    lv_obj_align(l_batt, LV_ALIGN_TOP_RIGHT, -34, 26);

    // Большие часы и дата
    l_time = mk_label(s_main, &font_cube_clock, C_TEXT);
    lv_obj_align(l_time, LV_ALIGN_CENTER, 0, -30);
    l_date = mk_label(s_main, &font_cube_28, C_MUTED);
    lv_obj_set_width(l_date, 420);
    lv_label_set_long_mode(l_date, LV_LABEL_LONG_WRAP);
    lv_obj_align(l_date, LV_ALIGN_CENTER, 0, 72);

    l_hint = mk_label(s_main, &font_cube_20, C_MUTED);
    lv_label_set_text(l_hint, "Tap the screen for QR code");
    lv_obj_set_width(l_hint, 400);
    lv_label_set_long_mode(l_hint, LV_LABEL_LONG_WRAP);
    lv_obj_align(l_hint, LV_ALIGN_BOTTOM_MID, 0, -28);

    // Кнопка USB-флешки: видна, только когда кубик подключён к компьютеру
    s_usb_btn = lv_button_create(s_main);
    lv_obj_set_size(s_usb_btn, 300, 56);
    lv_obj_align(s_usb_btn, LV_ALIGN_BOTTOM_MID, 0, -92);
    lv_obj_set_style_radius(s_usb_btn, 28, 0);
    lv_obj_set_style_bg_color(s_usb_btn, C_ACCENT, 0);
    lv_obj_set_style_shadow_width(s_usb_btn, 0, 0);
    lv_obj_add_event_cb(s_usb_btn, usb_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(s_usb_btn, LV_OBJ_FLAG_HIDDEN);
    l_usb_btn = mk_label(s_usb_btn, &font_cube_20, lv_color_white());
    lv_obj_center(l_usb_btn);

    // Слой с QR-кодом (белый фон, чтобы телефон легко считал)
    s_qr_layer = lv_obj_create(s_scr);
    lv_obj_remove_style_all(s_qr_layer);
    lv_obj_set_size(s_qr_layer, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_qr_layer, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(s_qr_layer, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_qr_layer, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_qr_layer, tap_cb, LV_EVENT_CLICKED, NULL);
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
    lv_obj_set_style_bg_color(s_ota_bar, lv_color_hex(0x262D36), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_ota_bar, C_ACCENT, LV_PART_INDICATOR);
    lv_bar_set_range(s_ota_bar, 0, 100);

    set_brightness(BRIGHT_NORMAL);
    ui_update();
}

static const char *batt_symbol(int pct)
{
    if (pct >= 90) return LV_SYMBOL_BATTERY_FULL;
    if (pct >= 65) return LV_SYMBOL_BATTERY_3;
    if (pct >= 40) return LV_SYMBOL_BATTERY_2;
    if (pct >= 15) return LV_SYMBOL_BATTERY_1;
    return LV_SYMBOL_BATTERY_EMPTY;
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

void ui_update(void)
{
    app_state_t st;
    app_state_get(&st);
    char buf[256];

    // Wi-Fi
    switch (st.mode) {
    case NET_CONNECTED:
        snprintf(buf, sizeof(buf), LV_SYMBOL_WIFI " %s", st.ssid);
        lv_obj_set_style_text_color(l_wifi, C_MUTED, 0);
        break;
    case NET_CONNECTING:
        snprintf(buf, sizeof(buf), LV_SYMBOL_REFRESH " %s", st.ssid);
        lv_obj_set_style_text_color(l_wifi, C_WARN, 0);
        break;
    case NET_SETUP_AP:
        snprintf(buf, sizeof(buf), LV_SYMBOL_SETTINGS " Setup");
        lv_obj_set_style_text_color(l_wifi, C_WARN, 0);
        break;
    default:
        snprintf(buf, sizeof(buf), LV_SYMBOL_WIFI " …");
        break;
    }
    lv_label_set_text(l_wifi, buf);

    // Батарея
    if (!st.pmu_ok) {
        lv_label_set_text(l_batt, "");
    } else if (!st.batt_present) {
        lv_label_set_text(l_batt, LV_SYMBOL_USB);
    } else {
        snprintf(buf, sizeof(buf), "%s%s %d%%", st.charging ? LV_SYMBOL_CHARGE " " : "",
                 batt_symbol(st.batt_percent), st.batt_percent < 0 ? 0 : st.batt_percent);
        lv_label_set_text(l_batt, buf);
        lv_obj_set_style_text_color(l_batt, (st.batt_percent < 15 && !st.charging) ? C_RED : C_MUTED, 0);
    }

    // Часы
    struct tm tm;
    uint32_t now = app_millis();
    if (clock_local(&tm)) {
        snprintf(buf, sizeof(buf), "%02d:%02d", tm.tm_hour, tm.tm_min);
        lv_label_set_text(l_time, buf);
        lv_label_set_text(l_qr_time, buf);
        lv_obj_set_style_text_color(l_time, C_TEXT, 0);
        snprintf(buf, sizeof(buf), "%s, %s %d", WDAY[tm.tm_wday], MONTH[tm.tm_mon], tm.tm_mday);
        lv_label_set_text(l_date, buf);
        // Раз в минуту чуть сдвигаем картинку, чтобы цифры не выжгли AMOLED
        if (tm.tm_min != s_shift_min) {
            s_shift_min = tm.tm_min;
            lv_obj_set_pos(s_main, (tm.tm_min % 5) * 3 - 6, ((tm.tm_min / 5) % 5) * 3 - 6);
        }
    } else {
        lv_label_set_text(l_time, "--:--");
        lv_label_set_text(l_qr_time, "");
        lv_obj_set_style_text_color(l_time, C_MUTED, 0);
        lv_label_set_text(l_date, st.mode == NET_CONNECTED ? "Setting time…" : "Time not set: open the\nCubiX page on your phone");
    }

    // USB-флешка
    usb_state_t us = storage_usb_state();
    if (us == USB_PC || us == USB_CUBE) {
        lv_obj_remove_flag(s_usb_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_color(l_hint, C_MUTED, 0);
        lv_label_set_text(l_usb_btn, us == USB_PC ? LV_SYMBOL_REFRESH "  Refresh" : LV_SYMBOL_USB "  Give to computer");
        lv_label_set_text(l_hint, us == USB_PC ? "Files are with the computer.\nRefresh only after copying is done"
                                               : "Files are with CubiX.\nThe computer cannot see them now");
    } else {
        lv_obj_add_flag(s_usb_btn, LV_OBJ_FLAG_HIDDEN);
        if (st.storage_sd_bad) {
            lv_label_set_text(l_hint, LV_SYMBOL_WARNING " microSD not readable (needs FAT32):\nformat it in Settings on the CubiX page");
        } else if (!st.storage_ok) {
            lv_label_set_text(l_hint, LV_SYMBOL_WARNING " Storage not available");
        } else if (!st.storage_sd) {
            lv_label_set_text(l_hint, LV_SYMBOL_SD_CARD " No microSD card:\nfiles in internal memory");
        } else if (us == USB_MTP) {
            lv_label_set_text(l_hint, LV_SYMBOL_USB " Connected to computer");
        } else {
            lv_label_set_text(l_hint, "Tap the screen for QR code");
        }
        lv_obj_set_style_text_color(l_hint, st.storage_ok && st.storage_sd ? C_MUTED : C_WARN, 0);
    }

    // Обновление прошивки
    if (st.ota_running) {
        lv_obj_remove_flag(s_ota_layer, LV_OBJ_FLAG_HIDDEN);
        snprintf(buf, sizeof(buf), "Updating firmware… %d%%", st.ota_percent);
        lv_label_set_text(l_ota, buf);
        lv_bar_set_value(s_ota_bar, st.ota_percent, LV_ANIM_OFF);
        lv_display_trigger_activity(NULL);
    } else {
        lv_obj_add_flag(s_ota_layer, LV_OBJ_FLAG_HIDDEN);
    }

    // QR: обновляем данные (сеть могла смениться) и закрываем сам через 90 с
    if (s_qr_open) {
        fill_qr(&st);
        if (now - s_qr_opened_ms > QR_AUTOCLOSE_MS) ui_toggle_qr();
    }

    // Яркость: AMOLED боится выгорания — приглушаем экран, когда им не пользуются
    if (s_screen_off) {
        set_brightness(0);
    } else if (lv_display_get_inactive_time(NULL) > DIM_AFTER_MS && !s_qr_open) {
        set_brightness(BRIGHT_DIM);
    } else {
        set_brightness(BRIGHT_NORMAL);
    }
}

void ui_toggle_qr(void)
{
    s_qr_open = !s_qr_open;
    if (s_qr_open) {
        app_state_t st;
        app_state_get(&st);
        fill_qr(&st);
        s_qr_opened_ms = app_millis();
        lv_obj_remove_flag(s_qr_layer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_qr_layer);
        s_screen_off = false;
        lv_display_trigger_activity(NULL);
        set_brightness(100);                // QR лучше читается на полной яркости
    } else {
        lv_obj_add_flag(s_qr_layer, LV_OBJ_FLAG_HIDDEN);
        set_brightness(BRIGHT_NORMAL);
    }
}

void ui_wake(void)
{
    s_screen_off = false;
    lv_display_trigger_activity(NULL);
    set_brightness(BRIGHT_NORMAL);
}

bool ui_is_awake(void)
{
    return !s_screen_off && s_brightness > BRIGHT_DIM;
}

void ui_toggle_screen(void)
{
    s_screen_off = !s_screen_off;
    if (s_screen_off) {
        if (s_qr_open) ui_toggle_qr();
        set_brightness(0);
    } else {
        ui_wake();
    }
}
