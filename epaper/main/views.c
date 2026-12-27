#include "views.h"
#include <stdio.h>
#include <string.h>
#include "lvgl.h"

#include "ship.inc"

LV_FONT_DECLARE(font_time);             // Roboto Condensed SemiBold, только цифры
LV_FONT_DECLARE(font_date);             // тот же, 62 px: цифры, заглавные буквы дней и месяцев, «:°-»
LV_FONT_DECLARE(font_row);              // тот же, 50 px: цифры, буквы дней, «:°-»
LV_FONT_DECLARE(font_day);              // тот же, 21 px: числа календаря
LV_FONT_DECLARE(font_eta50);            // Roboto Condensed SemiBold, цифры, «:~», буквы месяцев и TBA
LV_FONT_DECLARE(font_big_b);            // Inter Bold и Light, 118 px, только цифры
LV_FONT_DECLARE(font_big_l);
LV_FONT_DECLARE(font_big96_b);          // они же помельче: снизу температура
LV_FONT_DECLARE(font_big96_l);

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

static const char *const WD3[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const MO3[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

// Строка от края до края экрана; base — где стоят буквы (низ цифр)
static void line(const char *s, const lv_font_t *font, int base, lv_text_align_t align)
{
    lv_obj_t *l = text(s, font, base - (font->line_height - font->base_line));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_style_text_align(l, align, 0);
}

static lv_obj_t *box(int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, s_fg, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}

static bool leap(int y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); }

// Номер недели (ISO: неделя принадлежит году, в котором её четверг). thu — число этого четверга,
// может выходить за месяц в обе стороны
static int iso_week(int year, int mon, int thu)
{
    static const int BEFORE[] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
    int doy = BEFORE[mon] + (mon > 1 && leap(year)) + thu, len = 365 + leap(year);
    if (doy < 1) doy += 365 + leap(year - 1);
    else if (doy > len) doy -= len;
    return (doy - 1) / 7 + 1;
}

static void cell(const char *s, int x, int y, int w)
{
    lv_obj_t *l = text(s, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(l, w);
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, x, y);
}

// Сетка месяца: слева номера недель за тонкой чертой; дни недели на y_wd, числа с y0, строка rh (rh6 — если недель шесть)
static void month_grid(const view_model_t *m, int y_wd, int y0, int rh, int rh6)
{
    static const char *const WD[] = { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" };
    static const uint8_t LEN[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    enum { WEEK_W = 21, X0 = 24, CW = 25 };
    char b[8];
    int mon = m->mon % 12, days = LEN[mon] + (mon == 1 && leap(m->year));
    int col = ((m->wday + 6) % 7 - (m->mday - 1) % 7 + 7) % 7;      // столбец первого числа, 0 = понедельник
    int rows = (col + days + 6) / 7;
    if (rows > 5) rh = rh6;
    int top = (rh - 17) / 2;
    for (int i = 0; i < 7; i++) cell(WD[i], X0 + i * CW, y_wd, CW);
    for (int r = 0; r < rows; r++) {
        snprintf(b, sizeof(b), "%d", iso_week(m->year, mon, r * 7 + 4 - col));
        cell(b, 0, y0 + r * rh + top, WEEK_W);
    }
    box(WEEK_W + 1, y0, 1, rows * rh - 1);
    for (int d = 1, row = 0; d <= days; d++) {
        snprintf(b, sizeof(b), "%d", d);
        lv_obj_t *l = text(b, &font_day, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
        lv_obj_set_size(l, CW - 1, rh - 1);
        lv_obj_set_style_pad_top(l, (rh - 1 - lv_font_get_line_height(&font_day) + 1) / 2, 0);
        lv_obj_align(l, LV_ALIGN_TOP_LEFT, X0 + col * CW, y0 + row * rh);
        if (d == m->mday) {                              // сегодня — вывернутый квадратик
            lv_obj_set_style_bg_color(l, s_fg, 0);
            lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(l, 5, 0);
            lv_obj_set_style_text_color(l, s_bg, 0);
        }
        if (++col == 7) { col = 0; row++; }
    }
}

// Знаки 5×7 из квадратиков, шаг c px (сам квадратик на 1 px меньше), между знаками 4 px. «:» — один столбец, «°» — два, «-» — три, пробел — два.
// Без draw только считает ширину
static int pixels(const char *s, int x, int y, int c, bool draw)
{
    static const uint8_t DIG[10][7] = {
        { 14, 17, 17, 17, 17, 17, 14 }, { 4, 12, 4, 4, 4, 4, 14 }, { 14, 17, 1, 2, 4, 8, 31 }, { 31, 2, 4, 2, 1, 17, 14 },
        { 2, 6, 10, 18, 31, 2, 2 }, { 31, 16, 30, 1, 1, 17, 14 }, { 6, 8, 16, 30, 17, 17, 14 }, { 31, 1, 2, 4, 8, 8, 8 },
        { 14, 17, 17, 14, 17, 17, 14 }, { 14, 17, 17, 15, 1, 2, 12 },
    };
    static const uint8_t LET[26][7] = {
        ['A' - 'A'] = { 14, 17, 17, 31, 17, 17, 17 }, ['B' - 'A'] = { 30, 17, 17, 30, 17, 17, 30 }, ['C' - 'A'] = { 14, 17, 16, 16, 16, 17, 14 },
        ['D' - 'A'] = { 30, 17, 17, 17, 17, 17, 30 }, ['E' - 'A'] = { 31, 16, 16, 30, 16, 16, 31 }, ['F' - 'A'] = { 31, 16, 16, 30, 16, 16, 16 },
        ['G' - 'A'] = { 14, 17, 16, 23, 17, 17, 14 }, ['H' - 'A'] = { 17, 17, 17, 31, 17, 17, 17 }, ['I' - 'A'] = { 14, 4, 4, 4, 4, 4, 14 },
        ['J' - 'A'] = { 7, 2, 2, 2, 2, 18, 12 }, ['L' - 'A'] = { 16, 16, 16, 16, 16, 16, 31 }, ['M' - 'A'] = { 17, 27, 21, 21, 17, 17, 17 },
        ['N' - 'A'] = { 17, 25, 21, 19, 17, 17, 17 }, ['O' - 'A'] = { 14, 17, 17, 17, 17, 17, 14 }, ['P' - 'A'] = { 30, 17, 17, 30, 16, 16, 16 },
        ['R' - 'A'] = { 30, 17, 17, 30, 20, 18, 17 }, ['S' - 'A'] = { 15, 16, 16, 14, 1, 1, 30 }, ['T' - 'A'] = { 31, 4, 4, 4, 4, 4, 4 },
        ['U' - 'A'] = { 17, 17, 17, 17, 17, 17, 14 }, ['V' - 'A'] = { 17, 17, 17, 17, 17, 10, 4 }, ['W' - 'A'] = { 17, 17, 17, 21, 21, 27, 17 },
        ['Y' - 'A'] = { 17, 17, 10, 4, 4, 4, 4 },
    };
    static const uint8_t COLON[7] = { 0, 0, 16, 0, 16 }, DEG[7] = { 24, 24 }, MINUS[7] = { 0, 0, 0, 28 }, SPACE[7];
    int x0 = x;
    for (; *s; s++) {
        const uint8_t *g = SPACE;
        int w = 5;
        if (*s >= '0' && *s <= '9') g = DIG[*s - '0'];
        else if (*s >= 'A' && *s <= 'Z') g = LET[*s - 'A'];
        else if (*s == ':') { g = COLON; w = 1; }
        else if (*s == '-') { g = MINUS; w = 3; }
        else if (*s == ' ') w = 2;
        else if ((uint8_t)*s == 0xC2) { g = DEG; w = 2; s++; }       // «°» в UTF-8 — два байта
        for (int r = 0; draw && r < 7; r++)
            for (int k = 0; k < w; k++)
                if (g[r] & (16 >> k)) box(x + k * c, y + r * c, c - 1, c - 1);
        x += w * c + 4;
    }
    return x - x0 - 5;
}

static void pixels_mid(const char *s, int y, int c) { pixels(s, (200 - pixels(s, 0, 0, c, false)) / 2, y, c, true); }

// Экран 200×200 занят целиком. Температура не отнимает место у даты: встаёт в строку к дню недели
static void clock_view(const view_model_t *m)
{
    char tm[8], wd[8], date[12], deg[16], b[8];
    snprintf(tm, sizeof(tm), "%02d:%02d", m->hour, m->min);
    strcpy(wd, WD3[m->wday % 7]);
    snprintf(date, sizeof(date), "%d %s", m->mday, MO3[m->mon % 12]);
    for (char *p = wd; *p; p++) if (*p >= 'a') *p -= 32;             // в шрифтах часов только заглавные
    for (char *p = date; *p; p++) if (*p >= 'a') *p -= 32;
    snprintf(deg, sizeof(deg), "%d°", m->temp);

    switch (m->face) {
    case FACE_BIG:
        snprintf(b, sizeof(b), "%02d", m->hour);
        if (m->env) line(b, &font_big96_b, 73, LV_TEXT_ALIGN_CENTER); else text(b, &font_big_b, 4);
        snprintf(b, sizeof(b), "%02d", m->min);
        if (m->env) line(b, &font_big96_l, 151, LV_TEXT_ALIGN_CENTER); else text(b, &font_big_l, 102);
        if (m->env) line(deg, &font_row, 196, LV_TEXT_ALIGN_CENTER);
        break;
    case FACE_PIXEL:
        pixels_mid(tm, 15, 8);
        if (m->env) {
            int c = 6;                                   // «MON 23°» — чуть мельче даты, «MON -10°» — ещё мельче
            while (c > 4 && pixels(wd, 0, 0, c, false) + pixels(deg, 0, 0, c, false) > 170) c--;
            pixels(wd, 8, 85 + (6 - c) * 7 / 2, c, true);
            pixels(deg, 192 - pixels(deg, 0, 0, c, false), 85 + (6 - c) * 7 / 2, c, true);
        } else pixels_mid(wd, 85, 6);
        pixels_mid(date, 142, 6);
        break;
    case FACE_MONTH:
        if (m->env) {
            line(tm, &font_row, 48, LV_TEXT_ALIGN_LEFT);
            line(deg, m->temp > -10 ? &font_row : &lv_font_montserrat_28, 48, LV_TEXT_ALIGN_RIGHT);
        } else line(tm, &font_date, 52, LV_TEXT_ALIGN_CENTER);
        box(2, 62, 196, 2);
        month_grid(m, 70, 91, 21, 18);
        break;
    default:
        line(tm, &font_time, 73, LV_TEXT_ALIGN_CENTER);
        if (m->env) {
            line(wd, &font_row, 126, LV_TEXT_ALIGN_LEFT);
            line(deg, &font_row, 126, LV_TEXT_ALIGN_RIGHT);
        } else line(wd, &font_date, 130, LV_TEXT_ALIGN_CENTER);
        line(date, &font_date, 187, LV_TEXT_ALIGN_CENTER);
    }
}

static void calendar_view(const view_model_t *m)
{
    static const char *const MO[] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                      "September", "October", "November", "December" };
    char b[32];
    snprintf(b, sizeof(b), "%s %d", MO[m->mon % 12], m->year);
    text(b, &lv_font_montserrat_20, 6);
    month_grid(m, 36, 58, 23, 23);
}

// Время прибытия читают издалека, поэтому оно самое крупное
// Батарейка с процентами внутри, в правом верхнем углу. Пора зарядить — закрашена
static void battery(int pct)
{
    bool low = pct <= 10;
    int w = pct > 99 ? 33 : 28;
    lv_obj_t *o = box(196 - w, 2, w, 18);
    lv_obj_set_style_radius(o, 3, 0);
    if (!low) {
        lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(o, s_fg, 0);
        lv_obj_set_style_border_width(o, 1, 0);
    }
    box(196, 8, 2, 6);
    char b[8];
    snprintf(b, sizeof(b), "%d", pct);
    lv_obj_t *l = text(b, &lv_font_montserrat_14, 0);
    lv_obj_set_width(l, w);
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 196 - w, 4);
    if (low) lv_obj_set_style_text_color(l, s_bg, 0);
}

// Рисунок 1 бит на точку цветом текста
static void bitmap(const uint8_t *bits, int w, int h, int x, int y)
{
    for (int r = 0; r < h; r++)
        for (int c = 0, from = -1; c <= w; c++) {
            bool on = c < w && (bits[r * w / 8 + c / 8] >> (7 - c % 8) & 1);
            if (on && from < 0) from = c;
            if (!on && from >= 0) { box(x + from, y + r, c - from, 1); from = -1; }
        }
}

static void eta_view(const view_model_t *m)
{
    static const lv_font_t *const F[] = { &lv_font_montserrat_36, &lv_font_montserrat_32, &lv_font_montserrat_28, &lv_font_montserrat_24, &lv_font_montserrat_20, &lv_font_montserrat_14 };
    static const char *const HEAD[] = { "NEXT PORT", "PILOT STATION", "IN PORT" };
    bool stay = m->pil == 2;
    text(HEAD[stay ? 2 : m->pil == 1], &lv_font_montserrat_14, 4);
    if (m->bat) battery(m->bat);
    if (!m->port[0]) { text("No ETA yet", &lv_font_montserrat_28, 84); return; }
    int f = 0;
    for (lv_point_t w; f < 5; f++) {
        lv_text_get_size(&w, m->port, F[f], 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (w.x <= 194) break;
    }
    text(m->port, F[f], 42 - lv_font_get_line_height(F[f]) / 2);
    box(2, 66, 196, 2);
    text(m->note, &lv_font_montserrat_14, 182);
    int y, mo, d, h, mi;
    if (sscanf(m->eta, "%d-%d-%dT%d:%d", &y, &mo, &d, &h, &mi) != 5) {      // время неизвестно
        if (stay) {
            bitmap(SHIP_BIG, 112, 56, 44, 78);
            text("ETD  TBA", &lv_font_montserrat_28, 143);
        } else {
            text("ETA", &lv_font_montserrat_20, 78);
            text("TBA", &font_eta50, 114);
        }
        return;
    }
    if (stay) bitmap(SHIP_SMALL, 32, 16, 4, 3);
    static const uint8_t K[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };      // день недели: формула Сакамото
    int yy = mo < 3 ? y - 1 : y;
    char b[40];
    snprintf(b, sizeof(b), "%s  %s", stay ? "ETD" : "ETA", WD3[(yy + yy / 4 - yy / 100 + yy / 400 + K[(mo + 11) % 12] + d) % 7]);
    text(b, &lv_font_montserrat_14, 71);
    snprintf(b, sizeof(b), "%d %s", d, MO3[(mo + 11) % 12]);
    text(b, &font_eta50, 90);
    snprintf(b, sizeof(b), "%s%02d:%02d", stay ? "~" : "", h, mi);          // отход известен только примерно
    text(b, &font_eta50, 139);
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
    case VIEW_ETA:
        eta_view(m);
        break;
    case VIEW_EMPTY:
        text(LV_SYMBOL_BATTERY_EMPTY, &lv_font_montserrat_36, 50);
        text("Battery empty", &lv_font_montserrat_24, 100);
        text("Connect the charger", &lv_font_montserrat_14, 134);
        break;
    }
}
