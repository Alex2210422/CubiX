#include "peer.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "app_state.h"
#include "clock.h"
#include "eta.h"
#include "storage.h"
#include "web_server.h"

#define LOST_MS   35000          // столько молчания — «не на связи»
#define REL_MAX   240
#define DEPTH_MAX 8
#define OUT_SIZE  2048

static struct {
    bool on;
    uint16_t iv;                 // минуты между проверками, 0 — сразу после изменений
    uint32_t srev;               // номер последнего изменения настроек: у кого больше, тот и прав
    uint32_t clr;                // сколько раз с запуска карту очищали кнопкой Clear (плата помнит, какую уже повторила)
    uint32_t clr_ms;             // когда очищали
    bool now;                    // «Sync now»: плата заберёт со следующей отметкой
    uint32_t seen_ms;            // 0 — ещё не было
    char ip[16], ver[16], st[12];
    int nap, bat;                // плата спит и отмечается раз в столько минут (0 — не спит), её аккумулятор, мВ
    int pct, up, rate, left;     // заряд, %; секунд после зарядки; расход, 0,1 % в сутки; на сколько хватит, 0,1 суток
    int64_t last;                // когда последний раз сверяли файлы (UTC)
    int n;                       // сколько файлов скопировали тогда
} s;                             // меняется только из задачи веб-сервера

void peer_init(void)
{
    nvs_handle_t h;
    if (nvs_open("peer", NVS_READONLY, &h) != ESP_OK) return;
    uint8_t on = 0;
    nvs_get_u8(h, "on", &on);
    nvs_get_u16(h, "iv", &s.iv);
    nvs_get_u32(h, "srev", &s.srev);
    nvs_close(h);
    s.on = on;
}

static void save(void)
{
    nvs_handle_t h;
    if (nvs_open("peer", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "on", s.on);
    nvs_set_u16(h, "iv", s.iv);
    nvs_set_u32(h, "srev", s.srev);
    nvs_commit(h);
    nvs_close(h);
}

static void settings_json(cJSON *o)
{
    cJSON_AddBoolToObject(o, "on", s.on);
    cJSON_AddNumberToObject(o, "iv", s.iv);
}

void peer_status(cJSON *root)
{
    cJSON *o = cJSON_AddObjectToObject(root, "peer");
    uint32_t age = app_millis() - s.seen_ms;
    settings_json(o);
    cJSON_AddBoolToObject(o, "conn", s.seen_ms && age < LOST_MS);
    cJSON_AddNumberToObject(o, "seen", s.seen_ms ? (double)(age / 1000) : -1);
    cJSON_AddNumberToObject(o, "nap", s.nap);
    cJSON *b = cJSON_AddObjectToObject(o, "bat");
    cJSON_AddNumberToObject(b, "mv", s.bat);
    cJSON_AddNumberToObject(b, "pct", s.pct);
    cJSON_AddNumberToObject(b, "up", s.up);
    cJSON_AddNumberToObject(b, "rate", s.rate);
    cJSON_AddNumberToObject(b, "left", s.left);
    cJSON_AddStringToObject(o, "ip", s.ip);
    cJSON_AddStringToObject(o, "ver", s.ver);
    cJSON_AddStringToObject(o, "st", s.st);
    cJSON_AddNumberToObject(o, "last", (double)s.last);
    cJSON_AddNumberToObject(o, "n", s.n);
}

static void seen(void) { uint32_t t = app_millis(); s.seen_ms = t ? t : 1; }

// Только буквы, цифры и точки: эти строки показывает страница
static void take(httpd_req_t *req, const char *key, char *out, size_t size)
{
    char v[32];
    if (!web_param(req, key, v, sizeof(v)) || strlen(v) >= size) return;
    if (strspn(v, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-") == strlen(v)) strcpy(out, v);
}

esp_err_t peer_h_ping(httpd_req_t *req)
{
    char v[24];
    take(req, "ip", s.ip, sizeof(s.ip));
    take(req, "ver", s.ver, sizeof(s.ver));
    s.st[0] = 0;
    take(req, "st", s.st, sizeof(s.st));
    if (web_param(req, "last", v, sizeof(v))) s.last = strtoll(v, NULL, 10);
    if (web_param(req, "n", v, sizeof(v))) s.n = atoi(v);
    static const struct { const char *key; int *to; } NUM[] = {
        { "slp", &s.nap }, { "bat", &s.bat }, { "pct", &s.pct }, { "up", &s.up }, { "rate", &s.rate }, { "left", &s.left } };
    for (int i = 0; i < 6; i++) *NUM[i].to = web_param(req, NUM[i].key, v, sizeof(v)) ? atoi(v) : 0;
    if (web_param(req, "srev", v, sizeof(v))) {
        uint32_t r = strtoul(v, NULL, 10);
        char on[4], iv[8];
        if ((int32_t)(r - s.srev) > 0 && web_param(req, "on", on, sizeof(on)) && web_param(req, "iv", iv, sizeof(iv))) {
            s.srev = r;                      // на плате настройку поменяли позже
            s.on = on[0] == '1';
            s.iv = atoi(iv);
            save();
        }
    }
    seen();
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "name", "CubiX");
    cJSON_AddStringToObject(r, "ver", esp_app_get_description()->version);
    cJSON_AddNumberToObject(r, "fsRev", storage_fs_rev());
    cJSON_AddNumberToObject(r, "srev", s.srev);
    cJSON_AddNumberToObject(r, "clr", s.clr);
    cJSON_AddNumberToObject(r, "clrAge", s.clr ? (double)((app_millis() - s.clr_ms) / 1000) : -1);
    cJSON_AddNumberToObject(r, "vol", storage_volume_id());
    struct tm tm;
    if (clock_local(&tm)) {                  // у платы без батареи часы сбиваются: берёт время здесь
        cJSON_AddNumberToObject(r, "time", (double)time(NULL));
        cJSON_AddNumberToObject(r, "tz", clock_tz_min());
    }
    settings_json(r);
    eta_json(r);
    cJSON_AddBoolToObject(r, "now", s.now);
    s.now = false;
    return web_send_json(req, r);
}

static bool eta_param(void *ctx, const char *key, char *out, size_t size) { return web_param(ctx, key, out, size); }

// POST /api/eta?port=&eta=2026-12-28T06:00&on=&only=&slp=&iv=15|30|60&sty=0..2&pil=&ports=A|B|C (любой набор)
esp_err_t peer_h_eta(httpd_req_t *req)
{
    return eta_apply(eta_param, req) ? web_send_ok(req) : web_send_err(req, "400 Bad Request", "bad value");
}

void peer_cleared(void)
{
    if (!s.on) return;           // без синхронизации каждая плата сама по себе
    s.clr++;
    s.clr_ms = app_millis();
}

esp_err_t peer_h_set(httpd_req_t *req)
{
    char v[8];
    bool on = s.on;
    int iv = s.iv;
    if (web_param(req, "on", v, sizeof(v))) on = v[0] == '1';
    if (web_param(req, "iv", v, sizeof(v))) iv = atoi(v);
    if (iv < 0 || iv > 24 * 60) return web_send_err(req, "400 Bad Request", "bad value");
    if (on != s.on || iv != s.iv) {
        s.on = on;
        s.iv = iv;
        s.srev++;
        save();
    }
    if (web_param(req, "now", v, sizeof(v))) s.now = true;
    return web_send_ok(req);
}

/* ------------------------------------------------------------------ список файлов */

typedef struct {
    httpd_req_t *req;
    size_t root;                 // длина корня в path
    size_t n;                    // сколько набрано в out
    char path[REL_MAX + 32];
    char line[REL_MAX + 48];     // не на стеке: папки обходим рекурсией
    char out[OUT_SIZE];
} tree_t;

static bool put(tree_t *t, const char *line, int len)
{
    if (t->n + len > sizeof(t->out)) {
        if (httpd_resp_send_chunk(t->req, t->out, t->n) != ESP_OK) return false;
        t->n = 0;
    }
    memcpy(t->out + t->n, line, len);
    t->n += len;
    return true;
}

static bool walk(tree_t *t, int depth)
{
    DIR *d = opendir(t->path);
    if (!d) return false;
    bool ok = true;
    size_t len = strlen(t->path);
    struct dirent *e;
    while (ok && (errno = 0, e = readdir(d)) != NULL) {
        // служебное (точка в начале) и системные папки Windows — не для синхронизации
        if (e->d_name[0] == '.' || !strcasecmp(e->d_name, "System Volume Information") || !strcasecmp(e->d_name, "$RECYCLE.BIN")) continue;
        if (len + strlen(e->d_name) - t->root > REL_MAX) continue;
        sprintf(t->path + len, "/%s", e->d_name);
        struct stat st;
        if (stat(t->path, &st) != 0) ok = false;       // карта не читается: неполный список приняли бы за удаление файлов
        else {
            if (S_ISDIR(st.st_mode)) {
                if (depth < DEPTH_MAX) ok = walk(t, depth + 1);
            } else {
                int n = snprintf(t->line, sizeof(t->line), "%lu\t%lld\t%s\n", (unsigned long)st.st_size, (long long)st.st_mtime, t->path + t->root + 1);
                ok = put(t, t->line, n);
            }
        }
        t->path[len] = 0;
    }
    if (errno) ok = false;
    closedir(d);
    return ok;
}

// Строки «размер \t время \t путь», в конце «#end». Уходит кусками по 2 КБ: внутренняя память почти не нужна
esp_err_t peer_h_tree(httpd_req_t *req)
{
    seen();
    app_state_t st;
    app_state_get(&st);
    if (!st.storage_sd) return web_send_err(req, "409 Conflict", "no card");
    tree_t *t = heap_caps_malloc_prefer(sizeof(tree_t), 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_8BIT);
    if (!t) return httpd_resp_send_500(req);
    t->req = req;
    t->n = 0;
    strlcpy(t->path, storage_root(), sizeof(t->path));
    t->root = strlen(t->path);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    bool ok = walk(t, 1) && put(t, "#end\n", 5) && httpd_resp_send_chunk(req, t->out, t->n) == ESP_OK &&
              httpd_resp_send_chunk(req, NULL, 0) == ESP_OK;
    free(t);
    return ok ? ESP_OK : ESP_FAIL;           // без «#end» плата поймёт, что список неполный
}
