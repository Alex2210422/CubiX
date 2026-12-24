#include "views.h"
#include <stdio.h>
#include <string.h>
#include "lvgl.h"

LV_FONT_DECLARE(font_time);             // Roboto Condensed SemiBold, только цифры

static lv_color_t s_fg, s_bg;

static lv_obj_t *text(const char *s, const lv_font_t *font, int y)
{
    lv_obj_t *l = lv_label_create(lv_screen_active());
    lv_obj_set_width(l, 196);
    lv_obj_set_height(l, lv_font_get_line_height(font));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, s_fg, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, s);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
    return l;
}

// Код всегда чёрный на белом: перевёрнутый читают не все телефоны
static void qr(const char *s, int size, int y)
{
    lv_obj_t *q = lv_qrcode_create(lv_screen_active());
    lv_qrcode_set_size(q, size);
    lv_qrcode_set_dark_color(q, lv_color_black());
    lv_qrcode_set_light_color(q, lv_color_white());
    lv_qrcode_update(q, s, strlen(s));
    lv_obj_set_style_border_color(q, lv_color_white(), 0);
    lv_obj_set_style_border_width(q, 6, 0);
    lv_obj_align(q, LV_ALIGN_TOP_MID, 0, y);
}

static void clock_view(const view_model_t *m)
{
    static const char *const WD[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char *const MO[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    char b[32];
    bool env = m->env[0] != 0;
    int y = env ? 0 : 14;                                // без датчика всё чуть ниже, по центру
    snprintf(b, sizeof(b), "%02d:%02d", m->hour, m->min);
    text(b, &font_time, 34 + y);
    snprintf(b, sizeof(b), "%s, %d %s", WD[m->wday % 7], m->mday, MO[m->mon % 12]);
    text(b, &lv_font_montserrat_28, 114 + y);
    if (env) text(m->env, &lv_font_montserrat_20, 162);
}

static void calendar_view(const view_model_t *m)
{
    static const char *const MO[] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                      "September", "October", "November", "December" };
    static const char *const WD[] = { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" };
    static const uint8_t LEN[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    enum { X0 = 2, CW = 28, Y0 = 58, RH = 23 };
    char b[32];
    int days = LEN[m->mon % 12];
    if (m->mon == 1 && (m->year % 4 == 0 && (m->year % 100 != 0 || m->year % 400 == 0))) days = 29;
    int col = ((m->wday + 6) % 7 - (m->mday - 1) % 7 + 7) % 7;      // столбец первого числа, 0 = понедельник
    snprintf(b, sizeof(b), "%s %d", MO[m->mon % 12], m->year);
    text(b, &lv_font_montserrat_20, 6);
    for (int i = 0; i < 7; i++) {
        lv_obj_t *l = text(WD[i], &lv_font_montserrat_14, 0);
        lv_obj_set_width(l, CW);
        lv_obj_align(l, LV_ALIGN_TOP_LEFT, X0 + i * CW, 36);
    }
    for (int d = 1, row = 0; d <= days; d++) {
        snprintf(b, sizeof(b), "%d", d);
        lv_obj_t *l = text(b, &lv_font_montserrat_14, 0);
        lv_obj_set_size(l, CW - 2, RH - 1);
        lv_obj_set_style_pad_top(l, 3, 0);
        lv_obj_align(l, LV_ALIGN_TOP_LEFT, X0 + 1 + col * CW, Y0 + row * RH);
        if (d == m->mday) {                              // сегодня — вывернутый квадратик
            lv_obj_set_style_bg_color(l, s_fg, 0);
            lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(l, 5, 0);
            lv_obj_set_style_text_color(l, s_bg, 0);
        }
        if (++col == 7) { col = 0; row++; }
    }
}

static void check_view(void)
{
    static const lv_point_precise_t P[] = { { 36, 106 }, { 82, 152 }, { 164, 52 } };
    lv_obj_t *l = lv_line_create(lv_screen_active());
    lv_obj_set_size(l, 200, 200);
    lv_line_set_points(l, P, 3);
    lv_obj_set_style_line_width(l, 24, 0);
    lv_obj_set_style_line_rounded(l, true, 0);
    lv_obj_set_style_line_color(l, s_fg, 0);
}

void views_draw(const view_model_t *m)
{
    char b[160];
    lv_obj_t *scr = lv_screen_active();
    s_fg = m->inv ? lv_color_white() : lv_color_black();
    s_bg = m->inv ? lv_color_black() : lv_color_white();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, s_bg, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    switch (m->view) {
    case VIEW_START:
        text("CubiX Paper", &lv_font_montserrat_28, 56);
        text(m->ssid[0] ? "Connecting to" : "Starting", &lv_font_montserrat_14, 100);
        text(m->ssid, &lv_font_montserrat_14, 118);
        text(m->note, &lv_font_montserrat_14, 178);
        break;
    case VIEW_SETUP:
        snprintf(b, sizeof(b), "WIFI:T:WPA;S:%s;P:%s;;", m->ssid, m->pass);
        qr(b, 116, 0);
        text(m->ssid, &lv_font_montserrat_14, 130);
        snprintf(b, sizeof(b), "Password: %s", m->pass);
        text(b, &lv_font_montserrat_14, 147);
        text("192.168.4.1", &lv_font_montserrat_20, 170);
        break;
    case VIEW_READY:
        snprintf(b, sizeof(b), "http://%s/", m->ip);
        qr(b, 125, 0);
        text(m->ip, &lv_font_montserrat_20, 140);
        text("cubix-paper.local", &lv_font_montserrat_14, 163);
        text(m->note, &lv_font_montserrat_14, 181);
        break;
    case VIEW_UPDATING:
        text("Updating", &lv_font_montserrat_28, 70);
        text("Do not turn off", &lv_font_montserrat_14, 110);
        break;
    case VIEW_CLOCK:
        clock_view(m);
        break;
    case VIEW_CALENDAR:
        calendar_view(m);
        break;
    case VIEW_CHECK:
        check_view();
        break;
    }
}
