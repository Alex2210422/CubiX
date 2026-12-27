#include "ui.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "app_state.h"
#include "audio.h"
#include "board.h"
#include "cfg.h"
#include "clock.h"
#include "screen.h"
#include "shtc3.h"
#include "sync.h"
#include "wifi_mgr.h"

static const char *TAG = "ui";
#define CHECK_MS        2500          // столько видна галочка
#define PAGE_MS         60000         // календарь и QR сами возвращаются к часам
#define FULL_AFTER      12            // столько смен экрана без мигания, потом полное обновление (стереть следы)
#define ENV_MS          60000
#define LED_PRESS       1                     // сигналы огоньку: нажали кнопку, пришёл файл
#define LED_FILE        2

typedef enum { PAGE_CLOCK, PAGE_CALENDAR, PAGE_QR, PAGE_SETUP } page_t;

static volatile page_t s_page = PAGE_CLOCK;
static volatile uint32_t s_page_ms;
static volatile uint32_t s_files;                 // сколько всего пришло файлов
static TaskHandle_t s_led;
static view_model_t s_shown;
static bool s_have_shown;

static void set_page(page_t p)
{
    s_page_ms = app_millis();
    s_page = p;
}

void ui_button(btn_id_t id, btn_press_t press)
{
    if (press == PRESS_DOWN) {                    // мигнуть сразу: видно, что кнопка нажалась
        cfg_t c;
        cfg_get(&c);
        if (c.led && s_led) xTaskNotify(s_led, LED_PRESS, eSetBits);
        return;
    }
    ESP_LOGI(TAG, "Button %s %s", id == BTN_BOOT ? "BOOT" : "PWR", press == PRESS_LONG ? "long" : "short");
    if (press == PRESS_LONG) {
        if (id != BTN_BOOT) return;
        wifi_mgr_start_setup_ap();
        set_page(PAGE_SETUP);
        return;
    }
    page_t want = id == BTN_BOOT ? PAGE_CALENDAR : PAGE_QR;
    set_page(s_page == PAGE_CLOCK || (id == BTN_PWR && s_page == PAGE_CALENDAR) ? want : PAGE_CLOCK);
}

void ui_file_received(void) { s_files++; }

static void led_blink(int off_ms)
{
    gpio_set_level(PIN_LED, 0);
    vTaskDelay(pdMS_TO_TICKS(120));
    gpio_set_level(PIN_LED, 1);
    vTaskDelay(pdMS_TO_TICKS(off_ms));
}

// Зелёный огонёк: нажали кнопку — мигнул один раз; файл получен — пять быстрых миганий; нет Wi-Fi — мигает раз в секунду, пока сеть не вернётся
static void led_task(void *arg)
{
    int wait = 200;
    while (1) {
        uint32_t what = 0;
        xTaskNotifyWait(0, UINT32_MAX, &what, pdMS_TO_TICKS(wait));
        wait = 200;
        if (what & LED_PRESS) led_blink(60);
        if (what & LED_FILE) for (int i = 0; i < 5; i++) led_blink(180);
        if (what) continue;
        app_state_t st;
        app_state_get(&st);
        cfg_t c;
        cfg_get(&c);
        if (c.led && st.mode != NET_CONNECTED) { led_blink(0); wait = 880; }
    }
}

static bool quiet_now(const cfg_t *c)
{
    struct tm tm;
    if (!c->quiet || c->qf == c->qt || !clock_local(&tm)) return false;
    int m = tm.tm_hour * 60 + tm.tm_min;
    return c->qf < c->qt ? m >= c->qf && m < c->qt : m >= c->qf || m < c->qt;
}

bool ui_test_sound(const char *name)
{
    if (!audio_name_ok(name)) return false;
    cfg_t c;
    cfg_get(&c);
    audio_play(name, c.vol);
    return true;
}

static void compose(view_model_t *m, bool check)
{
    app_state_t st;
    app_state_get(&st);
    cfg_t c;
    cfg_get(&c);
    memset(m, 0, sizeof(*m));                     // весь целиком: модели сравниваются memcmp
    m->inv = c.inv;
    m->rot = c.rot;
    struct tm tm;
    bool time_ok = clock_local(&tm);

    if (s_page == PAGE_SETUP && (!st.ap_on || (st.mode == NET_CONNECTED && !st.ap_forced))) set_page(PAGE_CLOCK);
    if ((s_page == PAGE_CALENDAR || s_page == PAGE_QR) && app_millis() - s_page_ms > PAGE_MS) set_page(PAGE_CLOCK);
    page_t p = s_page;

    if (st.ota_running) { m->view = VIEW_UPDATING; return; }
    if (check) { m->view = VIEW_CHECK; return; }
    // Сеть ещё не выбрана — сразу настройка. Сеть просто пропала — часы остаются, настройка по кнопке
    if (p == PAGE_SETUP || (st.ap_on && st.mode != NET_CONNECTED && (!st.ssid[0] || p == PAGE_QR || !time_ok))) {
        m->view = VIEW_SETUP;
        strlcpy(m->ssid, st.ap_ssid, sizeof(m->ssid));
        strlcpy(m->pass, st.ap_pass, sizeof(m->pass));
        return;
    }
    if (p == PAGE_QR || !time_ok) {
        if (st.mode == NET_CONNECTED) {
            m->view = VIEW_READY;                 // время неизвестно: его поставит телефон, когда откроет страницу
            strlcpy(m->ip, st.ip, sizeof(m->ip));
            if (time_ok) snprintf(m->note, sizeof(m->note), "v%s", esp_app_get_description()->version);
            else strlcpy(m->note, "Open to set the time", sizeof(m->note));
        } else {
            m->view = VIEW_START;
            strlcpy(m->ssid, st.ssid, sizeof(m->ssid));
            snprintf(m->note, sizeof(m->note), "v%s", esp_app_get_description()->version);
        }
        return;
    }
    m->year = tm.tm_year + 1900;
    m->mon = tm.tm_mon;
    m->mday = tm.tm_mday;
    m->wday = tm.tm_wday;
    if (p == PAGE_CALENDAR) { m->view = VIEW_CALENDAR; return; }
    m->view = VIEW_CLOCK;
    m->hour = tm.tm_hour;
    m->min = tm.tm_min;
    float t, h;
    m->face = c.face;
    if (c.tmp && shtc3_get(&t, &h)) {
        m->env = true;
        m->temp = (int)lroundf(t);
    }
}

void ui_start(void)
{
    xTaskCreate(led_task, "led", 3072, NULL, 4, &s_led);
    shtc3_init();
    screen_init();
}

void ui_poll(void)
{
    static uint32_t seen, check_ms, env_ms;
    static bool check;
    static int partial;
    uint32_t now = app_millis();

    uint32_t files = s_files;
    if (files != seen) {
        seen = files;
        cfg_t c;
        cfg_get(&c);
        if (!check && !quiet_now(&c)) {           // пачка файлов — один сигнал
            if (c.led && s_led) xTaskNotify(s_led, LED_FILE, eSetBits);
            if (c.snd) audio_play(c.nsf, c.vol);
        }
        check = true;
        check_ms = now;
    }
    if (check && now - check_ms > CHECK_MS) check = false;

    struct tm tm;
    static int last_min = -1;
    // Замер — вместе со сменой минуты: экран обновляется один раз в минуту, а не дважды
    if ((clock_local(&tm) && tm.tm_min != last_min) || now - env_ms > ENV_MS + 5000) {
        last_min = tm.tm_min;
        env_ms = now;
        shtc3_poll();
    }

    static view_model_t m;
    compose(&m, check);
    if (s_have_shown) {
        // температура на часах меняется только вместе с минутой
        if (m.view == VIEW_CLOCK && s_shown.view == VIEW_CLOCK && m.min == s_shown.min && m.hour == s_shown.hour &&
            m.mday == s_shown.mday && m.inv == s_shown.inv && m.rot == s_shown.rot && m.face == s_shown.face) return;
        if (memcmp(&m, &s_shown, sizeof(m)) == 0) return;
    }
    bool same_view = s_have_shown && m.view == s_shown.view && m.inv == s_shown.inv;
    bool hour = m.view == VIEW_CLOCK && s_shown.view == VIEW_CLOCK && m.hour != s_shown.hour;      // раз в час
    if (!same_view) partial++;
    // галочка всегда быстрая; следы после неё уберёт следующее полное обновление
    bool full = !s_have_shown || hour || m.inv != s_shown.inv || m.rot != s_shown.rot || (same_view && (m.face != s_shown.face || m.env != s_shown.env)) || (partial >= FULL_AFTER && m.view == VIEW_CLOCK);
    if (full) partial = 0;
    s_shown = m;
    s_have_shown = true;
    screen_show(&m, full);
}

void ui_battery_empty(void)
{
    cfg_t c;
    cfg_get(&c);
    view_model_t m;
    memset(&m, 0, sizeof(m));
    m.view = VIEW_EMPTY;
    m.inv = c.inv;
    m.rot = c.rot;
    screen_show(&m, true);
    gpio_set_level(PIN_VBAT_HOLD, 0);             // от аккумулятора — выключились
    vTaskDelay(pdMS_TO_TICKS(1000));
    gpio_set_level(PIN_VBAT_HOLD, 1);             // ещё работаем — значит, питает USB
    s_have_shown = false;
}
