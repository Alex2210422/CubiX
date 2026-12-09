#include "alarm.h"
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "nvs.h"
#include "audio.h"
#include "app_state.h"
#include "clock.h"

static const char *TAG = "alarm";

static alarm_t s_al[ALARM_COUNT] = {
    { false, 7, 0, 0x1F, 0 }, { false, 8, 0, 0x60, 0 }, { false, 6, 30, 0x1F, 0 },
};
static char s_files[ALARM_COUNT][AUDIO_NAME_MAX];   // звук будильника из прошивки (пусто — Classic)
static char s_snooze_file[AUDIO_NAME_MAX];
static char s_labels[ALARM_COUNT][ALARM_LABEL_MAX];   // подписи (пусто — без подписи)
static int s_snooze_idx = -1;                         // какой будильник отложен (для подписи)
static bool s_master = true;
static SemaphoreHandle_t s_mx;
static int s_last_min = -1;            // минута, в которую уже проверяли (чтобы не звонить дважды)
static bool s_ringing;
static int s_ring_idx = -1;
static uint32_t s_ring_ms;
static int s_snooze_min = -1;          // минута суток, когда позвонить снова (-1 — нет)

static void save(void)
{
    nvs_handle_t h;
    if (nvs_open("alarm", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "list", s_al, sizeof(s_al));
    nvs_set_blob(h, "files", s_files, sizeof(s_files));
    nvs_set_blob(h, "labels", s_labels, sizeof(s_labels));
    nvs_set_u8(h, "master", s_master ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

void alarm_init(void)
{
    s_mx = xSemaphoreCreateMutex();
    nvs_handle_t h;
    if (nvs_open("alarm", NVS_READONLY, &h) != ESP_OK) return;
    alarm_t tmp[ALARM_COUNT];
    size_t len = sizeof(tmp);
    if (nvs_get_blob(h, "list", tmp, &len) == ESP_OK && len == sizeof(tmp)) {
        for (int i = 0; i < ALARM_COUNT; i++)
            if (tmp[i].h < 24 && tmp[i].m < 60 && tmp[i].days < 0x80) { s_al[i] = tmp[i]; s_al[i].snd = AUDIO_CLASSIC; }
    }                                                  // старые встроенные сигналы убраны — остался Classic
    len = sizeof(s_files);
    if (nvs_get_blob(h, "files", s_files, &len) != ESP_OK || len != sizeof(s_files)) memset(s_files, 0, sizeof(s_files));
    for (int i = 0; i < ALARM_COUNT; i++) {                       // старые свои файлы → Classic
        s_files[i][AUDIO_NAME_MAX - 1] = 0;
        if (!audio_name_ok(s_files[i])) s_files[i][0] = 0;
    }
    len = sizeof(s_labels);
    if (nvs_get_blob(h, "labels", s_labels, &len) != ESP_OK || len != sizeof(s_labels)) memset(s_labels, 0, sizeof(s_labels));
    for (int i = 0; i < ALARM_COUNT; i++) s_labels[i][ALARM_LABEL_MAX - 1] = 0;
    uint8_t u8;
    if (nvs_get_u8(h, "master", &u8) == ESP_OK) s_master = u8 != 0;
    nvs_close(h);
}

void alarm_get_labels(char out[ALARM_COUNT][ALARM_LABEL_MAX])
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    memcpy(out, s_labels, sizeof(s_labels));
    xSemaphoreGive(s_mx);
}

bool alarm_set_label(int i, const char *label)
{
    if (i < 0 || i >= ALARM_COUNT || !label || strlen(label) >= ALARM_LABEL_MAX) return false;
    char t[ALARM_LABEL_MAX];
    int n = 0;
    for (const char *p = label; *p; p++)
        if ((unsigned char)*p >= 0x20 && *p != 0x7F) t[n++] = *p;     // без переводов строк и управляющих
    t[n] = 0;
    while (n > 0 && t[n - 1] == ' ') t[--n] = 0;
    const char *b = t;
    while (*b == ' ') b++;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (strcmp(s_labels[i], b) != 0) {
        snprintf(s_labels[i], ALARM_LABEL_MAX, "%s", b);
        save();
    }
    xSemaphoreGive(s_mx);
    return true;
}

bool alarm_ring_label(char *buf, int len)
{
    buf[0] = 0;
    int i = s_ring_idx;
    if (!s_ringing || i < 0 || i >= ALARM_COUNT) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    snprintf(buf, len, "%s", s_labels[i]);
    xSemaphoreGive(s_mx);
    return buf[0] != 0;
}

void alarm_get(alarm_t out[ALARM_COUNT], bool *master)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    memcpy(out, s_al, sizeof(s_al));
    if (master) *master = s_master;
    xSemaphoreGive(s_mx);
}

bool alarm_set(const alarm_t in[ALARM_COUNT], bool master)
{
    for (int i = 0; i < ALARM_COUNT; i++)
        if (in[i].h > 23 || in[i].m > 59 || in[i].snd >= AUDIO_SOUND_COUNT || in[i].days >= 0x80) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    memcpy(s_al, in, sizeof(s_al));
    s_master = master;
    save();
    xSemaphoreGive(s_mx);
    return true;
}

void alarm_get_files(char out[ALARM_COUNT][AUDIO_NAME_MAX])
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    memcpy(out, s_files, sizeof(s_files));
    xSemaphoreGive(s_mx);
}

bool alarm_set_file(int i, const char *name)
{
    if (i < 0 || i >= ALARM_COUNT || (name && name[0] && !audio_name_ok(name))) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    snprintf(s_files[i], AUDIO_NAME_MAX, "%s", name ? name : "");
    save();
    xSemaphoreGive(s_mx);
    return true;
}

bool alarm_master(void) { return s_master; }

void alarm_set_master(bool on)
{
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_master = on;
    if (!on) s_snooze_min = -1;
    save();
    xSemaphoreGive(s_mx);
}

bool alarm_next(char *buf, int len)
{
    struct tm tm;
    bool ok = clock_local(&tm);
    int now = ok ? tm.tm_hour * 60 + tm.tm_min : 0, wd = ok ? (tm.tm_wday + 6) % 7 : 0;
    int best = -1;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (s_master) {
        for (int i = 0; i < ALARM_COUNT; i++) {
            if (!s_al[i].on) continue;
            int t = s_al[i].h * 60 + s_al[i].m;
            for (int d = 0; d < 8; d++) {                     // ищем ближайший день, когда сработает
                int day = (wd + d) % 7;
                if (s_al[i].days && !(s_al[i].days & (1 << day))) continue;
                if (d == 0 && t <= now) continue;
                int dist = d * 1440 + t - now;
                if (best < 0 || dist < best) { best = dist; snprintf(buf, len, "%02d:%02d", s_al[i].h, s_al[i].m); }
                break;
            }
        }
    }
    xSemaphoreGive(s_mx);
    return best >= 0;
}

static void ring(const char *file, int idx)
{
    s_ringing = true;
    s_ring_idx = idx;
    s_ring_ms = app_millis();
    if (!audio_muted()) audio_play_file(file, AUDIO_CLASSIC, true);   // «Sound off» — звонок только экраном
    ESP_LOGI(TAG, "Alarm %d ringing%s", idx + 1, audio_muted() ? " (sound off)" : "");
}

void alarm_poll(const struct tm *tm, bool time_ok)
{
    if (s_ringing && app_millis() - s_ring_ms > ALARM_RING_MAX_S * 1000) {
        ESP_LOGI(TAG, "Alarm stopped after %d s", ALARM_RING_MAX_S);
        alarm_dismiss();
    }
    if (!time_ok) return;
    int min = tm->tm_hour * 60 + tm->tm_min;
    if (min == s_last_min) return;
    s_last_min = min;
    if (s_ringing) return;
    if (s_snooze_min >= 0 && min == s_snooze_min) {
        s_snooze_min = -1;
        if (s_master) { ring(s_snooze_file, s_snooze_idx); return; }
    }
    int wd = (tm->tm_wday + 6) % 7;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    for (int i = 0; i < ALARM_COUNT && s_master; i++) {
        alarm_t *a = &s_al[i];
        if (!a->on || a->h != tm->tm_hour || a->m != tm->tm_min) continue;
        if (a->days && !(a->days & (1 << wd))) continue;
        if (!a->days) { a->on = false; save(); }          // «один раз» — выключаем после звонка
        ring(s_files[i], i);
        break;
    }
    xSemaphoreGive(s_mx);
}

bool alarm_ringing(void) { return s_ringing; }
bool alarm_snoozed(void) { return s_snooze_min >= 0; }

void alarm_dismiss(void)
{
    if (!s_ringing) { s_snooze_min = -1; return; }
    s_ringing = false;
    audio_stop();
}

void alarm_snooze(void)
{
    if (!s_ringing) return;
    struct tm tm;
    if (clock_local(&tm)) {
        s_snooze_min = (tm.tm_hour * 60 + tm.tm_min + ALARM_SNOOZE_MIN) % 1440;
        if (s_ring_idx >= 0) memcpy(s_snooze_file, s_files[s_ring_idx], AUDIO_NAME_MAX);
        s_snooze_idx = s_ring_idx;
    }
    s_ringing = false;
    audio_stop();
    ESP_LOGI(TAG, "Snoozed %d min", ALARM_SNOOZE_MIN);
}
