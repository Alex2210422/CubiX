// Bluetooth LE (NimBLE): кубик объявляет себя, iPhone подключается из «Настройки → Bluetooth».
// После шифрования (сопряжения) находим на iPhone сервисы Apple:
//   ANCS — уведомления: Notification Source (что пришло) → запрос текста → Data Source (текст);
//   AMS  — музыка: подписка на название/исполнителя/состояние/громкость + команды (пауза, next…).
#include "esp_bt.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "ble.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "nvs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "app_state.h"

void ble_store_config_init(void);

static const char *TAG = "ble";

// ---------------------------------------------------------------- UUID сервисов Apple
static ble_uuid128_t U_ANCS, U_NS, U_CP, U_DS, U_AMS, U_RC, U_EU;

static void uuid_parse(ble_uuid128_t *u, const char *s)      // "7905F431-B5CE-…" → UUID NimBLE (байты наоборот)
{
    uint8_t be[16];
    int n = 0;
    for (const char *p = s; *p && n < 16; ) {
        if (*p == '-') { p++; continue; }
        char h[3] = { p[0], p[1], 0 };
        be[n++] = (uint8_t)strtol(h, NULL, 16);
        p += 2;
    }
    u->u.type = BLE_UUID_TYPE_128;
    for (int i = 0; i < 16; i++) u->value[i] = be[15 - i];
}

// ---------------------------------------------------------------- состояние
static SemaphoreHandle_t s_mx;
#define LOCK()   xSemaphoreTake(s_mx, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(s_mx)

static bool s_en = false;          // по умолчанию выключен (опыт: с ним не хватало памяти Wi-Fi)
static bool s_auto_off = false;    // выключил сам кубик (защита после сбоев), а не человек — показать перечёркнутым
static ble_cfg_t s_cfg = { .nmode = 1, .nsnd = true, .pstyle = 0, .pauto = true };
static uint8_t s_own_addr_type;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static bool s_enc;

static struct {
    uint16_t ancs_s, ancs_e, ams_s, ams_e;
    uint16_t ns, cp, ds, rc, eu;
    uint16_t ns_c, ds_c, eu_c;          // описатели подписки (CCCD) — ищем, а не угадываем
    uint8_t eu_bad;                     // подписка на музыку не удалась
    uint16_t bat_s, bat_e, bat, bat_c;  // сервис заряда iPhone (0x180F), уровень (0x2A19) и его CCCD
} H;

static volatile int s_pbat = -1;        // заряд iPhone, %
static volatile uint32_t s_call_uid;    // входящий звонок (0 — нет)

static ble_music_t s_music;
static ble_ntf_t s_recent[BLE_NTF_KEEP];
static int s_recent_n;
static ble_ntf_t s_pending;
static bool s_has_pending;

#define APPS_MAX 16
typedef struct { char id[48]; uint8_t muted; } app_ent_t;
static app_ent_t s_apps[APPS_MAX];
static int s_apps_n;

// Очередь уведомлений, текст которых надо запросить
#define UIDQ 8
static uint32_t s_uidq[UIDQ];
static int s_uidq_n;
static bool s_req_busy;
static uint32_t s_req_uid, s_req_ms;
static uint8_t s_ds_buf[640];
static int s_ds_len;

// ---------------------------------------------------------------- настройки
static void cfg_save(void)
{
    nvs_handle_t h;
    if (nvs_open("ble", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "on", s_en);
    nvs_set_u8(h, "nmode", s_cfg.nmode);
    nvs_set_u8(h, "nsnd", s_cfg.nsnd);
    nvs_set_u8(h, "pstyle", s_cfg.pstyle);
    nvs_set_u8(h, "nsound", s_cfg.nsound);
    nvs_set_u8(h, "pauto", s_cfg.pauto);
    nvs_set_str(h, "nsf", s_cfg.nsf);
    nvs_set_blob(h, "apps", s_apps, sizeof(app_ent_t) * s_apps_n);
    nvs_commit(h);
    nvs_close(h);
}

static void cfg_load(void)
{
    nvs_handle_t h;
    if (nvs_open("ble", NVS_READONLY, &h) != ESP_OK) return;
    uint8_t v;
    if (nvs_get_u8(h, "on", &v) == ESP_OK) s_en = v;
    if (nvs_get_u8(h, "aoff", &v) == ESP_OK) s_auto_off = v != 0 && !s_en;
    if (nvs_get_u8(h, "nmode", &v) == ESP_OK && v < 2) s_cfg.nmode = v;
    if (nvs_get_u8(h, "nsnd", &v) == ESP_OK) s_cfg.nsnd = v;
    if (nvs_get_u8(h, "pstyle", &v) == ESP_OK && v < 3) s_cfg.pstyle = v;
    if (nvs_get_u8(h, "nsound", &v) == ESP_OK && v < 5) s_cfg.nsound = v;
    if (nvs_get_u8(h, "pauto", &v) == ESP_OK) s_cfg.pauto = v != 0;
    size_t sl = sizeof(s_cfg.nsf);
    if (nvs_get_str(h, "nsf", s_cfg.nsf, &sl) != ESP_OK || !audio_name_ok(s_cfg.nsf)) s_cfg.nsf[0] = 0;  // старые свои файлы → Bell
    size_t len = sizeof(s_apps);
    if (nvs_get_blob(h, "apps", s_apps, &len) == ESP_OK) {
        s_apps_n = len / sizeof(app_ent_t);
        for (int i = 0; i < s_apps_n; i++) s_apps[i].id[47] = 0;
    }
    nvs_close(h);
}

bool ble_enabled(void) { return s_en; }

bool ble_auto_off(void) { return s_auto_off && !s_en; }

static void auto_off_save(nvs_handle_t h, bool v)
{
    s_auto_off = v;
    nvs_set_u8(h, "aoff", v ? 1 : 0);
}

void ble_set_enabled(bool on)
{
    LOCK();
    s_en = on;
    cfg_save();
    nvs_handle_t h;                                  // человек решил сам — пометку «выключил кубик» снимаем
    if (nvs_open("ble", NVS_READWRITE, &h) == ESP_OK) { auto_off_save(h, false); nvs_commit(h); nvs_close(h); }
    UNLOCK();
}

void ble_cfg_get(ble_cfg_t *c) { LOCK(); *c = s_cfg; UNLOCK(); }

void ble_cfg_set(const ble_cfg_t *c)
{
    LOCK();
    if (c->nmode < 2) s_cfg.nmode = c->nmode;
    s_cfg.nsnd = c->nsnd;
    if (c->pstyle < 3) s_cfg.pstyle = c->pstyle;
    if (c->nsound < 5) s_cfg.nsound = c->nsound;     // выбор звука уведомления теперь сохраняется
    s_cfg.pauto = c->pauto;
    if (!c->nsf[0] || audio_name_ok(c->nsf)) snprintf(s_cfg.nsf, sizeof(s_cfg.nsf), "%s", c->nsf);
    cfg_save();
    UNLOCK();
}

int ble_apps_get(char ids[][48], bool *muted, int max)
{
    LOCK();
    int n = s_apps_n < max ? s_apps_n : max;
    for (int i = 0; i < n; i++) { strcpy(ids[i], s_apps[i].id); muted[i] = s_apps[i].muted; }
    UNLOCK();
    return n;
}

void ble_app_mute(const char *id, bool mute)
{
    LOCK();
    for (int i = 0; i < s_apps_n; i++)
        if (strcmp(s_apps[i].id, id) == 0) { s_apps[i].muted = mute; cfg_save(); break; }
    UNLOCK();
}

// приложение прислало уведомление: запомнить; true — если оно заглушено
static bool app_seen(const char *id)
{
    for (int i = 0; i < s_apps_n; i++)
        if (strcmp(s_apps[i].id, id) == 0) return s_apps[i].muted;
    if (s_apps_n == APPS_MAX) { memmove(&s_apps[0], &s_apps[1], sizeof(app_ent_t) * (APPS_MAX - 1)); s_apps_n--; }
    snprintf(s_apps[s_apps_n].id, sizeof(s_apps[0].id), "%s", id);
    s_apps[s_apps_n].muted = 0;
    s_apps_n++;
    cfg_save();
    return false;
}

const char *ble_name(void) { return "CubiX"; }

void ble_music_get(ble_music_t *out)
{
    if (!s_mx) { memset(out, 0, sizeof(*out)); out->volume = -1; return; }
    LOCK(); *out = s_music; UNLOCK();
}

bool ble_ntf_pop(ble_ntf_t *out)
{
    if (!s_mx) return false;
    LOCK();
    bool r = s_has_pending;
    if (r) { *out = s_pending; s_has_pending = false; }
    UNLOCK();
    return r;
}

int ble_ntf_recent(ble_ntf_t *out, int max)
{
    if (!s_mx) return 0;
    LOCK();
    int n = s_recent_n < max ? s_recent_n : max;
    for (int i = 0; i < n; i++) out[i] = s_recent[i];
    UNLOCK();
    return n;
}

void ble_ntf_clear(void)
{
    if (!s_mx) return;
    LOCK(); s_recent_n = 0; UNLOCK();
}

void ble_ntf_remove(int idx)
{
    if (!s_mx) return;
    LOCK();
    if (idx >= 0 && idx < s_recent_n) {
        memmove(&s_recent[idx], &s_recent[idx + 1], sizeof(ble_ntf_t) * (s_recent_n - idx - 1));
        s_recent_n--;
    }
    UNLOCK();
}

// ---------------------------------------------------------------- музыка (AMS)
bool ble_music_cmd(int cmd)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || !H.rc) return false;
    uint8_t v = (uint8_t)cmd;
    return ble_gattc_write_flat(s_conn, H.rc, &v, 1, NULL, NULL) == 0;
}

// ---------------------------------------------------------------- звонок и заряд iPhone
static int act_cb(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    if (err->status != 0) ESP_LOGW(TAG, "Call action failed: %d", err->status);
    return 0;
}

bool ble_call_action(uint32_t uid, bool accept)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || !H.cp || !uid) return false;
    // Perform Notification Action: команда 2, номер уведомления, действие 0 — «принять», 1 — «отклонить»
    uint8_t c[6] = { 2, (uint8_t)uid, (uint8_t)(uid >> 8), (uint8_t)(uid >> 16), (uint8_t)(uid >> 24), accept ? 0 : 1 };
    ESP_LOGI(TAG, "Call: %s", accept ? "answer" : "decline");
    return ble_gattc_write_flat(s_conn, H.cp, c, sizeof(c), act_cb, NULL) == 0;
}

bool ble_call_active(uint32_t uid)
{
    return uid && s_call_uid == uid && s_conn != BLE_HS_CONN_HANDLE_NONE;
}

int ble_phone_battery(void)
{
    return s_conn != BLE_HS_CONN_HANDLE_NONE ? s_pbat : -1;
}

// Громкость шагами: очередь шагов, следующий — после ответа iPhone
static portMUX_TYPE s_vol_mux = portMUX_INITIALIZER_UNLOCKED;
static int s_vol_left;           // сколько шагов ещё отправить (+ громче, − тише)
static bool s_vol_busy;

static void vol_send_next(void);
static int vol_cb(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    portENTER_CRITICAL(&s_vol_mux);
    s_vol_busy = false;
    if (err->status != 0) s_vol_left = 0;          // iPhone не принял — не настаиваем
    portEXIT_CRITICAL(&s_vol_mux);
    vol_send_next();
    return 0;
}

static void vol_send_next(void)
{
    int dir = 0;
    portENTER_CRITICAL(&s_vol_mux);
    if (!s_vol_busy && s_vol_left != 0) {
        dir = s_vol_left > 0 ? 1 : -1;
        s_vol_left -= dir;
        s_vol_busy = true;
    }
    portEXIT_CRITICAL(&s_vol_mux);
    if (!dir) return;
    uint8_t v = dir > 0 ? 5 : 6;
    if (s_conn == BLE_HS_CONN_HANDLE_NONE || !H.rc ||
        ble_gattc_write_flat(s_conn, H.rc, &v, 1, vol_cb, NULL) != 0) {
        portENTER_CRITICAL(&s_vol_mux);
        s_vol_busy = false; s_vol_left = 0;
        portEXIT_CRITICAL(&s_vol_mux);
    }
}

void ble_music_vol_steps(int n)
{
    if (n > 16) n = 16;
    if (n < -16) n = -16;
    portENTER_CRITICAL(&s_vol_mux);
    s_vol_left = n;                                 // новая цель заменяет старую
    portEXIT_CRITICAL(&s_vol_mux);
    vol_send_next();
}

static void copy_val(char *dst, int size, const uint8_t *v, int len)
{
    if (len > size - 1) len = size - 1;
    // iPhone обрезает длинные строки по байтам — не оставляем половинку русской буквы в конце
    int i = len;
    while (i > 0 && (v[i - 1] & 0xC0) == 0x80) i--;                 // хвост из байтов-продолжений
    if (i > 0 && v[i - 1] >= 0xC0) {                                // начало многобайтного символа
        int need = v[i - 1] >= 0xF0 ? 4 : v[i - 1] >= 0xE0 ? 3 : 2;
        if (len - (i - 1) < need) len = i - 1;                      // символ не целиком — отрезаем
    }
    memcpy(dst, v, len);
    dst[len] = 0;
}

static void ams_update(const uint8_t *d, int len)
{
    if (len < 3) return;
    int ent = d[0], attr = d[1];
    const uint8_t *v = d + 3;
    int vl = len - 3;
    char tmp[96];
    ESP_LOGI(TAG, "Music %d/%d: %.*s", ent, attr, vl > 40 ? 40 : vl, (const char *)v);
    LOCK();
    if (ent == 0) {                                     // плеер
        if (attr == 0) copy_val(s_music.player, sizeof(s_music.player), v, vl);
        else if (attr == 1) {                           // "состояние,скорость,прошло"
            copy_val(tmp, sizeof(tmp), v, vl);
            int st = 0; float rate = 0, el = 0;
            sscanf(tmp, "%d,%f,%f", &st, &rate, &el);
            s_music.state = st == 1 ? 1 : 0;
            s_music.rate = rate;
            s_music.elapsed = el;
            s_music.stamp_ms = app_millis();
        } else if (attr == 2) {
            copy_val(tmp, sizeof(tmp), v, vl);
            s_music.volume = strtof(tmp, NULL);
            s_music.volume_ms = app_millis();
        }
    } else if (ent == 2) {                              // трек
        if (attr == 0) copy_val(s_music.artist, sizeof(s_music.artist), v, vl);
        else if (attr == 2) copy_val(s_music.title, sizeof(s_music.title), v, vl);
        else if (attr == 3) { copy_val(tmp, sizeof(tmp), v, vl); s_music.duration = strtof(tmp, NULL); }
    }
    UNLOCK();
}

// ---------------------------------------------------------------- уведомления (ANCS)
static void ancs_request_next(void);

static int cp_write_cb(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    if (err->status != 0) {
        ESP_LOGW(TAG, "ANCS request failed: %d", err->status);
        s_req_busy = false;
        ancs_request_next();
    }
    return 0;
}

static void ancs_request_next(void)
{
    if (s_req_busy || s_uidq_n == 0 || s_conn == BLE_HS_CONN_HANDLE_NONE || !H.cp) return;
    uint32_t uid = s_uidq[0];
    memmove(&s_uidq[0], &s_uidq[1], sizeof(uint32_t) * (UIDQ - 1));
    s_uidq_n--;
    // Get Notification Attributes: AppIdentifier, Title (до 60 байт), Message (до 150 байт)
    uint8_t c[] = { 0, (uint8_t)uid, (uint8_t)(uid >> 8), (uint8_t)(uid >> 16), (uint8_t)(uid >> 24),
                    0, 1, 60, 0, 3, 150, 0 };
    s_req_busy = true;
    s_req_uid = uid;
    s_req_ms = app_millis();
    s_ds_len = 0;
    if (ble_gattc_write_flat(s_conn, H.cp, c, sizeof(c), cp_write_cb, NULL) != 0) {
        s_req_busy = false;
    }
}

static void ancs_source(const uint8_t *d, int len)
{
    if (len < 8) return;
    int event = d[0], flags = d[1], cat = d[2];
    uint32_t uid = d[4] | d[5] << 8 | d[6] << 16 | (uint32_t)d[7] << 24;
    if (event == 2 && uid == s_call_uid) {             // звонок закончился (ответили, сбросили, пропущен)
        s_call_uid = 0;
        ESP_LOGI(TAG, "Call ended");
        return;
    }
    if (event != 0 || (flags & 0x04)) return;          // только новые (не те, что висели до подключения)
    // категория 1 — входящий звонок; флаги 0x08/0x10 — iPhone разрешает «принять» и «отклонить»
    if (cat == 1 && (flags & 0x18) == 0x18) s_call_uid = uid;
    if (s_uidq_n == UIDQ) { memmove(&s_uidq[0], &s_uidq[1], sizeof(uint32_t) * (UIDQ - 1)); s_uidq_n--; }
    s_uidq[s_uidq_n++] = uid;
    if (s_req_busy && app_millis() - s_req_ms > 3000) s_req_busy = false;   // ответ потерялся
    ancs_request_next();
}

static void ancs_data(const uint8_t *d, int len)
{
    if (!s_req_busy) return;
    if (s_ds_len + len > (int)sizeof(s_ds_buf)) { s_ds_len = 0; s_req_busy = false; ancs_request_next(); return; }
    memcpy(s_ds_buf + s_ds_len, d, len);
    s_ds_len += len;
    // [0][UID 4][ID len(2) данные] × 3 — ждём, пока придут все три атрибута (могут идти кусками)
    if (s_ds_len < 5) return;
    int p = 5;
    char vals[3][160] = { { 0 } };              // если iPhone не прислал какое-то поле — пустая строка
    for (int i = 0; i < 3; i++) {
        if (p + 3 > s_ds_len) return;
        int al = s_ds_buf[p + 1] | s_ds_buf[p + 2] << 8;
        if (p + 3 + al > s_ds_len) return;
        int idx = s_ds_buf[p] == 0 ? 0 : s_ds_buf[p] == 1 ? 1 : 2;
        int n = al < 159 ? al : 159;
        memcpy(vals[idx], s_ds_buf + p + 3, n);
        vals[idx][n] = 0;
        p += 3 + al;
    }
    s_req_busy = false;
    s_ds_len = 0;
    LOCK();
    bool muted = app_seen(vals[0]);
    if (!muted) {
        ble_ntf_t n = { 0 };
        snprintf(n.app, sizeof(n.app), "%s", vals[0]);
        snprintf(n.title, sizeof(n.title), "%s", vals[1]);
        snprintf(n.msg, sizeof(n.msg), "%s", vals[2]);
        n.ms = app_millis();
        n.uid = s_req_uid;
        n.call = s_call_uid != 0 && s_req_uid == s_call_uid;
        memmove(&s_recent[1], &s_recent[0], sizeof(ble_ntf_t) * (BLE_NTF_KEEP - 1));
        s_recent[0] = n;
        if (s_recent_n < BLE_NTF_KEEP) s_recent_n++;
        s_pending = n;
        s_has_pending = true;
    }
    UNLOCK();
    ESP_LOGI(TAG, "Notification from %s%s", vals[0], muted ? " (muted)" : "");
    ancs_request_next();
}

// ---------------------------------------------------------------- поиск сервисов и подписка (по шагам)
static int s_step;
static void step(void);

static int svc_cb(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_svc *svc, void *arg)
{
    if (err->status == 0 && svc) {
        if (s_step == 0) { H.ancs_s = svc->start_handle; H.ancs_e = svc->end_handle; }
        else if (s_step == 1) { H.ams_s = svc->start_handle; H.ams_e = svc->end_handle; }
        else { H.bat_s = svc->start_handle; H.bat_e = svc->end_handle; }
        return 0;
    }
    s_step++;
    step();
    return 0;
}

static int chr_cb(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_chr *c, void *arg)
{
    if (err->status == 0 && c) {
        const ble_uuid_t *u = &c->uuid.u;
        if (!ble_uuid_cmp(u, &U_NS.u)) H.ns = c->val_handle;
        else if (!ble_uuid_cmp(u, &U_CP.u)) H.cp = c->val_handle;
        else if (!ble_uuid_cmp(u, &U_DS.u)) H.ds = c->val_handle;
        else if (!ble_uuid_cmp(u, &U_RC.u)) H.rc = c->val_handle;
        else if (!ble_uuid_cmp(u, &U_EU.u)) H.eu = c->val_handle;
        else if (u->type == BLE_UUID_TYPE_16 && ble_uuid_u16(u) == 0x2A19) H.bat = c->val_handle;
        return 0;
    }
    s_step++;
    step();
    return 0;
}

// Поиск описателей: идём по всем атрибутам сервиса; CCCD (0x2902) относится к последнему значению перед ним
static uint16_t *s_dsc_cur;
static int dsc_cb(uint16_t conn, const struct ble_gatt_error *err, uint16_t chr_val_handle,
                  const struct ble_gatt_dsc *d, void *arg)
{
    if (err->status == 0 && d) {
        uint16_t h = d->handle;
        uint16_t u16 = d->uuid.u.type == BLE_UUID_TYPE_16 ? ble_uuid_u16(&d->uuid.u) : 0;
        if (h == H.ns) s_dsc_cur = &H.ns_c;
        else if (h == H.ds) s_dsc_cur = &H.ds_c;
        else if (h == H.eu) s_dsc_cur = &H.eu_c;
        else if (h == H.bat) s_dsc_cur = &H.bat_c;
        else if (u16 == 0x2803) s_dsc_cur = NULL;               // началась следующая характеристика
        else if (u16 == 0x2902 && s_dsc_cur) { *s_dsc_cur = h; s_dsc_cur = NULL; }
        return 0;
    }
    s_step++;
    step();
    return 0;
}

static int wr_cb(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    if (err->status != 0) {
        ESP_LOGW(TAG, "Step %d write failed: %d", s_step, err->status);
        if (s_step >= 8 && s_step <= 10) H.eu_bad = 1;
    }
    s_step++;
    step();
    return 0;
}

static int bat_read_cb(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg)
{
    if (err->status == 0 && attr && attr->om && OS_MBUF_PKTLEN(attr->om) >= 1) {
        uint8_t v = 0;
        os_mbuf_copydata(attr->om, 0, 1, &v);
        if (v <= 100) s_pbat = v;
        ESP_LOGI(TAG, "iPhone battery %d%%", s_pbat);
    }
    s_step++;
    step();
    return 0;
}

static void step(void)
{
    static const uint8_t on[2] = { 1, 0 };
    static const ble_uuid16_t u_bat = BLE_UUID16_INIT(0x180F);
    static const uint8_t eu_player[] = { 0, 0, 1, 2 };      // имя плеера, состояние, громкость
    static const uint8_t eu_track[] = { 2, 0, 2, 3 };       // исполнитель, название, длительность
    while (true) {
        int rc = -1;
        switch (s_step) {
        case 0: rc = ble_gattc_disc_svc_by_uuid(s_conn, &U_ANCS.u, svc_cb, NULL); break;
        case 1: rc = ble_gattc_disc_svc_by_uuid(s_conn, &U_AMS.u, svc_cb, NULL); break;
        case 2: if (H.ancs_s) rc = ble_gattc_disc_all_chrs(s_conn, H.ancs_s, H.ancs_e, chr_cb, NULL); break;
        case 3: if (H.ams_s) rc = ble_gattc_disc_all_chrs(s_conn, H.ams_s, H.ams_e, chr_cb, NULL); break;
        case 4: s_dsc_cur = NULL; if (H.ancs_s) rc = ble_gattc_disc_all_dscs(s_conn, H.ancs_s, H.ancs_e, dsc_cb, NULL); break;
        case 5: s_dsc_cur = NULL; if (H.ams_s) rc = ble_gattc_disc_all_dscs(s_conn, H.ams_s, H.ams_e, dsc_cb, NULL); break;
        case 6:
            // не нашли описатель — пробуем «сразу за значением», как обычно у Apple
            if (H.ds && !H.ds_c) H.ds_c = H.ds + 1;
            if (H.ns && !H.ns_c) H.ns_c = H.ns + 1;
            if (H.eu && !H.eu_c) H.eu_c = H.eu + 1;
            ESP_LOGI(TAG, "Handles: NS %u/%u DS %u/%u EU %u/%u RC %u", H.ns, H.ns_c, H.ds, H.ds_c, H.eu, H.eu_c, H.rc);
            if (H.ds) rc = ble_gattc_write_flat(s_conn, H.ds_c, on, 2, wr_cb, NULL);
            break;
        case 7: if (H.ns) rc = ble_gattc_write_flat(s_conn, H.ns_c, on, 2, wr_cb, NULL); break;
        case 8: if (H.eu) rc = ble_gattc_write_flat(s_conn, H.eu_c, on, 2, wr_cb, NULL); break;
        case 9: if (H.eu) rc = ble_gattc_write_flat(s_conn, H.eu, eu_player, sizeof(eu_player), wr_cb, NULL); break;
        case 10: if (H.eu) rc = ble_gattc_write_flat(s_conn, H.eu, eu_track, sizeof(eu_track), wr_cb, NULL); break;
        // заряд iPhone: найти сервис, уровень, подписку; прочитать сразу и подписаться на изменения
        case 11: rc = ble_gattc_disc_svc_by_uuid(s_conn, &u_bat.u, svc_cb, NULL); break;
        case 12: if (H.bat_s) rc = ble_gattc_disc_all_chrs(s_conn, H.bat_s, H.bat_e, chr_cb, NULL); break;
        case 13: s_dsc_cur = NULL; if (H.bat) rc = ble_gattc_disc_all_dscs(s_conn, H.bat_s, H.bat_e, dsc_cb, NULL); break;
        case 14: if (H.bat) rc = ble_gattc_read(s_conn, H.bat, bat_read_cb, NULL); break;
        case 15:
            if (H.bat && !H.bat_c) H.bat_c = H.bat + 1;
            if (H.bat) rc = ble_gattc_write_flat(s_conn, H.bat_c, on, 2, wr_cb, NULL);
            break;
        default:
            ESP_LOGI(TAG, "iPhone ready: notifications %s, music %s, battery %s", H.ns ? "yes" : "no",
                     H.eu && !H.eu_bad ? "yes" : "no", H.bat ? "yes" : "no");
            LOCK(); s_music.ams = H.eu != 0 && !H.eu_bad; UNLOCK();
            return;
        }
        if (rc == 0) return;            // ждём ответа — следующий шаг из обратного вызова
        s_step++;                        // шаг не нужен или не удался — дальше
    }
}

// ---------------------------------------------------------------- GAP: объявление и подключение
static int gap_event(struct ble_gap_event *ev, void *arg);

// Объявление не запустилось (бывает сразу после обрыва: «нет памяти» у контроллера) — пробуем снова
// через 3 с, пока не получится, иначе iPhone не найдёт кубик до перезапуска
static esp_timer_handle_t s_adv_retry;
static int s_adv_fails;
static void advertise(void);
static void adv_retry_cb(void *arg)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) advertise();
}

static void advertise(void)
{
    // флаги + «ищу сервис уведомлений Apple» (так iPhone показывает кубик в «Настройки → Bluetooth»)
    // + внешний вид «часы»; имя — в ответе на сканирование
    uint8_t adv[31], rsp[31];
    int n = 0;
    adv[n++] = 2; adv[n++] = 0x01; adv[n++] = 0x06;
    adv[n++] = 17; adv[n++] = 0x15; memcpy(adv + n, U_ANCS.value, 16); n += 16;
    adv[n++] = 3; adv[n++] = 0x19; adv[n++] = 0xC0; adv[n++] = 0x00;
    const char *name = ble_name();
    int nl = strlen(name), r = 0;
    rsp[r++] = nl + 1; rsp[r++] = 0x09; memcpy(rsp + r, name, nl); r += nl;
    ble_gap_adv_set_data(adv, n);
    ble_gap_adv_rsp_set_data(rsp, r);
    struct ble_gap_adv_params p = { 0 };
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    p.itvl_min = 160;          // 100 мс
    p.itvl_max = 320;          // 200 мс
    int rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc && rc != BLE_HS_EALREADY) {
        if (s_adv_fails++ == 0) ESP_LOGW(TAG, "Advertising failed: %d, will retry every 3 s", rc);
        if (!s_adv_retry) {
            const esp_timer_create_args_t ta = { .callback = adv_retry_cb, .name = "ble_adv" };
            if (esp_timer_create(&ta, &s_adv_retry) != ESP_OK) s_adv_retry = NULL;
        }
        if (s_adv_retry) { esp_timer_stop(s_adv_retry); esp_timer_start_once(s_adv_retry, 3 * 1000000ULL); }
    } else if (s_adv_fails) {
        ESP_LOGW(TAG, "Advertising works again after %d tries", s_adv_fails + 1);
        s_adv_fails = 0;
    }
}

static void conn_reset(void)
{
    s_vol_busy = false; s_vol_left = 0;
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    s_enc = false;
    memset(&H, 0, sizeof(H));
    s_uidq_n = 0;
    s_req_busy = false;
    s_pbat = -1;
    s_call_uid = 0;
    LOCK();
    memset(&s_music, 0, sizeof(s_music));
    s_music.volume = -1;
    UNLOCK();
}

static int mtu_cb(uint16_t conn, const struct ble_gatt_error *err, uint16_t mtu, void *arg) { return 0; }

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    struct ble_gap_conn_desc desc;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn = ev->connect.conn_handle;
            ESP_LOGI(TAG, "Connected");
            ble_gattc_exchange_mtu(s_conn, mtu_cb, NULL);
            // Уже знакомый iPhone сам включает шифрование сразу после подключения (событие может прийти
            // даже раньше этого) — тогда повторно не просим, иначе через 30 с будет ошибка по таймауту
            if (!s_enc && !(ble_gap_conn_find(s_conn, &desc) == 0 && desc.sec_state.encrypted))
                ble_gap_security_initiate(s_conn);     // новый iPhone попросит подтвердить сопряжение (один раз)
        } else {
            advertise();
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "Disconnected (%d)", ev->disconnect.reason);
        conn_reset();
        LOCK(); s_music.connected = false; UNLOCK();
        advertise();
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        if (ev->enc_change.status == 0) {
            s_conn = ev->enc_change.conn_handle;       // может прийти раньше события «подключён»
            s_enc = true;
            LOCK(); s_music.connected = true; UNLOCK();
            ESP_LOGI(TAG, "Encrypted, looking for Apple services");
            memset(&H, 0, sizeof(H));
            s_step = 0;
            step();
        } else {
            ESP_LOGW(TAG, "Encryption failed: %d", ev->enc_change.status);
        }
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING:                  // iPhone забыл кубик и сопрягается заново
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &desc) == 0) ble_store_util_delete_peer(&desc.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    case BLE_GAP_EVENT_NOTIFY_RX: {
        uint8_t buf[256];
        uint16_t len = 0;
        ble_hs_mbuf_to_flat(ev->notify_rx.om, buf, sizeof(buf), &len);
        if (len == 0) break;
        uint16_t h = ev->notify_rx.attr_handle;
        if (h == H.ns) ancs_source(buf, len);
        else if (h == H.ds) ancs_data(buf, len);
        else if (h == H.eu) ams_update(buf, len);
        else if (h == H.bat && buf[0] <= 100) s_pbat = buf[0];
        break;
    }
    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (s_conn == BLE_HS_CONN_HANDLE_NONE) advertise();
        break;
    default:
        break;
    }
    return 0;
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    advertise();
    ESP_LOGI(TAG, "Bluetooth ready, name %s", ble_name());
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "Bluetooth reset: %d", reason);
}

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_forget(void)
{
    if (!s_en) return;
    if (s_conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
    ble_store_clear();
    ESP_LOGI(TAG, "Bonds cleared");
}

void ble_init(void)
{
    s_mx = xSemaphoreCreateMutex();
    s_music.volume = -1;
    cfg_load();
    uuid_parse(&U_ANCS, "7905F431-B5CE-4E99-A40F-4B1E122D00D0");
    uuid_parse(&U_NS,   "9FBF120D-6301-42D9-8C58-25E699A21DBD");
    uuid_parse(&U_CP,   "69D1D8F3-45E1-49A8-9821-9BBDFDAAD9D9");
    uuid_parse(&U_DS,   "22EAC6E9-24D6-4BB5-BE44-B36ACE7C7BFB");
    uuid_parse(&U_AMS,  "89D3502B-0F36-433A-8EF4-C502AD55F8DC");
    uuid_parse(&U_RC,   "9B3C81D8-57B1-4A8A-B8DF-0E56F7CA51C2");
    uuid_parse(&U_EU,   "2F7CABCE-808D-411F-9A0C-BB92BA96C102");
}

// Защита: если кубик дважды подряд перезапустился в первую минуту после включения Bluetooth,
// Bluetooth выключается сам, чтобы кубик снова работал (включить обратно можно на странице).
static void ble_boot_ok(void *arg)
{
    nvs_handle_t h;
    if (nvs_open("ble", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "boots", 0);
    nvs_commit(h);
    nvs_close(h);
}

// Перезапуск по делу (прошивка, настройки, кнопка Restart, ночной) — не сбой: счётчик защиты обнуляем
void ble_boot_guard_clear(void) { ble_boot_ok(NULL); }

// Вторая защита: если с Bluetooth Wi-Fi за минуту так и не подключился к сети — выключаем Bluetooth и перезапускаемся
static void ble_wifi_check(void *arg)
{
    wifi_config_t wc = {0};
    wifi_ap_record_t ap;
    if (esp_wifi_get_config(WIFI_IF_STA, &wc) != ESP_OK || !wc.sta.ssid[0]) return;   // сеть не настроена
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) return;                                // подключён — всё хорошо
    ESP_LOGW(TAG, "Wi-Fi not connected with Bluetooth on: turning Bluetooth off and restarting");
    nvs_handle_t h;
    if (nvs_open("ble", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "on", 0); auto_off_save(h, true); nvs_commit(h); nvs_close(h); }
    esp_restart();
}

static bool ble_boot_guard(void)
{
    nvs_handle_t h;
    if (nvs_open("ble", NVS_READWRITE, &h) != ESP_OK) return true;
    uint8_t boots = 0;
    nvs_get_u8(h, "boots", &boots);
    // Включили кнопкой / подали питание — это человек, а не сбой: счёт перезапусков начинаем заново
    esp_reset_reason_t why = esp_reset_reason();
    if (why == ESP_RST_POWERON || why == ESP_RST_EXT || why == ESP_RST_USB) boots = 0;
    bool ok = boots < 2;
    if (!ok) { s_en = false; nvs_set_u8(h, "on", 0); auto_off_save(h, true); boots = 0; }
    else boots++;
    nvs_set_u8(h, "boots", boots);
    nvs_commit(h);
    nvs_close(h);
    if (!ok) { ESP_LOGW(TAG, "Bluetooth turned off: cube restarted twice right after start"); return false; }
    const esp_timer_create_args_t ta = { .callback = ble_boot_ok, .name = "ble_ok" };
    esp_timer_handle_t t;
    if (esp_timer_create(&ta, &t) == ESP_OK) esp_timer_start_once(t, 90 * 1000000ULL);
    const esp_timer_create_args_t tw = { .callback = ble_wifi_check, .name = "ble_wifi" };
    if (esp_timer_create(&tw, &t) == ESP_OK) esp_timer_start_once(t, 60 * 1000000ULL);
    return true;
}

void ble_start(void)
{
    if (!s_en) {
        // Bluetooth выключен — отдаём его зарезервированную память остальным (до перезагрузки)
        esp_bt_mem_release(ESP_BT_MODE_BTDM);
        ESP_LOGI(TAG, "Bluetooth off in settings, memory released");
        return;
    }
    if (!ble_boot_guard()) return;

    ESP_LOGI(TAG, "Before Bluetooth: free internal %u B, largest %u B",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    if (nimble_port_init() != ESP_OK) { ESP_LOGE(TAG, "Bluetooth init failed"); s_en = false; s_auto_off = true; return; }
    ESP_LOGI(TAG, "Bluetooth OK, free internal %u B", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(ble_name());
    ble_svc_gap_device_appearance_set(0x00C0);
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
}
