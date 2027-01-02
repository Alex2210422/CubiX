#include "health.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include "esp_system.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "app_state.h"
#include "storage.h"
#include "usb_mtp.h"
#include "clock.h"
#include "logbuf.h"
#include "wifi_mgr.h"
#include <stdlib.h>

static const char *TAG = "sys";
#define NVS_NS        "sys"
#define LOG_DIR       ".cube"
#define LOG_MAX       (64 * 1024)           // больше — старый журнал уходит в log.old.txt
#define HEAP_LOW      (16 * 1024)           // внутренней памяти меньше — пора перезапуститься
#define HEAP_CRIT     (10 * 1024)           // совсем мало — перезапуск сразу, не дожидаясь простоя
#define BLOCK_LOW     (6 * 1024)            // самый большой свободный кусок меньше — память раздроблена
#define NIGHT_MIN_UP_S (2 * 3600)           // ночью перезапускаемся, только если проработали больше 2 ч

// Причина планового перезапуска переживает перезагрузку (память не очищается при старте)
static RTC_NOINIT_ATTR char s_planned[32];
static RTC_NOINIT_ATTR uint32_t s_planned_magic;
#define PLANNED_MAGIC 0xC0BE1234

static char s_last[64] = "";
static bool s_journal = false;              // NVS sys/journal
static bool s_tidy = false;                 // убрать с карты служебную папку
static bool s_night_on = true;
static int  s_night_min = 4 * 60;          // 04:00
static int  s_low_count = 0;

static const char *reason_text(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:   return "power on";
    case ESP_RST_SW:        return "software restart";
    case ESP_RST_PANIC:     return "CRASH: software error";
    case ESP_RST_INT_WDT:   return "CRASH: hang (interrupt watchdog)";
    case ESP_RST_TASK_WDT:  return "CRASH: hang (task watchdog)";
    case ESP_RST_WDT:       return "CRASH: hang (hardware watchdog)";
    case ESP_RST_BROWNOUT:  return "CRASH: power dropped (brownout)";
    case ESP_RST_DEEPSLEEP: return "wake from sleep";
    case ESP_RST_EXT:       return "reset button";
    default:                return "unknown reason";
    }
}

// Журнал выключен: убираем с карты всё служебное. Чужого не трогаем: папка уйдёт, только если пуста.
static void tidy(void)
{
    static const char *const names[] = { "log.txt", "log.old.txt", "clip.txt", "sync.part", "sync.txt.part" };
    if (!storage_acquire()) return;          // память у компьютера — попробуем позже
    char path[96];
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/" LOG_DIR "/%s", storage_root(), names[i]);
        unlink(path);
    }
    snprintf(path, sizeof(path), "%s/" LOG_DIR, storage_root());
    if (rmdir(path) == 0) usb_mtp_file_removed(path);
    s_tidy = false;
    storage_release();
}

bool health_journal_get(void) { return s_journal; }

void health_journal_set(bool on)
{
    if (on == s_journal) return;
    s_journal = on;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "journal", on ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
    s_tidy = !on;
    if (on) health_log("Journal turned on. Last restart: %s", s_last);
    else tidy();
}

void health_log(const char *fmt, ...)
{
    if (!s_journal) {                        // на карту не пишем — строка останется в живом логе
        char line[200];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(line, sizeof(line), fmt, ap);
        va_end(ap);
        ESP_LOGI(TAG, "%s", line);
        return;
    }
    if (!storage_acquire()) return;          // память у компьютера — журнал не пишем
    const char *root = storage_root();
    char dir[64], path[96], old[96];
    snprintf(dir, sizeof(dir), "%s/" LOG_DIR, root);
    snprintf(path, sizeof(path), "%s/log.txt", dir);
    mkdir(dir, 0775);
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > LOG_MAX) {
        snprintf(old, sizeof(old), "%s/log.old.txt", dir);
        remove(old);
        rename(path, old);
    }
    FILE *f = fopen(path, "a");
    if (f) {
        struct tm tm;
        if (clock_local(&tm)) fprintf(f, "%04d-%02d-%02d %02d:%02d:%02d  ", tm.tm_year + 1900, tm.tm_mon + 1,
                                      tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
        else fprintf(f, "(time not set, %lus)  ", (unsigned long)(app_millis() / 1000));
        va_list ap;
        va_start(ap, fmt);
        vfprintf(f, fmt, ap);
        va_end(ap);
        fputc('\n', f);
        fclose(f);
    }
    storage_release();
}

static void planned_restart(const char *why)
{
    ESP_LOGW(TAG, "Planned restart: %s", why);
    snprintf(s_planned, sizeof(s_planned), "%s", why);
    s_planned_magic = PLANNED_MAGIC;
    esp_restart();
}

bool health_planned_start(void)
{
    return esp_reset_reason() == ESP_RST_SW && s_planned_magic == PLANNED_MAGIC;
}

void health_init(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        uint8_t on = 1, j = 0;
        uint16_t m = 0;
        if (nvs_get_u8(h, "nr_on", &on) == ESP_OK) s_night_on = on != 0;
        if (nvs_get_u16(h, "nr_min", &m) == ESP_OK && m < 24 * 60) s_night_min = m;
        if (nvs_get_u8(h, "journal", &j) == ESP_OK) s_journal = j != 0;
        nvs_close(h);
    }
    s_tidy = !s_journal;
    if (s_tidy) tidy();
    esp_reset_reason_t r = esp_reset_reason();
    if (r == ESP_RST_SW && s_planned_magic == PLANNED_MAGIC) {
        snprintf(s_last, sizeof(s_last), "planned: %s", s_planned);
    } else {
        snprintf(s_last, sizeof(s_last), "%s", reason_text(r));
    }
    s_planned_magic = 0;
    multi_heap_info_t mi;
    heap_caps_get_info(&mi, MALLOC_CAP_INTERNAL);
    health_log("Start. Reason: %s. Free memory: %u KB", s_last, (unsigned)(mi.total_free_bytes / 1024));
}

const char *health_last_reset(void) { return s_last; }

void health_night_get(bool *on, int *minute)
{
    *on = s_night_on;
    *minute = s_night_min;
}

void health_night_set(bool on, int minute)
{
    if (minute < 0 || minute >= 24 * 60) minute = s_night_min;
    s_night_on = on;
    s_night_min = minute;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "nr_on", on ? 1 : 0);
        nvs_set_u16(h, "nr_min", (uint16_t)minute);
        nvs_commit(h);
        nvs_close(h);
    }
}

// Простой: никто не загружает файлы, нет обновления прошивки, USB не занят компьютером, экран погас
static bool idle(bool screen_awake)
{
    app_state_t st;
    app_state_get(&st);
    usb_state_t u = storage_usb_state();
    return !screen_awake && !st.ota_running && storage_busy() == 0 && u != USB_PC && u != USB_CUBE && u != USB_MTP;
}

// Тот же простой, но кубик подключён к компьютеру как телефон (MTP): перезагрузка выкинет окно USB,
// поэтому вместо неё только мягкий перезапуск Wi-Fi (USB и экран не трогаем)
static bool idle_on_mtp(bool screen_awake)
{
    app_state_t st;
    app_state_get(&st);
    return !screen_awake && !st.ota_running && storage_busy() == 0 && storage_usb_state() == USB_MTP;
}

static void soft_cleanup(const char *why)
{
    size_t b0 = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    size_t f0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    bool ok = wifi_mgr_soft_restart();
    health_log("%s cleanup (Wi-Fi restart, USB stays)%s: free %u -> %u B, largest block %u -> %u B", why,
               ok ? "" : " skipped", (unsigned)f0, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
               (unsigned)b0, (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

// Предупреждения и ошибки из лога — в журнал на карте (переживают перезапуск)
static void flush_warnings(void)
{
    if (!s_journal) return;
    char *buf = heap_caps_malloc(8 * 1024, MALLOC_CAP_SPIRAM);
    if (!buf) return;
    size_t n = logbuf_take_warnings(buf, 8 * 1024);
    if (n && storage_acquire()) {
        char path[96];
        snprintf(path, sizeof(path), "%s/" LOG_DIR "/log.txt", storage_root());
        FILE *f = fopen(path, "a");
        if (f) { fwrite(buf, 1, n, f); fclose(f); }
        storage_release();
    }
    free(buf);
}

void health_poll(bool screen_awake)
{
    static uint32_t n = 0;
    n++;
    if (n <= 60 && n % 2 == 0)                // первые 30 с: сколько внутренней памяти (для отладки)
        ESP_LOGW(TAG, "RAM %us: free %u B, largest %u B", (unsigned)(n / 2),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    if (n % 60 != 15) return;                 // всё ниже — раз в 30 с
    flush_warnings();
    if (s_tidy) tidy();

    // Память: если её стало мало, перезапускаемся, пока ничего не сломалось
    size_t freeb = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t block = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (freeb < HEAP_CRIT) {
        health_log("Memory critically low (%u B), restarting", (unsigned)freeb);
        planned_restart("low memory");
    }
    if (freeb < HEAP_LOW || block < BLOCK_LOW) s_low_count++;
    else s_low_count = 0;
    if (s_low_count >= 3 && idle(screen_awake)) {        // полторы минуты подряд мало памяти
        health_log("Memory low: free %u B, largest block %u B, restarting", (unsigned)freeb, (unsigned)block);
        planned_restart("low memory");
    }
    static uint32_t soft_at_s = 0;                        // на USB: мягкая чистка, не чаще раза в час
    uint32_t up_s = app_millis() / 1000;
    if (s_low_count >= 3 && idle_on_mtp(screen_awake) && (!soft_at_s || up_s - soft_at_s > 3600)) {
        soft_at_s = up_s;
        s_low_count = 0;
        soft_cleanup("Memory low");
    }
    if (n % 7200 == 15)                                   // раз в час: видно, дробится ли память со временем
        health_log("Memory: free %u B, largest block %u B, up %u h", (unsigned)freeb, (unsigned)block,
                   (unsigned)(up_s / 3600));

    // Ночная перезагрузка: в заданное время (и в течение часа после, если кубик был занят)
    struct tm tm;
    if (s_night_on && app_millis() / 1000 > NIGHT_MIN_UP_S && clock_local(&tm)) {
        int now = tm.tm_hour * 60 + tm.tm_min;
        int late = (now - s_night_min + 24 * 60) % (24 * 60);
        if (late < 60 && idle(screen_awake)) {
            health_log("Nightly restart");
            planned_restart("nightly");
        }
        static int soft_day = -1;                         // на USB: раз за ночь мягкая чистка вместо перезагрузки
        if (late < 60 && soft_day != tm.tm_yday && idle_on_mtp(screen_awake)) {
            soft_day = tm.tm_yday;
            soft_at_s = up_s;
            soft_cleanup("Nightly");
        }
    }
}
