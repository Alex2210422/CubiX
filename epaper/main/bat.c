#include "bat.h"
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "nvs.h"

#define VALID_FROM 1735689600       // раньше 2025 года — часы не стоят
#define MIN_MV     2500             // меньше — аккумулятора нет
#define RISE_MV    50               // поднялось настолько — заряжали
#define NEAR_MV    5                // почти на максимуме — ещё заряжается (или только что сняли с зарядки)
#define FULL_MV    4170             // столько бывает только на зарядке и сразу после неё
#define SETTLE_S   (6 * 3600)       // после зарядки напряжение быстро оседает: в расчёт расхода не берём
#define RATE_S     (12 * 3600)      // меньше этого считать рано
#define RATE_PM    15

typedef struct {
    uint16_t ref, low;              // наибольшее напряжение после зарядки; наименьшее с тех пор
    uint16_t pct;                   // показанный процент
    uint16_t p1;                    // заряд (в десятых процента) в момент t1
    int64_t t0, t1;                 // конец зарядки; начало расчёта расхода. 0 — неизвестно
} rec_t;

static rec_t s, s_saved;
static int s_mv, s_pm;
static int64_t s_now;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

// Литиевый аккумулятор почти без нагрузки. Десятые доли процента
static int permille(int mv)
{
    static const uint16_t V[][2] = { { 3350, 0 }, { 3610, 50 }, { 3690, 100 }, { 3730, 200 }, { 3770, 300 }, { 3800, 400 },
        { 3840, 500 }, { 3870, 600 }, { 3950, 700 }, { 4020, 800 }, { 4110, 900 }, { 4180, 1000 } };
    if (mv <= V[0][0]) return 0;
    for (int i = 1; i < (int)(sizeof(V) / sizeof(V[0])); i++)
        if (mv < V[i][0]) return V[i - 1][1] + (mv - V[i - 1][0]) * (V[i][1] - V[i - 1][1]) / (V[i][0] - V[i - 1][0]);
    return 1000;
}

void bat_init(void)
{
    nvs_handle_t h;
    if (nvs_open("bat", NVS_READONLY, &h) != ESP_OK) return;
    size_t n = sizeof(s);
    if (nvs_get_blob(h, "rec", &s, &n) != ESP_OK || n != sizeof(s)) memset(&s, 0, sizeof(s));
    nvs_close(h);
    s_saved = s;
}

void bat_save(void)
{
    portENTER_CRITICAL(&s_mux);
    rec_t r = s;
    portEXIT_CRITICAL(&s_mux);
    nvs_handle_t h;
    if (memcmp(&r, &s_saved, sizeof(r)) == 0 || nvs_open("bat", NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_set_blob(h, "rec", &r, sizeof(r)) == ESP_OK && nvs_commit(h) == ESP_OK) s_saved = r;
    nvs_close(h);
}

void bat_add(int mv, int64_t now, bool idle)
{
    portENTER_CRITICAL(&s_mux);
    if (mv < MIN_MV) { s_mv = 0; portEXIT_CRITICAL(&s_mux); return; }
    if (now < VALID_FROM) now = 0;
    int pm = permille(mv), pct = (pm + 5) / 10;
    if (pct < 1) pct = 1;
    bool risen = !s.ref || mv > s.low + RISE_MV;
    bool charge = risen || mv >= FULL_MV || mv + NEAR_MV >= s.ref;
    if (charge || (now && (!s.t0 || now < s.t0))) {
        if (risen || mv > s.ref) s.ref = mv;       // только вверх: иначе порог сползал бы вместе с разрядом
        if (risen) s.low = mv;
        s.t0 = now;
        s.t1 = 0;
    } else if (idle && now && !s.t1 && now - s.t0 >= SETTLE_S) {
        s.t1 = now;
        s.p1 = pm;
    }
    if (idle && mv < s.low) s.low = mv;
    // Процент не должен прыгать туда-сюда: каждая смена — перерисовка экрана. Под нагрузкой напряжение ниже настоящего
    int d = pct - s.pct;
    if (!s.pct || d >= (charge ? 1 : 5) || (idle ? d < 0 : d <= -5)) s.pct = pct;
    s_mv = mv;
    s_pm = idle ? pm : s.pct * 10;
    s_now = now;
    portEXIT_CRITICAL(&s_mux);
}

void bat_get(bat_info_t *o)
{
    portENTER_CRITICAL(&s_mux);
    rec_t r = s;
    int mv = s_mv, pm = s_pm;
    int64_t now = s_now;
    portEXIT_CRITICAL(&s_mux);
    memset(o, 0, sizeof(*o));
    o->up_s = -1;
    if (!mv) return;
    o->mv = mv;
    o->pct = r.pct;
    if (now && r.t0) o->up_s = (long)(now - r.t0);
    int used = r.p1 - pm;
    if (!now || !r.t1 || now - r.t1 < RATE_S || used < RATE_PM) return;
    o->rate = (int)((int64_t)used * 86400 / (now - r.t1));
    if (o->rate < 1) o->rate = 1;
    o->left = pm * 10 / o->rate;
}
