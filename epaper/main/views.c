#include "views.h"
#include <stdio.h>
#include <string.h>
#include "lvgl.h"

static void text(const char *s, const lv_font_t *font, int y)
{
    lv_obj_t *l = lv_label_create(lv_screen_active());
    lv_obj_set_width(l, 196);
    lv_obj_set_height(l, lv_font_get_line_height(font));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_black(), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, s);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
}

static void qr(const char *s, int size, int y)
{
    lv_obj_t *q = lv_qrcode_create(lv_screen_active());
    lv_qrcode_set_size(q, size);
    lv_qrcode_set_dark_color(q, lv_color_black());
    lv_qrcode_set_light_color(q, lv_color_white());
    lv_qrcode_update(q, s, strlen(s));
    lv_obj_align(q, LV_ALIGN_TOP_MID, 0, y);
}

void views_draw(const view_model_t *m)
{
    char b[160];
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    switch (m->view) {
    case VIEW_START:
        text("CubiX Paper", &lv_font_montserrat_28, 56);
        text(m->ssid[0] ? "Connecting to" : "Starting", &lv_font_montserrat_14, 100);
        text(m->ssid, &lv_font_montserrat_14, 118);
        text(m->version, &lv_font_montserrat_14, 178);
        break;
    case VIEW_SETUP:
        snprintf(b, sizeof(b), "WIFI:T:WPA;S:%s;P:%s;;", m->ssid, m->pass);
        qr(b, 116, 4);
        text(m->ssid, &lv_font_montserrat_14, 126);
        snprintf(b, sizeof(b), "Password: %s", m->pass);
        text(b, &lv_font_montserrat_14, 144);
        text("192.168.4.1", &lv_font_montserrat_20, 168);
        break;
    case VIEW_READY:
        snprintf(b, sizeof(b), "http://%s/", m->ip);
        qr(b, 125, 6);
        text(m->ip, &lv_font_montserrat_20, 136);
        text("cubix-paper.local", &lv_font_montserrat_14, 160);
        text(m->version, &lv_font_montserrat_14, 179);
        break;
    case VIEW_UPDATING:
        text("Updating", &lv_font_montserrat_28, 70);
        text("Do not turn off", &lv_font_montserrat_14, 110);
        break;
    }
}
