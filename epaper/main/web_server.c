// Веб-сервер платы: страница обмена файлами, настройка Wi-Fi, обновление прошивки.
#include "web_server.h"
#include <string.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "app_state.h"
#include "storage.h"
#include "audio.h"
#include "wifi_mgr.h"
#include "clock.h"
#include "bat.h"
#include "eta.h"
#include "health.h"
#include "logbuf.h"
#include "usb_mtp.h"
#include "ui.h"
#include "cfg.h"
#include "shtc3.h"
#include "sync.h"
#include "nvs.h"
#include "miniz.h"

static const char *TAG = "web";
static const char *usb_state_name(usb_state_t s);

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[]   asm("_binary_index_html_end");

// Буфер для файлов во внутренней памяти: карта пишет из него напрямую, большими кусками
#define IO_BUF_SIZE   (32 * 1024)
static void *io_buf_alloc(void)
{
    void *p = heap_caps_malloc(IO_BUF_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    return p ? p : malloc(IO_BUF_SIZE);
}
#define PATH_MAX_LEN  512
#define RECENT_MAX    12
#define RECENT_KEEP_DEF 30    // «Just received» по умолчанию 30 с (0 = выключено)

static int s_recent_keep = -1;  // секунды, читается из NVS при первом обращении

static bool recent_keep_ok(int v) { return v == 0 || v == 5 || v == 10 || v == 15 || v == 30 || v == 60; }

static int clip_fmt(void);

static int recent_keep(void)
{
    if (s_recent_keep < 0) {
        s_recent_keep = RECENT_KEEP_DEF;
        nvs_handle_t h; uint8_t v;
        if (nvs_open("web", NVS_READONLY, &h) == ESP_OK) {
            if (nvs_get_u8(h, "recent", &v) == ESP_OK && recent_keep_ok(v)) s_recent_keep = v;
            nvs_close(h);
        }
    }
    return s_recent_keep;
}

typedef struct {
    char path[200];           // путь относительно корня
    uint32_t size;
    uint32_t at_ms;
} recent_t;

static httpd_handle_t s_server = NULL;
static recent_t s_recent[RECENT_MAX];
static int s_recent_n = 0;
static SemaphoreHandle_t s_recent_lock;

/* ------------------------------------------------------------------ утилиты */

static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char h[3] = { s[1], s[2], 0 };
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else if (*s == '+') {
            *o++ = ' ';
        } else {
            *o++ = *s;
        }
    }
    *o = 0;
}

// Достать параметр из строки запроса (с декодированием). true если найден.
static bool get_param(httpd_req_t *req, const char *key, char *out, size_t size)
{
    out[0] = 0;
    size_t ql = httpd_req_get_url_query_len(req);
    if (ql == 0) return false;
    char *q = malloc(2 * (ql + 1)), *raw = q + ql + 1;      // значение в строке запроса (%D0%9F…) длиннее самого текста
    if (!q) return false;
    bool ok = false;
    if (httpd_req_get_url_query_str(req, q, ql + 1) == ESP_OK &&
        httpd_query_key_value(q, key, raw, ql + 1) == ESP_OK) {
        url_decode(raw);
        ok = strlcpy(out, raw, size) < size;
        if (!ok) out[0] = 0;
    }
    free(q);
    return ok;
}

// Проверка относительного пути: без частей «..» и «.», без "\\", без управляющих символов.
// Имя вроде «report..v2.pdf» — можно (раньше любые две точки подряд запрещали, и такой файл нельзя было открыть).
static bool rel_path_ok(const char *rel)
{
    if (strchr(rel, '\\')) return false;
    for (const unsigned char *p = (const unsigned char *)rel; *p; p++) if (*p < 0x20) return false;
    for (const char *s = rel; *s;) {
        while (*s == '/') s++;
        size_t n = strcspn(s, "/");
        if ((n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.')) return false;
        s += n;
    }
    return true;
}

// Полный путь из относительного. rel может начинаться с "/" или быть пустым (корень).
static bool full_path(const char *rel, char *out, size_t size)
{
    if (!storage_root() || !rel_path_ok(rel)) return false;
    while (*rel == '/') rel++;
    int n = snprintf(out, size, "%s%s%s", storage_root(), *rel ? "/" : "", rel);
    if (n <= 0 || n >= (int)size) return false;
    size_t l = strlen(out);
    while (l > 1 && out[l - 1] == '/') out[--l] = 0;     // без "/" в конце
    return true;
}

// Имя файла: убрать символы, запрещённые в FAT, и путь (если браузер прислал)
static void clean_name(char *name)
{
    char *slash = strrchr(name, '/');
    if (slash) memmove(name, slash + 1, strlen(slash + 1) + 1);
    for (char *p = name; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || strchr("\\:*?\"<>|", c)) *p = '_';
    }
    // точки и пробелы в начале/конце FAT не любит
    while (name[0] == '.' || name[0] == ' ') memmove(name, name + 1, strlen(name));
    size_t l = strlen(name);
    while (l && (name[l - 1] == ' ' || name[l - 1] == '.')) name[--l] = 0;
    if (!name[0]) strcpy(name, "file");
}

static bool exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0;
}

static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!s) return httpd_resp_send_500(req);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t r = httpd_resp_sendstr(req, s);
    free(s);
    return r;
}

static esp_err_t send_err(httpd_req_t *req, const char *status, const char *msg)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    char buf[200];
    snprintf(buf, sizeof(buf), "{\"error\":\"%s\"}", msg);
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t send_ok(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static void recent_add(const char *rel, uint32_t size)
{
    xSemaphoreTake(s_recent_lock, portMAX_DELAY);
    if (s_recent_n == RECENT_MAX) {
        memmove(&s_recent[0], &s_recent[1], sizeof(recent_t) * (RECENT_MAX - 1));
        s_recent_n--;
    }
    recent_t *r = &s_recent[s_recent_n++];
    strlcpy(r->path, rel, sizeof(r->path));
    r->size = size;
    r->at_ms = app_millis();
    xSemaphoreGive(s_recent_lock);
}

void web_recent_add(const char *rel, uint32_t size)
{
    if (s_recent_lock && rel && rel_path_ok(rel)) recent_add(rel, size);
}

/* ------------------------------------------------------------------ страницы */

static esp_err_t h_index(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start - 1);
}

// Значок для «На экран Домой» на iPhone и значок вкладки
extern const uint8_t touch_icon_start[] asm("_binary_apple_touch_icon_png_start");
extern const uint8_t touch_icon_end[]   asm("_binary_apple_touch_icon_png_end");
extern const uint8_t fav_ico_start[]    asm("_binary_cubix_paper_ico_start");
extern const uint8_t fav_ico_end[]      asm("_binary_cubix_paper_ico_end");

static esp_err_t h_touch_icon(httpd_req_t *req)
{
    httpd_resp_set_type(req, "image/png");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, (const char *)touch_icon_start, touch_icon_end - touch_icon_start);
}

static esp_err_t h_favicon(httpd_req_t *req)
{
    httpd_resp_set_type(req, "image/x-icon");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, (const char *)fav_ico_start, fav_ico_end - fav_ico_start);
}

static const char *mode_name(net_mode_t m)
{
    switch (m) {
    case NET_CONNECTED:  return "sta";
    case NET_SETUP_AP:   return "ap";
    case NET_CONNECTING: return "connecting";
    default:             return "starting";
    }
}

static volatile uint32_t s_last_ms;
uint32_t web_last_ms(void) { return s_last_ms; }

static esp_err_t h_status(httpd_req_t *req)
{
    s_last_ms = app_millis();
    app_state_t st;
    app_state_get(&st);
    const esp_app_desc_t *d = esp_app_get_description();
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "name", "CubiX Paper");
    cJSON_AddStringToObject(r, "ver", d->version);
    cJSON_AddStringToObject(r, "mode", mode_name(st.mode));
    cJSON_AddStringToObject(r, "ssid", st.ssid);
    cJSON_AddStringToObject(r, "ip", st.ip);
    cJSON_AddStringToObject(r, "ap", st.ap_ssid);
    cJSON_AddNumberToObject(r, "rssi", st.rssi);
    cJSON_AddNumberToObject(r, "uptime", app_millis() / 1000);
    struct tm lt;
    cJSON_AddBoolToObject(r, "timeOk", clock_local(&lt));
    cJSON_AddNumberToObject(r, "time", (double)time(NULL));
    cJSON_AddNumberToObject(r, "tz", clock_tz_min());
    cJSON_AddStringToObject(r, "lastReset", health_last_reset());
    bool non; int nmin;
    health_night_get(&non, &nmin);
    cJSON *nr = cJSON_AddObjectToObject(r, "night");
    cJSON_AddBoolToObject(nr, "on", non);
    cJSON_AddNumberToObject(nr, "min", nmin);
    cJSON *s = cJSON_AddObjectToObject(r, "storage");
    cJSON_AddBoolToObject(s, "ok", st.storage_ok);
    cJSON_AddBoolToObject(s, "sd", st.storage_sd);
    cJSON_AddBoolToObject(s, "sdBad", st.storage_sd_bad);
    cJSON_AddNumberToObject(s, "total", (double)st.storage_total);
    cJSON_AddNumberToObject(s, "free", (double)st.storage_free);
    cJSON *u = cJSON_AddObjectToObject(r, "usb");
    usb_mode_t um = storage_usb_mode();
    cJSON_AddBoolToObject(u, "flash", um == USB_MODE_FLASH);
    cJSON_AddStringToObject(u, "mode", um == USB_MODE_FLASH ? "flash" : um == USB_MODE_MTP ? "mtp" : "charge");
    cJSON_AddStringToObject(u, "state", usb_state_name(storage_usb_state()));
    cJSON_AddBoolToObject(u, "wsync", usb_wsync_get());
    cJSON_AddBoolToObject(u, "arec", usb_arec_get());
    {
        bool son; char a[16], m[16], g[16];
        wifi_mgr_static_ip(&son, a, m, g, sizeof(a));
        cJSON *si = cJSON_AddObjectToObject(r, "sip");
        cJSON_AddBoolToObject(si, "on", son);
        cJSON_AddStringToObject(si, "ip", a);
        cJSON_AddStringToObject(si, "mask", m);
        cJSON_AddStringToObject(si, "gw", g);
        wifi_mgr_current_net(m, g, sizeof(m));
        cJSON_AddStringToObject(si, "curMask", m);
        cJSON_AddStringToObject(si, "curGw", g);
    }
    cJSON *rec = cJSON_AddArrayToObject(r, "recent");
    uint32_t now = app_millis();
    int keep = recent_keep();
    xSemaphoreTake(s_recent_lock, portMAX_DELAY);
    for (int i = s_recent_n - 1; i >= 0; i--) {
        uint32_t age = (now - s_recent[i].at_ms) / 1000;
        if (age >= (uint32_t)keep) continue;
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "path", s_recent[i].path);
        cJSON_AddNumberToObject(it, "size", s_recent[i].size);
        cJSON_AddNumberToObject(it, "age", age);
        cJSON_AddItemToArray(rec, it);
    }
    xSemaphoreGive(s_recent_lock);
    cJSON_AddNumberToObject(r, "recentKeep", keep);
    cJSON_AddBoolToObject(r, "journal", health_journal_get());
    cJSON_AddStringToObject(r, "clipFmt", clip_fmt() ? "docx" : "txt");
    {
        cfg_t c;
        cfg_get(&c);
        cJSON *o = cJSON_AddObjectToObject(r, "paper");
        cJSON_AddBoolToObject(o, "inv", c.inv);
        cJSON_AddNumberToObject(o, "rot", c.rot);
        cJSON_AddNumberToObject(o, "face", c.face);
        cJSON_AddBoolToObject(o, "tmp", c.tmp);
        cJSON_AddBoolToObject(o, "led", c.led);
        cJSON_AddBoolToObject(o, "snd", c.snd);
        cJSON_AddStringToObject(o, "nsf", c.nsf);
        cJSON_AddNumberToObject(o, "vol", c.vol);
        cJSON_AddBoolToObject(o, "quiet", c.quiet);
        cJSON_AddNumberToObject(o, "qf", c.qf);
        cJSON_AddNumberToObject(o, "qt", c.qt);
    }
    {
        cJSON *o = cJSON_AddObjectToObject(r, "sens");
        float t, h;
        bool ok = shtc3_get(&t, &h);
        cJSON_AddBoolToObject(o, "ok", ok);
        if (ok) {
            cJSON_AddNumberToObject(o, "t", roundf(t * 10) / 10);
            cJSON_AddNumberToObject(o, "h", roundf(h));
        }
        cJSON_AddNumberToObject(o, "toff", shtc3_trim_get());
    }
    {
        sync_info_t y;
        sync_get(&y);
        cJSON *o = cJSON_AddObjectToObject(r, "sync");
        cJSON_AddBoolToObject(o, "on", y.on);
        cJSON_AddNumberToObject(o, "iv", y.iv);
        cJSON_AddStringToObject(o, "host", y.host);
        cJSON_AddBoolToObject(o, "conn", y.conn);
        cJSON_AddNumberToObject(o, "seen", y.seen_s);
        cJSON_AddStringToObject(o, "ip", y.ip);
        cJSON_AddStringToObject(o, "ver", y.ver);
        cJSON_AddNumberToObject(o, "last", (double)y.last);
        cJSON_AddStringToObject(o, "st", y.state);
        cJSON_AddNumberToObject(o, "n", y.copied);
    }
    eta_json(r);
    {
        bat_info_t b;
        bat_get(&b);
        cJSON *o = cJSON_AddObjectToObject(r, "bat");
        cJSON_AddNumberToObject(o, "mv", b.mv);
        cJSON_AddNumberToObject(o, "pct", b.pct);
        cJSON_AddNumberToObject(o, "up", b.up_s);
        cJSON_AddNumberToObject(o, "rate", b.rate);
        cJSON_AddNumberToObject(o, "left", b.left);
    }
    cJSON_AddNumberToObject(r, "fsRev", storage_fs_rev());
    return send_json(req, r);
}

// POST /api/time?epoch=<сек UTC>&tz=<минуты от UTC> — время с телефона и/или часовой пояс
static esp_err_t h_time(httpd_req_t *req)
{
    char v[24];
    bool has_e = get_param(req, "epoch", v, sizeof(v));
    int64_t epoch = has_e ? strtoll(v, NULL, 10) : 0;
    bool has_tz = get_param(req, "tz", v, sizeof(v));
    int tz = has_tz ? atoi(v) : 0;
    clock_set(epoch, has_e, tz, has_tz);
    if (get_param(req, "auto", v, sizeof(v))) clock_auto_set();
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", true);
    return send_json(req, r);
}

/* ------------------------------------------------------------------ файлы */

static esp_err_t h_list(httpd_req_t *req)
{
    char rel[256], dir[PATH_MAX_LEN], fp[PATH_MAX_LEN];
    get_param(req, "path", rel, sizeof(rel));
    if (!full_path(rel, dir, sizeof(dir))) return send_err(req, "400 Bad Request", "bad path");
    DIR *d = opendir(dir);
    if (!d) return send_err(req, "404 Not Found", "no folder");
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "path", rel);
    cJSON *arr = cJSON_AddArrayToObject(r, "items");
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;              // скрытые и недогруженные (.part)
        if (snprintf(fp, sizeof(fp), "%s/%s", dir, e->d_name) >= (int)sizeof(fp)) continue;
        struct stat st;
        if (stat(fp, &st) != 0) continue;
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "n", e->d_name);
        cJSON_AddBoolToObject(it, "d", S_ISDIR(st.st_mode));
        cJSON_AddNumberToObject(it, "s", (double)st.st_size);
        cJSON_AddNumberToObject(it, "t", (double)st.st_mtime);
        cJSON_AddItemToArray(arr, it);
        taskYIELD();
    }
    closedir(d);
    return send_json(req, r);
}

static void content_type_for(const char *name, char *out, size_t size)
{
    const char *ext = strrchr(name, '.');
    const char *t = "application/octet-stream";
    if (ext) {
        static const char *map[][2] = {
            {".jpg", "image/jpeg"}, {".jpeg", "image/jpeg"}, {".png", "image/png"}, {".gif", "image/gif"},
            {".webp", "image/webp"}, {".heic", "image/heic"}, {".bmp", "image/bmp"},
            {".mp4", "video/mp4"}, {".mov", "video/quicktime"}, {".mp3", "audio/mpeg"}, {".m4a", "audio/mp4"},
            {".pdf", "application/pdf"}, {".txt", "text/plain; charset=utf-8"},
            {".htm", "text/html; charset=utf-8"}, {".html", "text/html; charset=utf-8"},
            {".heif", "image/heif"}, {".m4v", "video/x-m4v"}, {".wav", "audio/wav"},
            {".csv", "text/csv; charset=utf-8"}, {".json", "application/json"}, {".rtf", "application/rtf"},
            {".zip", "application/zip"}, {".doc", "application/msword"}, {".xls", "application/vnd.ms-excel"},
            {".ppt", "application/vnd.ms-powerpoint"},
            {".docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document"},
            {".xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"},
            {".pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation"},
        };
        for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
            if (!strcasecmp(ext, map[i][0])) { t = map[i][1]; break; }
        }
    }
    strlcpy(out, t, size);
}

// GET /api/file?path=...&dl=1 — скачать (dl=1) или открыть в браузере
static esp_err_t h_file(httpd_req_t *req)
{
    char rel[256], fp[PATH_MAX_LEN], dl[4];
    get_param(req, "path", rel, sizeof(rel));
    bool download = get_param(req, "dl", dl, sizeof(dl)) && dl[0] == '1';
    if (!rel[0] || !full_path(rel, fp, sizeof(fp))) return send_err(req, "400 Bad Request", "bad path");
    struct stat st;
    if (stat(fp, &st) != 0 || S_ISDIR(st.st_mode)) return send_err(req, "404 Not Found", "no file");
    FILE *f = fopen(fp, "rb");
    if (!f) return send_err(req, "500 Internal Server Error", "open failed");

    const char *name = strrchr(fp, '/') ? strrchr(fp, '/') + 1 : fp;
    char ctype[96];
    content_type_for(name, ctype, sizeof(ctype));
    // Скачивание — «просто данные»: иначе Safari на iPhone открывает PDF/фото просмотром вместо «Загрузить?».
    // Имя с расширением (.pdf и т.д.) остаётся в Content-Disposition, так что в «Файлах» он будет как надо
    httpd_resp_set_type(req, download ? "application/octet-stream" : ctype);

    // Content-Disposition: ASCII-запасное имя + настоящее имя в UTF-8 (для кириллицы)
    char *cd = malloc(1024);
    if (cd) {
        char ascii[100];
        size_t j = 0;
        for (const char *p = name; *p && j < sizeof(ascii) - 1; p++) {
            unsigned char c = (unsigned char)*p;
            ascii[j++] = (c >= 0x20 && c < 0x7F && c != '"' && c != '\\') ? c : '_';
        }
        ascii[j] = 0;
        int n = snprintf(cd, 1024, "%s; filename=\"%s\"; filename*=UTF-8''", download ? "attachment" : "inline", ascii);
        for (const unsigned char *p = (const unsigned char *)name; *p && n < 1000; p++) {
            if (isalnum(*p) || strchr("-._~", *p)) cd[n++] = *p;
            else n += snprintf(cd + n, 1024 - n, "%%%02X", *p);
        }
        cd[n] = 0;
        httpd_resp_set_hdr(req, "Content-Disposition", cd);
    }
    char len[24];
    snprintf(len, sizeof(len), "%ld", (long)st.st_size);
    httpd_resp_set_hdr(req, "Content-Length", len);   // браузер покажет прогресс скачивания
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    char *buf = io_buf_alloc();
    esp_err_t ret = ESP_OK;
    if (!buf) {
        ret = ESP_ERR_NO_MEM;
    } else {
        size_t n;
        while ((n = fread(buf, 1, IO_BUF_SIZE, f)) > 0) {
            if (httpd_resp_send_chunk(req, buf, n) != ESP_OK) { ret = ESP_FAIL; break; }
        }
        if (ret == ESP_OK) httpd_resp_send_chunk(req, NULL, 0);
    }
    fclose(f);
    free(buf);
    free(cd);
    return ret;
}

// POST /api/upload?path=папка&name=имя — тело запроса = содержимое файла
static esp_err_t h_upload(httpd_req_t *req)
{
    char rel[256], name[256], dir[PATH_MAX_LEN], dst[PATH_MAX_LEN], tmp[PATH_MAX_LEN];
    get_param(req, "path", rel, sizeof(rel));
    if (!get_param(req, "name", name, sizeof(name)) || !name[0]) return send_err(req, "400 Bad Request", "no name");
    clean_name(name);
    if (!full_path(rel, dir, sizeof(dir))) return send_err(req, "400 Bad Request", "bad path");

    // Свободное место
    storage_update_usage();
    app_state_t st;
    app_state_get(&st);
    if ((uint64_t)req->content_len + 64 * 1024 > st.storage_free) return send_err(req, "507 Insufficient Storage", "no space");

    // Если такое имя уже есть: "image.jpg" -> "image (1).jpg"
    char base[256], ext[40] = "";
    strlcpy(base, name, sizeof(base));
    char *dot = strrchr(base, '.');
    if (dot && dot != base && strlen(dot) < sizeof(ext)) { strlcpy(ext, dot, sizeof(ext)); *dot = 0; }
    if (snprintf(dst, sizeof(dst), "%s/%s", dir, name) >= (int)sizeof(dst)) return send_err(req, "400 Bad Request", "long name");
    for (int i = 1; exists(dst) && i < 1000; i++) {
        snprintf(name, sizeof(name), "%s (%d)%s", base, i, ext);
        snprintf(dst, sizeof(dst), "%s/%s", dir, name);
    }
    snprintf(tmp, sizeof(tmp), "%s/.%s.part", dir, name);

    FILE *f = fopen(tmp, "wb");
    if (!f) return send_err(req, "500 Internal Server Error", "create failed");
    char *buf = io_buf_alloc();
    if (!buf) { fclose(f); unlink(tmp); return send_err(req, "500 Internal Server Error", "no memory"); }

    size_t left = req->content_len;
    bool fail = false;
    int timeouts = 0;
    // Копим полный буфер и пишем на карту одним куском: Wi-Fi отдаёт по 1–6 КБ,
    // а карта пишет большие куски гораздо быстрее мелких
    size_t have = 0;
    while (left > 0) {
        size_t room = IO_BUF_SIZE - have;
        int n = httpd_req_recv(req, buf + have, left < room ? left : room);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) continue;
        if (n <= 0) { fail = true; break; }
        timeouts = 0;
        have += n;
        left -= n;
        if (have == (size_t)IO_BUF_SIZE || left == 0) {
            if (fwrite(buf, 1, have, f) != have) { fail = true; break; }
            have = 0;
        }
    }
    free(buf);
    fclose(f);
    if (fail) {
        unlink(tmp);
        ESP_LOGW(TAG, "Upload aborted: %s", name);
        return send_err(req, "500 Internal Server Error", "upload failed");
    }
    if (rename(tmp, dst) != 0) {
        unlink(tmp);
        return send_err(req, "500 Internal Server Error", "rename failed");
    }

    char relfile[512];
    const char *r = rel; while (*r == '/') r++;
    snprintf(relfile, sizeof(relfile), "%s%s%s", r, *r ? "/" : "", name);
    recent_add(relfile, req->content_len);
    app_state_t *s = app_state_lock();
    strlcpy(s->last_file, name, sizeof(s->last_file));
    s->last_file_ms = app_millis();
    s->files_received++;
    app_state_unlock();
    storage_update_usage();
    usb_mtp_file_added(dst);            // компьютеру по MTP: появился новый файл
    storage_fs_changed();
    ESP_LOGI(TAG, "Received file %s (%u bytes)", relfile, (unsigned)req->content_len);
    ui_file_received();

    cJSON *res = cJSON_CreateObject();
    cJSON_AddBoolToObject(res, "ok", true);
    cJSON_AddStringToObject(res, "name", name);
    cJSON_AddStringToObject(res, "path", relfile);
    return send_json(req, res);
}

static int rm_tree(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) return unlink(path);
    DIR *d = opendir(path);
    if (!d) return -1;
    struct dirent *e;
    char *child = malloc(PATH_MAX_LEN);
    if (!child) { closedir(d); return -1; }
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (snprintf(child, PATH_MAX_LEN, "%s/%s", path, e->d_name) < PATH_MAX_LEN) rm_tree(child);
    }
    closedir(d);
    free(child);
    return rmdir(path);
}

static esp_err_t h_delete(httpd_req_t *req)
{
    char rel[256], fp[PATH_MAX_LEN];
    get_param(req, "path", rel, sizeof(rel));
    const char *r = rel; while (*r == '/') r++;
    if (!*r || !full_path(rel, fp, sizeof(fp))) return send_err(req, "400 Bad Request", "bad path");
    if (rm_tree(fp) != 0) return send_err(req, "500 Internal Server Error", "delete failed");
    storage_update_usage();
    usb_mtp_file_removed(fp);
    storage_fs_changed();
    return send_ok(req);
}

// POST /api/clear — удалить с карты всё, кроме служебного (журнал, если он включён, и список сверки)
static esp_err_t h_clear(httpd_req_t *req)
{
    char *p = malloc(PATH_MAX_LEN);
    DIR *d = p ? opendir(storage_root()) : NULL;
    if (!d) { free(p); return send_err(req, "500 Internal Server Error", "card"); }
    int bad = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") ||
            !strcmp(e->d_name, ".cube") || !strncmp(e->d_name, ".sync.", 6)) continue;
        bool own = !strcasecmp(e->d_name, "System Volume Information");      // папка Windows: не удалилась — не беда
        if (snprintf(p, PATH_MAX_LEN, "%s/%s", storage_root(), e->d_name) >= PATH_MAX_LEN) { bad++; continue; }
        if (rm_tree(p) == 0) usb_mtp_file_removed(p);
        else if (!own) bad++;
    }
    closedir(d);
    free(p);
    storage_update_usage();
    storage_fs_changed();
    sync_cleared();
    ESP_LOGI(TAG, "All files deleted from the web page, %d failed", bad);
    return bad ? send_err(req, "500 Internal Server Error", "some files were not deleted") : send_ok(req);
}

static esp_err_t h_rename(httpd_req_t *req)
{
    char rel[256], to[256], fp[PATH_MAX_LEN], np[PATH_MAX_LEN];
    get_param(req, "path", rel, sizeof(rel));
    get_param(req, "to", to, sizeof(to));
    clean_name(to);
    const char *r = rel; while (*r == '/') r++;
    if (!*r || !full_path(rel, fp, sizeof(fp))) return send_err(req, "400 Bad Request", "bad path");
    strlcpy(np, fp, sizeof(np));
    char *slash = strrchr(np, '/');
    if (!slash) return send_err(req, "400 Bad Request", "bad path");
    slash[1] = 0;
    if (strlcat(np, to, sizeof(np)) >= sizeof(np)) return send_err(req, "400 Bad Request", "long name");
    if (exists(np)) return send_err(req, "409 Conflict", "exists");
    if (rename(fp, np) != 0) return send_err(req, "500 Internal Server Error", "rename failed");
    usb_mtp_file_removed(fp);
    usb_mtp_file_added(np);
    storage_fs_changed();
    return send_ok(req);
}

static esp_err_t h_mkdir(httpd_req_t *req)
{
    char rel[256], name[160], dir[PATH_MAX_LEN], fp[PATH_MAX_LEN];
    get_param(req, "path", rel, sizeof(rel));
    get_param(req, "name", name, sizeof(name));
    clean_name(name);
    if (!full_path(rel, dir, sizeof(dir))) return send_err(req, "400 Bad Request", "bad path");
    if (snprintf(fp, sizeof(fp), "%s/%s", dir, name) >= (int)sizeof(fp)) return send_err(req, "400 Bad Request", "long name");
    if (exists(fp)) return send_err(req, "409 Conflict", "exists");
    if (mkdir(fp, 0775) != 0) return send_err(req, "500 Internal Server Error", "mkdir failed");
    usb_mtp_file_added(fp);
    storage_fs_changed();
    return send_ok(req);
}

/* ------------------------------------------------------------------ Wi-Fi */

static esp_err_t h_wifi_scan(httpd_req_t *req)
{
    char *buf = malloc(4096);
    if (!buf) return httpd_resp_send_500(req);
    int n = wifi_mgr_scan_json(buf, 4096);
    if (n < 0) { free(buf); return send_err(req, "500 Internal Server Error", "scan failed"); }
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    esp_err_t r = httpd_resp_send(req, buf, n);
    free(buf);
    return r;
}

// POST /api/wifi, тело: ssid=...&pass=... (application/x-www-form-urlencoded)
static esp_err_t h_wifi_set(httpd_req_t *req)
{
    if (req->content_len > 400) return send_err(req, "400 Bad Request", "too long");
    char body[401] = { 0 };
    int got = 0;
    while (got < (int)req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n <= 0) return send_err(req, "400 Bad Request", "recv");
        got += n;
    }
    char ssid[100] = "", pass[200] = "";
    httpd_query_key_value(body, "ssid", ssid, sizeof(ssid));
    httpd_query_key_value(body, "pass", pass, sizeof(pass));
    url_decode(ssid);
    url_decode(pass);
    if (wifi_mgr_set_network(ssid, pass) != ESP_OK) return send_err(req, "400 Bad Request", "bad network");
    return send_ok(req);
}

static esp_err_t h_wifi_forget(httpd_req_t *req)
{
    send_ok(req);
    wifi_mgr_forget();
    return ESP_OK;
}

/* ------------------------------------------------------------------ прошивка */

static void reboot_cb(void *arg)
{
    // Перезапуск по просьбе пользователя: прошивка явно работает, закрепляем её, чтобы
    // перезапуск в первую минуту после обновления не откатил её на прошлую версию.
    esp_ota_mark_app_valid_cancel_rollback();
    esp_restart();
}

static void reboot_later(int ms)
{
    static esp_timer_handle_t t = NULL;
    if (!t) {
        const esp_timer_create_args_t a = { .callback = reboot_cb, .name = "reboot" };
        esp_timer_create(&a, &t);
    }
    esp_timer_start_once(t, (uint64_t)ms * 1000);
}

static void ota_progress(bool running, int pct)
{
    app_state_t *s = app_state_lock();
    s->ota_running = running;
    s->ota_percent = pct;
    app_state_unlock();
}

// POST /api/ota — тело запроса = файл cubix_paper.bin
static esp_err_t h_ota(httpd_req_t *req)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) return send_err(req, "500 Internal Server Error", "no ota partition");
    if (req->content_len < 1024 || req->content_len > part->size) return send_err(req, "400 Bad Request", "bad size");

    char *buf = io_buf_alloc();
    if (!buf) return send_err(req, "500 Internal Server Error", "no memory");

    esp_ota_handle_t h = 0;
    bool begun = false;
    const char *err = NULL;
    size_t left = req->content_len, done = 0;
    int timeouts = 0, have = 0;                 // have — сколько начала файла уже собрано до проверки
    ota_progress(true, 0);

    while (left > 0) {
        int n = httpd_req_recv(req, buf + have, (left < IO_BUF_SIZE ? left : IO_BUF_SIZE) - have);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) continue;
        if (n <= 0) { err = "receive failed"; break; }
        timeouts = 0;
        if (!begun) {
            // Проверяем, что это прошивка именно для этой платы (начало файла может прийти несколькими кусками)
            const size_t need = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
            have += n;
            if ((size_t)have < need && (size_t)have < left) continue;
            n = have;
            have = 0;
            if ((size_t)n < need) { err = "file too small"; break; }
            const esp_image_header_t *ih = (const esp_image_header_t *)buf;
            const esp_app_desc_t *nd = (const esp_app_desc_t *)(buf + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
            if (ih->magic != ESP_IMAGE_HEADER_MAGIC || ih->chip_id != ESP_CHIP_ID_ESP32S3) { err = "not an ESP32-S3 firmware"; break; }
            if (nd->magic_word != ESP_APP_DESC_MAGIC_WORD || strncmp(nd->project_name, "cubix_paper", sizeof(nd->project_name)) != 0) {
                err = "this file is not CubiX Paper firmware"; break;
            }
            ESP_LOGI(TAG, "Updating to version %s", nd->version);
            if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) { err = "ota begin failed"; break; }
            begun = true;
        }
        if (esp_ota_write(h, buf, n) != ESP_OK) { err = "flash write failed"; break; }
        left -= n;
        done += n;
        ota_progress(true, (int)(done * 100 / req->content_len));
    }
    free(buf);

    if (!err && esp_ota_end(h) != ESP_OK) err = "image check failed";
    else if (err && begun) esp_ota_abort(h);
    if (!err && esp_ota_set_boot_partition(part) != ESP_OK) err = "set boot failed";
    if (err) {
        ESP_LOGE(TAG, "OTA: %s", err);
        ota_progress(false, 0);
        return send_err(req, "400 Bad Request", err);
    }
    ESP_LOGI(TAG, "Firmware written, restarting");
    send_ok(req);
    reboot_later(1500);
    return ESP_OK;
}

// POST /api/sd/format?confirm=yes — отформатировать карту microSD в FAT32 (после перезапуска)
static esp_err_t h_sd_format(httpd_req_t *req)
{
    char v[8];
    if (!get_param(req, "confirm", v, sizeof(v)) || strcmp(v, "yes") != 0) return send_err(req, "400 Bad Request", "confirm");
    if (storage_request_sd_format() != ESP_OK) return send_err(req, "500 Internal Server Error", "nvs");
    health_log("microSD format requested from the web page");
    send_ok(req);
    reboot_later(1000);
    return ESP_OK;
}

// GET /api/log — подробный лог с момента запуска (то же, что по кабелю)
static esp_err_t h_log(httpd_req_t *req)
{
    const size_t max = 64 * 1024;
    char *buf = heap_caps_malloc(max, MALLOC_CAP_SPIRAM);
    if (!buf) return httpd_resp_send_500(req);
    size_t n = logbuf_copy(buf, max);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t r = httpd_resp_send(req, buf, n);
    free(buf);
    return r;
}

// GET /api/journal — журнал .cube/log.txt (прошлые запуски, сбои, ошибки)
static esp_err_t h_journal(httpd_req_t *req)
{
    char path[PATH_MAX_LEN];
    snprintf(path, sizeof(path), "%s/.cube/log.txt", storage_root());
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    FILE *f = fopen(path, "rb");
    if (!f) return httpd_resp_sendstr(req, health_journal_get() ? "(journal is empty)" : "(journal is off, turn it on in Settings, Device)");
    char *buf = malloc(4096);
    if (!buf) { fclose(f); return httpd_resp_send_500(req); }
    size_t n;
    esp_err_t r = ESP_OK;
    while (r == ESP_OK && (n = fread(buf, 1, 4096, f)) > 0) r = httpd_resp_send_chunk(req, buf, n);
    fclose(f);
    free(buf);
    if (r == ESP_OK) r = httpd_resp_send_chunk(req, NULL, 0);
    return r;
}

static esp_err_t h_reboot(httpd_req_t *req)
{
    send_ok(req);
    reboot_later(1000);
    return ESP_OK;
}



/* ------------------------------------------------------------------ USB-флешка */

static const char *usb_state_name(usb_state_t s)
{
    switch (s) {
    case USB_WAIT: return "wait";
    case USB_PC:   return "pc";
    case USB_CUBE: return "cube";
    case USB_MTP:  return "mtp";
    default:       return "off";
    }
}

// POST /api/usb?mode=flash|mtp|charge — сохранить настройку и перезагрузиться
static esp_err_t h_usb_mode(httpd_req_t *req)
{
    char v[12];
    if (!get_param(req, "mode", v, sizeof(v))) return send_err(req, "400 Bad Request", "mode");
    usb_mode_t m = !strcmp(v, "flash") ? USB_MODE_FLASH : !strcmp(v, "mtp") ? USB_MODE_MTP : USB_MODE_CHARGE;
    if (storage_set_usb_mode(m) != ESP_OK) return send_err(req, "500 Internal Server Error", "nvs");
    send_ok(req);
    reboot_later(1000);
    return ESP_OK;
}

// POST /api/usb/wsync?on=0|1 — файлы с Wi-Fi сразу на компьютере (переподключение, если USB спит)
static esp_err_t h_usb_wsync(httpd_req_t *req)
{
    char v[4];
    if (!get_param(req, "on", v, sizeof(v))) return send_err(req, "400 Bad Request", "on");
    usb_wsync_set(v[0] == '1');
    return send_ok(req);
}



// POST /api/wifi/ip?on=1&ip=&mask=&gw= | on=0 — постоянный адрес, с перезапуском
static esp_err_t h_wifi_ip(httpd_req_t *req)
{
    char v[4], ip[20] = "", mask[20] = "", gw[20] = "";
    if (!get_param(req, "on", v, sizeof(v))) return send_err(req, "400 Bad Request", "on");
    bool on = v[0] == '1';
    if (on) {
        get_param(req, "ip", ip, sizeof(ip));
        get_param(req, "mask", mask, sizeof(mask));
        get_param(req, "gw", gw, sizeof(gw));
    }
    if (wifi_mgr_set_static_ip(on, ip, mask, gw) != ESP_OK) return send_err(req, "400 Bad Request", "bad address");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true,\"reboot\":true}");
    reboot_later(1000);
    return ESP_OK;
}


// POST /api/usb/arec?on=0|1 — переподключаться самому, если кубик проспал пробуждение USB
static esp_err_t h_usb_arec(httpd_req_t *req)
{
    char v[4];
    if (!get_param(req, "on", v, sizeof(v))) return send_err(req, "400 Bad Request", "on");
    usb_arec_set(v[0] == '1');
    return send_ok(req);
}

// POST /api/usb/reconnect — переподключиться к компьютеру (как переткнуть кабель), режим «Телефон»
static esp_err_t h_usb_reconnect(httpd_req_t *req)
{
    if (!usb_mtp_active()) return send_err(req, "400 Bad Request", "USB is not in Phone mode");
    usb_mtp_reconnect();
    return send_ok(req);
}

// POST /api/usb/refresh — «Обновить»: забрать память у компьютера или вернуть её
static esp_err_t h_usb_refresh(httpd_req_t *req)
{
    usb_state_t s = storage_usb_toggle();
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "state", usb_state_name(s));
    return send_json(req, r);
}

// POST /api/night?on=0|1&min=<минуты от полуночи> — ночная перезагрузка
static esp_err_t h_night(httpd_req_t *req)
{
    char v[12];
    bool on; int min;
    health_night_get(&on, &min);
    if (get_param(req, "on", v, sizeof(v))) on = atoi(v) != 0;
    if (get_param(req, "min", v, sizeof(v))) min = atoi(v);
    health_night_set(on, min);
    return send_ok(req);
}









// POST /api/journal?on=0|1 — журнал на карте (выключение удаляет его и служебную папку)
static esp_err_t h_journal_set(httpd_req_t *req)
{
    char v[4];
    if (!get_param(req, "on", v, sizeof(v))) return send_err(req, "400 Bad Request", "on");
    health_journal_set(v[0] == '1');
    return send_ok(req);
}

// POST /api/recent?s=<0|5|10|15|30|60> — сколько секунд показывать «Just received»
static esp_err_t h_recent(httpd_req_t *req)
{
    char v[8];
    if (!get_param(req, "s", v, sizeof(v)) || !recent_keep_ok(atoi(v))) return send_err(req, "400 Bad Request", "bad value");
    s_recent_keep = atoi(v);
    nvs_handle_t h;
    if (nvs_open("web", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "recent", (uint8_t)s_recent_keep);
        nvs_commit(h);
        nvs_close(h);
    }
    return send_ok(req);
}

/* ------------------------------------------------------------------ буфер обмена */

#define CLIP_NAME "Clipboard.txt"
#define CLIP_DOCX "Clipboard.docx"
#define CLIP_MAX  (64 * 1024)
#define DOCX_MAX  (1024 * 1024)         // больше — это уже не буфер обмена

// Формат файла буфера обмена: 0 — TXT, 1 — Word (DOCX). NVS web/clipfmt
static int s_clip_fmt = -1;
static int clip_fmt(void)
{
    if (s_clip_fmt < 0) {
        s_clip_fmt = 0;
        nvs_handle_t h; uint8_t v;
        if (nvs_open("web", NVS_READONLY, &h) == ESP_OK) {
            if (nvs_get_u8(h, "clipfmt", &v) == ESP_OK && v <= 1) s_clip_fmt = v;
            nvs_close(h);
        }
    }
    return s_clip_fmt;
}

// POST /api/clipfmt?f=txt|docx
static esp_err_t h_clipfmt(httpd_req_t *req)
{
    char v[8];
    if (!get_param(req, "f", v, sizeof(v))) return send_err(req, "400 Bad Request", "f");
    s_clip_fmt = strcmp(v, "docx") == 0 ? 1 : 0;
    nvs_handle_t h;
    if (nvs_open("web", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "clipfmt", (uint8_t)s_clip_fmt);
        nvs_commit(h);
        nvs_close(h);
    }
    return send_ok(req);
}

// ---- Простейший Word-файл: ZIP без сжатия, текст по строкам в абзацы
static uint32_t crc32_buf(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

static void put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

typedef struct { const char *name; const uint8_t *data; size_t len; uint32_t crc, off; } zent_t;

static const char DOCX_TYPES[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
    "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
    "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
    "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
    "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
    "</Types>";
static const char DOCX_RELS[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
    "</Relationships>";
static const char DOCX_DOC_RELS[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
    "</Relationships>";
// Без своих стилей Word добавляет после каждой строки отступ 10 пт и интервал 1,15
static const char DOCX_STYLES[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:docDefaults>"
    "<w:rPrDefault><w:rPr><w:rFonts w:ascii=\"Calibri\" w:eastAsia=\"Calibri\" w:hAnsi=\"Calibri\" w:cs=\"Calibri\"/>"
    "<w:sz w:val=\"22\"/><w:szCs w:val=\"22\"/></w:rPr></w:rPrDefault>"
    "<w:pPrDefault><w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"240\" w:lineRule=\"auto\"/></w:pPr></w:pPrDefault></w:docDefaults>"
    "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/><w:qFormat/>"
    "<w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"240\" w:lineRule=\"auto\"/></w:pPr></w:style></w:styles>";

// Собирает DOCX в PSRAM. Возвращает буфер (free) и длину в *out_len, или NULL.
static uint8_t *docx_build(const char *txt, size_t n, size_t *out_len)
{
    static const char head[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body>";
    static const char tail[] = "</w:body></w:document>";
    static const char p_on[] = "<w:p><w:r><w:t xml:space=\"preserve\">";
    static const char p_off[] = "</w:t></w:r></w:p>";
    size_t cap = n * 6 + (n + 1) * (sizeof(p_on) + sizeof(p_off) + 16) + sizeof(head) + sizeof(tail);
    char *doc = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!doc) return NULL;
    size_t d = 0;
#define DPUT(str) do { size_t l_ = strlen(str); memcpy(doc + d, str, l_); d += l_; } while (0)
    DPUT(head);
    DPUT(p_on);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = txt[i];
        if (c == '\r') { if (i + 1 < n && txt[i + 1] == '\n') continue; c = '\n'; }
        if (c == '\n') { DPUT(p_off); DPUT(p_on); }
        else if (c == '\t') DPUT("</w:t><w:tab/><w:t xml:space=\"preserve\">");
        else if (c == '&') DPUT("&amp;");
        else if (c == '<') DPUT("&lt;");
        else if (c == '>') DPUT("&gt;");
        else if (c < 0x20) continue;
        else doc[d++] = c;
    }
    DPUT(p_off);
    DPUT(tail);
#undef DPUT

    zent_t e[] = {
        { "[Content_Types].xml", (const uint8_t *)DOCX_TYPES, sizeof(DOCX_TYPES) - 1 },
        { "_rels/.rels",         (const uint8_t *)DOCX_RELS,  sizeof(DOCX_RELS) - 1 },
        { "word/document.xml",   (const uint8_t *)doc,        d },
        { "word/_rels/document.xml.rels", (const uint8_t *)DOCX_DOC_RELS, sizeof(DOCX_DOC_RELS) - 1 },
        { "word/styles.xml",     (const uint8_t *)DOCX_STYLES, sizeof(DOCX_STYLES) - 1 },
    };
    const int parts = sizeof(e) / sizeof(e[0]);
    size_t total = 22;
    for (int i = 0; i < parts; i++) total += 30 + 46 + 2 * strlen(e[i].name) + e[i].len;
    uint8_t *z = heap_caps_malloc(total, MALLOC_CAP_SPIRAM);
    if (!z) { free(doc); return NULL; }

    // время файла для ZIP (DOS)
    uint16_t dtime = 0, ddate = (1 << 5) | 1;
    time_t now = time(NULL);
    struct tm tm;
    if (now > 1700000000 && localtime_r(&now, &tm)) {
        dtime = (tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec / 2);
        ddate = ((tm.tm_year - 80) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday;
    }
    size_t o = 0;
    for (int i = 0; i < parts; i++) {
        size_t nl = strlen(e[i].name);
        e[i].crc = crc32_buf(e[i].data, e[i].len);
        e[i].off = o;
        uint8_t *h = z + o;
        memset(h, 0, 30);
        put32(h, 0x04034b50); put16(h + 4, 20); put16(h + 6, 0x0800); put16(h + 8, 0);
        put16(h + 10, dtime); put16(h + 12, ddate);
        put32(h + 14, e[i].crc); put32(h + 18, e[i].len); put32(h + 22, e[i].len);
        put16(h + 26, nl); put16(h + 28, 0);
        memcpy(h + 30, e[i].name, nl);
        memcpy(h + 30 + nl, e[i].data, e[i].len);
        o += 30 + nl + e[i].len;
    }
    size_t cd = o;
    for (int i = 0; i < parts; i++) {
        size_t nl = strlen(e[i].name);
        uint8_t *h = z + o;
        memset(h, 0, 46);
        put32(h, 0x02014b50); put16(h + 4, 20); put16(h + 6, 20); put16(h + 8, 0x0800); put16(h + 10, 0);
        put16(h + 12, dtime); put16(h + 14, ddate);
        put32(h + 16, e[i].crc); put32(h + 20, e[i].len); put32(h + 24, e[i].len);
        put16(h + 28, nl);
        put32(h + 42, e[i].off);
        memcpy(h + 46, e[i].name, nl);
        o += 46 + nl;
    }
    uint8_t *h = z + o;
    memset(h, 0, 22);
    put32(h, 0x06054b50); put16(h + 8, parts); put16(h + 10, parts);
    put32(h + 12, o - cd); put32(h + 16, cd);
    o += 22;
    free(doc);
    *out_len = o;
    return z;
}

static uint16_t get16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | (uint32_t)get16(p + 2) << 16; }

// word/document.xml из DOCX (наш — без сжатия, сохранённый в Word — сжатый). Буфер в PSRAM (free) или NULL.
static char *docx_xml(const uint8_t *z, size_t n, size_t *len)
{
    static const char want[] = "word/document.xml";
    if (n < 22) return NULL;
    size_t e = n - 22;                                       // конец оглавления ZIP ищем с хвоста
    while (e > 0 && get32(z + e) != 0x06054b50) e--;
    if (get32(z + e) != 0x06054b50) return NULL;
    size_t o = get32(z + e + 16);
    for (int left = get16(z + e + 10); left > 0 && o < n && n - o >= 46 && get32(z + o) == 0x02014b50; left--) {
        const uint8_t *h = z + o;
        size_t nl = get16(h + 28), packed = get32(h + 20), size = get32(h + 24), at = get32(h + 42);
        if (n - o - 46 < nl) return NULL;
        o += 46 + nl + get16(h + 30) + get16(h + 32);
        if (nl != sizeof(want) - 1 || memcmp(h + 46, want, nl) != 0) continue;
        int method = get16(h + 10);
        if (at >= n || n - at < 30 || size > DOCX_MAX) return NULL;
        at += 30 + get16(z + at + 26) + get16(z + at + 28);
        if (at > n || packed > n - at || (method != 0 && method != 8) || (method == 0 && packed < size)) return NULL;
        char *x = heap_caps_malloc(size + 1, MALLOC_CAP_SPIRAM);
        if (!x) return NULL;
        bool ok = true;
        if (method == 0) memcpy(x, z + at, size);
        else {
            tinfl_decompressor *t = heap_caps_malloc(sizeof(*t), MALLOC_CAP_SPIRAM);
            size_t in = packed, out = size;
            ok = t != NULL;
            if (ok) {
                tinfl_init(t);
                ok = tinfl_decompress(t, z + at, &in, (mz_uint8 *)x, (mz_uint8 *)x, &out,
                                      TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF) == TINFL_STATUS_DONE && out == size;
            }
            free(t);
        }
        if (!ok) { free(x); return NULL; }
        x[size] = 0;
        *len = size;
        return x;
    }
    return NULL;
}

// Текст из document.xml: абзацы — строками. Пишет поверх самого XML (текст всегда короче). Возвращает длину.
static size_t docx_text(char *x)
{
    static const struct { const char *s; char c; } ent[] = { { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&apos;", '\'' } };
    size_t d = 0;
    bool text = false;
    for (const char *p = x; *p; ) {
        if (*p == '<') {
            const char *q = strchr(p, '>');
            if (!q) break;
            bool empty = q[-1] == '/';
            if (!strncmp(p, "<w:t>", 5) || !strncmp(p, "<w:t ", 5)) text = !empty;
            else if (!strncmp(p, "</w:t>", 6)) text = false;
            else if (!strncmp(p, "</w:p>", 6) || !strncmp(p, "<w:br/", 6) || !strncmp(p, "<w:br ", 6)) x[d++] = '\n';
            else if (!strncmp(p, "<w:tab/", 7)) x[d++] = '\t';
            p = q + 1;
            continue;
        }
        size_t step = 1;
        char c = *p;
        if (c == '&')
            for (size_t i = 0; i < sizeof(ent) / sizeof(ent[0]); i++)
                if (!strncmp(p, ent[i].s, strlen(ent[i].s))) { c = ent[i].c; step = strlen(ent[i].s); break; }
        p += step;
        if (text) x[d++] = c;
    }
    if (d && x[d - 1] == '\n') d--;                          // последний абзац — без пустой строки
    return d;
}

// Записать во временный файл и подменить (при сбое старый не пропадёт)
static bool write_replace(const char *path, const void *data, size_t len)
{
    char tmp[PATH_MAX_LEN];
    snprintf(tmp, sizeof(tmp), "%s/.clip.part", storage_root());
    FILE *f = fopen(tmp, "wb");
    bool ok = f && fwrite(data, 1, len, f) == len;
    if (f) fclose(f);
    if (ok) { remove(path); ok = rename(tmp, path) == 0; }
    if (!ok) remove(tmp);
    return ok;
}

// GET /api/clip — текст из файла «Буфер обмена.txt» (его можно поменять и с компьютера)
static esp_err_t h_clip_get(httpd_req_t *req)
{
    char path[PATH_MAX_LEN];
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    bool docx = clip_fmt() == 1;
    FILE *f = full_path(docx ? CLIP_DOCX : CLIP_NAME, path, sizeof(path)) ? fopen(path, "rb") : NULL;
    if (!f) {                                                // формат только что сменили
        docx = !docx;
        f = full_path(docx ? CLIP_DOCX : CLIP_NAME, path, sizeof(path)) ? fopen(path, "rb") : NULL;
    }
    if (!f) return httpd_resp_sendstr(req, "");
    size_t cap = CLIP_MAX;
    struct stat fs;
    if (docx) cap = stat(path, &fs) == 0 && fs.st_size <= DOCX_MAX ? fs.st_size : 0;
    if (!cap) { fclose(f); return httpd_resp_sendstr(req, ""); }
    char *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    size_t n = buf ? fread(buf, 1, cap, f) : 0;
    fclose(f);
    if (!buf) return httpd_resp_send_500(req);
    if (docx) {
        size_t xl = 0;
        char *x = docx_xml((const uint8_t *)buf, n, &xl);
        free(buf);
        if (!x) return httpd_resp_sendstr(req, "");
        n = docx_text(x);
        buf = x;
    }
    esp_err_t r = httpd_resp_send(req, buf, n);
    free(buf);
    return r;
}

// POST /api/clip — тело запроса (UTF-8) целиком перезаписывает «Буфер обмена.txt»
static esp_err_t h_clip_set(httpd_req_t *req)
{
    if (req->content_len > CLIP_MAX) return send_err(req, "413 Payload Too Large", "too big");
    bool docx = clip_fmt() == 1;
    char path[PATH_MAX_LEN], other[PATH_MAX_LEN];
    if (!full_path(docx ? CLIP_DOCX : CLIP_NAME, path, sizeof(path)) ||
        !full_path(docx ? CLIP_NAME : CLIP_DOCX, other, sizeof(other))) return send_err(req, "400 Bad Request", "bad path");
    char *buf = heap_caps_malloc(req->content_len + 1, MALLOC_CAP_SPIRAM);
    if (!buf) return httpd_resp_send_500(req);
    size_t got = 0;
    int timeouts = 0;
    while (got < req->content_len) {
        int r = httpd_req_recv(req, buf + got, req->content_len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) continue;   // телефон пропал — не ждём вечно
        if (r <= 0) { free(buf); return ESP_FAIL; }
        timeouts = 0;
        got += r;
    }
    bool ok;
    if (docx) {
        size_t zl = 0;
        uint8_t *z = docx_build(buf, got, &zl);
        ok = z && write_replace(path, z, zl);
        free(z);
    } else {
        ok = write_replace(path, buf, got);
    }
    free(buf);
    if (!ok) return send_err(req, "500 Internal Server Error", "write");
    // файл другого формата больше не нужен — один буфер обмена, без путаницы
    struct stat so;
    if (stat(other, &so) == 0 && remove(other) == 0) usb_mtp_file_removed(other);
    usb_mtp_file_changed(path);
    storage_fs_changed();
    if (got) ui_file_received();                // очистка (пустой текст) — без галочки
    return send_ok(req);
}

// POST /api/paper?inv=&rot=0..3&face=0..3&tmp=&led=&snd=&nsf=&vol=&quiet=&qf=&qt=&toff= — вид экрана, сигналы, поправка температуры (любой набор)
static esp_err_t h_paper(httpd_req_t *req)
{
    char v[AUDIO_NAME_MAX];
    cfg_t c;
    cfg_get(&c);
    if (get_param(req, "inv", v, sizeof(v))) c.inv = v[0] == '1';
    if (get_param(req, "rot", v, sizeof(v))) c.rot = atoi(v);
    if (get_param(req, "face", v, sizeof(v))) c.face = atoi(v);
    if (get_param(req, "tmp", v, sizeof(v))) c.tmp = v[0] == '1';
    if (get_param(req, "led", v, sizeof(v))) c.led = v[0] == '1';
    if (get_param(req, "snd", v, sizeof(v))) c.snd = v[0] == '1';
    if (get_param(req, "nsf", v, sizeof(v))) strlcpy(c.nsf, v, sizeof(c.nsf));
    if (get_param(req, "vol", v, sizeof(v))) c.vol = atoi(v);
    if (get_param(req, "quiet", v, sizeof(v))) c.quiet = v[0] == '1';
    if (get_param(req, "qf", v, sizeof(v))) c.qf = atoi(v);
    if (get_param(req, "qt", v, sizeof(v))) c.qt = atoi(v);
    bool ok = cfg_set(&c);
    if (ok && get_param(req, "toff", v, sizeof(v))) ok = shtc3_trim_set(atoi(v));
    return ok ? send_ok(req) : send_err(req, "400 Bad Request", "bad value");
}

// POST /api/sound?f=Io|Rhea|Tethys| — проба звука
static esp_err_t h_sound(httpd_req_t *req)
{
    char v[AUDIO_NAME_MAX];
    get_param(req, "f", v, sizeof(v));
    return ui_test_sound(v) ? send_ok(req) : send_err(req, "400 Bad Request", "bad sound name");
}

// POST /api/sync?on=0|1&iv=<мин>&host=<адрес кубика>&now=1 — синхронизация с кубиком (любой набор)
static esp_err_t h_sync(httpd_req_t *req)
{
    char v[SYNC_HOST_MAX];
    sync_info_t y;
    sync_get(&y);
    if (get_param(req, "on", v, sizeof(v))) y.on = v[0] == '1';
    if (get_param(req, "iv", v, sizeof(v))) y.iv = atoi(v);
    bool host = get_param(req, "host", v, sizeof(v));
    if (!sync_set(y.on, y.iv, host ? v : NULL)) return send_err(req, "400 Bad Request", "bad value");
    if (get_param(req, "now", v, sizeof(v))) sync_now();
    return send_ok(req);
}

// POST /api/eta?port=&eta=2026-12-28T06:00&on=&only=&slp=&iv=15|30|60&pil=0..2&ports=A|B|C — табло ETA (любой набор)
static bool eta_param(void *ctx, const char *key, char *out, size_t size) { return get_param(ctx, key, out, size); }
static esp_err_t h_eta(httpd_req_t *req)
{
    if (!eta_apply(eta_param, req)) return send_err(req, "400 Bad Request", "bad value");
    sync_check();                        // сразу отдать кубику
    return send_ok(req);
}

// Файловые запросы работают, только пока память у платы
typedef esp_err_t (*handler_fn)(httpd_req_t *req);
static esp_err_t guarded(httpd_req_t *req, handler_fn fn)
{
    if (!storage_acquire()) return send_err(req, "503 Service Unavailable", "usb");
    esp_err_t r = fn(req);
    storage_release();
    return r;
}
static esp_err_t g_list(httpd_req_t *req)   { return guarded(req, h_list); }
static esp_err_t g_file(httpd_req_t *req)   { return guarded(req, h_file); }
static esp_err_t g_upload(httpd_req_t *req) { return guarded(req, h_upload); }
static esp_err_t g_delete(httpd_req_t *req) { return guarded(req, h_delete); }
static esp_err_t g_clear(httpd_req_t *req)  { return guarded(req, h_clear); }
static esp_err_t g_rename(httpd_req_t *req) { return guarded(req, h_rename); }
static esp_err_t g_mkdir(httpd_req_t *req)  { return guarded(req, h_mkdir); }
static esp_err_t g_clip_get(httpd_req_t *req) { return guarded(req, h_clip_get); }
static esp_err_t g_journal(httpd_req_t *req) { return guarded(req, h_journal); }
static esp_err_t g_clip_set(httpd_req_t *req) { return guarded(req, h_clip_set); }

/* ------------------------------------------------------------------ портал */

// Телефоны при подключении к точке доступа проверяют интернет по своим адресам.
// Отправляем их на главную страницу — так страница настройки открывается сама.
static esp_err_t h_not_found(httpd_req_t *req, httpd_err_code_t code)
{
    app_state_t st;
    app_state_get(&st);
    if (st.mode == NET_SETUP_AP && strncmp(req->uri, "/api/", 5) != 0) {
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_send(req, NULL, 0);
        return ESP_OK;
    }
    httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
    return ESP_FAIL;
}

/* ------------------------------------------------------------------ запуск */

esp_err_t web_server_start(void)
{
    s_recent_lock = xSemaphoreCreateMutex();
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 44;
    cfg.stack_size = 10240;
    cfg.max_open_sockets = 10;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 15;
    cfg.send_wait_timeout = 15;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK) return err;

    const httpd_uri_t uris[] = {
        { .uri = "/",                .method = HTTP_GET,  .handler = h_index },
        { .uri = "/index.html",      .method = HTTP_GET,  .handler = h_index },
        { .uri = "/apple-touch-icon.png", .method = HTTP_GET, .handler = h_touch_icon },
        { .uri = "/favicon.ico",     .method = HTTP_GET,  .handler = h_favicon },
        { .uri = "/api/status",      .method = HTTP_GET,  .handler = h_status },
        { .uri = "/api/list",        .method = HTTP_GET,  .handler = g_list },
        { .uri = "/api/file",        .method = HTTP_GET,  .handler = g_file },
        { .uri = "/api/upload",      .method = HTTP_POST, .handler = g_upload },
        { .uri = "/api/delete",      .method = HTTP_POST, .handler = g_delete },
        { .uri = "/api/clear",       .method = HTTP_POST, .handler = g_clear },
        { .uri = "/api/journal",     .method = HTTP_POST, .handler = h_journal_set },
        { .uri = "/api/rename",      .method = HTTP_POST, .handler = g_rename },
        { .uri = "/api/mkdir",       .method = HTTP_POST, .handler = g_mkdir },
        { .uri = "/api/wifi/scan",   .method = HTTP_GET,  .handler = h_wifi_scan },
        { .uri = "/api/wifi",        .method = HTTP_POST, .handler = h_wifi_set },
        { .uri = "/api/wifi/forget", .method = HTTP_POST, .handler = h_wifi_forget },
        { .uri = "/api/ota",         .method = HTTP_POST, .handler = h_ota },
        { .uri = "/api/night",       .method = HTTP_POST, .handler = h_night },
        { .uri = "/api/recent",      .method = HTTP_POST, .handler = h_recent },
        { .uri = "/api/clipfmt",     .method = HTTP_POST, .handler = h_clipfmt },
        { .uri = "/api/clip",        .method = HTTP_GET,  .handler = g_clip_get },
        { .uri = "/api/clip",        .method = HTTP_POST, .handler = g_clip_set },
        { .uri = "/api/time",        .method = HTTP_POST, .handler = h_time },
        { .uri = "/api/usb",         .method = HTTP_POST, .handler = h_usb_mode },
        { .uri = "/api/usb/refresh", .method = HTTP_POST, .handler = h_usb_refresh },
        { .uri = "/api/usb/wsync",   .method = HTTP_POST, .handler = h_usb_wsync },
        { .uri = "/api/usb/arec",    .method = HTTP_POST, .handler = h_usb_arec },
        { .uri = "/api/wifi/ip",     .method = HTTP_POST, .handler = h_wifi_ip },
        { .uri = "/api/usb/reconnect", .method = HTTP_POST, .handler = h_usb_reconnect },
        { .uri = "/api/paper",       .method = HTTP_POST, .handler = h_paper },
        { .uri = "/api/sound",       .method = HTTP_POST, .handler = h_sound },
        { .uri = "/api/sync",        .method = HTTP_POST, .handler = h_sync },
        { .uri = "/api/eta",         .method = HTTP_POST, .handler = h_eta },
        { .uri = "/api/reboot",      .method = HTTP_POST, .handler = h_reboot },
        { .uri = "/api/log",         .method = HTTP_GET,  .handler = h_log },
        { .uri = "/api/journal",     .method = HTTP_GET,  .handler = g_journal },
        { .uri = "/api/sd/format",   .method = HTTP_POST, .handler = h_sd_format },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) httpd_register_uri_handler(s_server, &uris[i]);
    httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND, h_not_found);
    ESP_LOGI(TAG, "Web server started");
    return ESP_OK;
}
