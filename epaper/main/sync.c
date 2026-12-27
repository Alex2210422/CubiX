#include "sync.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "mdns.h"
#include "nvs.h"
#include "app_state.h"
#include "clock.h"
#include "eta.h"
#include "bat.h"
#include "storage.h"
#include "usb_mtp.h"
#include "web_server.h"

static const char *TAG = "sync";
#define NS             "sync"
#define PING_MS        10000                // столько между отметками у кубика
#define LOST_MS        35000                // столько молчания — «не на связи»
#define SETTLE_MS      8000                 // файлы не меняются столько — можно сверять (копия с компьютера закончилась)
#define FULL_MS        (10 * 60 * 1000)     // «сразу после изменений»: на всякий случай и раз в 10 минут
#define RETRY_MS       30000
#define WIPE_NOW_S     60                   // очистка такой давности — стираем на второй плате вообще всё
#define FILES_MAX      5000
#define DEPTH_MAX      8
#define REL_MAX        240
#define IO_SIZE        (16 * 1024)
#define INDEX_FILE     ".sync.txt"           // в storage_private(): на карте ничего служебного
#define PART_FILE      ".sync.part"          // файл, который сейчас копируется, — на карте, пока не готов
#define SPACE_RESERVE  (1024 * 1024)

typedef struct {
    char *path;                             // относительно корня карты
    uint32_t size;
    int64_t mt;
} ent_t;

typedef struct { ent_t *e; int n, cap; } list_t;

// Какими оба файла были после последнего копирования: по этой записи видно, на какой стороне файл изменили или удалили
typedef struct {
    char *path;
    uint32_t cs, ps;                        // размер на кубике и здесь
    int64_t ct, pt;                         // время изменения там и тут
} base_t;

typedef struct { base_t *b; int n, cap; } index_t;

static struct {
    bool on;
    int iv;
    uint32_t srev;                          // номер последнего изменения общих настроек: у кого больше, тот и прав
    char host[SYNC_HOST_MAX];
} s_cfg = { .iv = 0 };
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_task;
static char s_ip[SYNC_HOST_MAX], s_ver[32];
static volatile uint32_t s_seen_ms;
static volatile bool s_now;                 // «Sync now»
static volatile int64_t s_last;
static const char *volatile s_state = "";
static volatile int s_copied;
static volatile bool s_wipe;                // здесь нажали Clear — стереть на кубике всё, не только сверенное
static volatile uint32_t s_wipe_ms;         // когда нажали
static bool s_clr_now;                      // на кубике очистили только что
static uint32_t s_clr, s_clr_done;          // очистки на кубике: сколько было и какую уже повторили
static uint32_t s_cube_vol;                 // том карты кубика; 0 — прошивка кубика старая, удаления не переносим
static bool s_new_api;                      // кубик понимает /api/peer
static uint32_t s_cube_rev;
static uint32_t s_index_vol;                // и для какой карты кубика он записан
static uint32_t s_index_sum;                // что лежит в файле индекса (чтобы не писать на карту зря)

/* ------------------------------------------------------------------ настройки */

static void cfg_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "on", s_cfg.on);
    nvs_set_u16(h, "iv", s_cfg.iv);
    nvs_set_u32(h, "srev", s_cfg.srev);
    nvs_set_str(h, "host", s_cfg.host);
    nvs_commit(h);
    nvs_close(h);
}

static bool iv_ok(int iv) { return iv >= 0 && iv <= 24 * 60; }

static void cfg_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return;
    uint8_t on = 0; uint16_t iv = 0;
    size_t n = sizeof(s_cfg.host);
    if (nvs_get_u8(h, "on", &on) == ESP_OK) s_cfg.on = on;
    if (nvs_get_u16(h, "iv", &iv) == ESP_OK && iv_ok(iv)) s_cfg.iv = iv;
    nvs_get_u32(h, "srev", &s_cfg.srev);
    if (nvs_get_str(h, "host", s_cfg.host, &n) != ESP_OK) s_cfg.host[0] = 0;
    n = sizeof(s_ip);
    if (nvs_get_str(h, "ip", s_ip, &n) != ESP_OK) s_ip[0] = 0;
    nvs_close(h);
}

static void ip_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, "ip", s_ip);
    nvs_commit(h);
    nvs_close(h);
}

bool sync_set(bool on, int iv, const char *host)
{
    if (!iv_ok(iv)) return false;
    if (host) {
        if (strlen(host) >= SYNC_HOST_MAX) return false;
        for (const char *p = host; *p; p++)
            if (!strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:", *p)) return false;
    }
    portENTER_CRITICAL(&s_mux);
    if (on != s_cfg.on || iv != s_cfg.iv) s_cfg.srev++;
    s_cfg.on = on;
    s_cfg.iv = iv;
    if (host) strlcpy(s_cfg.host, host, sizeof(s_cfg.host));
    portEXIT_CRITICAL(&s_mux);
    cfg_save();
    if (s_task) xTaskNotifyGive(s_task);
    return true;
}

void sync_cleared(void)
{
    if (!s_cfg.on) return;                  // без синхронизации каждая плата сама по себе
    s_wipe_ms = app_millis();
    s_wipe = true;
    sync_now();
}

void sync_now(void)
{
    s_now = true;
    if (s_task) xTaskNotifyGive(s_task);
}

void sync_check(void) { if (s_task) xTaskNotifyGive(s_task); }

static bool connected(void) { return s_seen_ms && app_millis() - s_seen_ms < LOST_MS; }
static void seen(void) { uint32_t n = app_millis(); s_seen_ms = n ? n : 1; }

void sync_get(sync_info_t *o)
{
    portENTER_CRITICAL(&s_mux);
    o->on = s_cfg.on;
    o->iv = s_cfg.iv;
    memcpy(o->host, s_cfg.host, sizeof(o->host));
    memcpy(o->ip, s_ip, sizeof(o->ip));
    memcpy(o->ver, s_ver, sizeof(o->ver));
    portEXIT_CRITICAL(&s_mux);
    o->conn = connected();
    o->seen_s = s_seen_ms ? (int)((app_millis() - s_seen_ms) / 1000) : -1;
    o->last = s_last;
    o->state = s_state;
    o->copied = s_copied;
}

/* ------------------------------------------------------------------ память: списки во внешней PSRAM */

static void *xrealloc(void *p, size_t n)
{
    return heap_caps_realloc_prefer(p, n, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_8BIT);
}

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = xrealloc(NULL, n);
    if (d) memcpy(d, s, n);
    return d;
}

static bool list_add(list_t *l, const char *path, uint32_t size, int64_t mt)
{
    if (l->n >= FILES_MAX) return false;
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 128;
        ent_t *e = xrealloc(l->e, cap * sizeof(ent_t));
        if (!e) return false;
        l->e = e;
        l->cap = cap;
    }
    char *p = xstrdup(path);
    if (!p) return false;
    l->e[l->n++] = (ent_t){ p, size, mt };
    return true;
}

static void list_free(list_t *l)
{
    for (int i = 0; i < l->n; i++) free(l->e[i].path);
    free(l->e);
    memset(l, 0, sizeof(*l));
}

static base_t *index_add(index_t *x, const char *path)
{
    if (x->n == x->cap) {
        int cap = x->cap ? x->cap * 2 : 128;
        base_t *b = xrealloc(x->b, cap * sizeof(base_t));
        if (!b) return NULL;
        x->b = b;
        x->cap = cap;
    }
    char *p = xstrdup(path);
    if (!p) return NULL;
    x->b[x->n] = (base_t){ .path = p };
    return &x->b[x->n++];
}

static void index_free(index_t *x)
{
    for (int i = 0; i < x->n; i++) free(x->b[i].path);
    free(x->b);
    memset(x, 0, sizeof(*x));
}

static int cmp_ent(const void *a, const void *b) { return strcasecmp(((const ent_t *)a)->path, ((const ent_t *)b)->path); }
static int cmp_base(const void *a, const void *b) { return strcasecmp(((const base_t *)a)->path, ((const base_t *)b)->path); }

/* ------------------------------------------------------------------ HTTP к кубику */

static void enc(char *out, size_t size, const char *s)
{
    size_t o = 0;
    for (; *s && o + 4 < size; s++) {
        unsigned char c = (unsigned char)*s;
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || strchr("-._~", c)) out[o++] = c;
        else o += snprintf(out + o, size - o, "%%%02X", c);
    }
    out[o] = 0;
}

static esp_http_client_handle_t http(const char *host, const char *path, esp_http_client_method_t method)
{
    static char url[64 + 1500];
    if (snprintf(url, sizeof(url), "http://%s%s", host, path) >= (int)sizeof(url)) return NULL;
    esp_http_client_config_t c = {
        .url = url, .method = method, .timeout_ms = 8000, .buffer_size = 2048, .buffer_size_tx = 2048,
        .user_agent = "CubiX-Paper",
    };
    return esp_http_client_init(&c);
}

static void http_close(esp_http_client_handle_t h)
{
    esp_http_client_close(h);
    esp_http_client_cleanup(h);
}

// Короткий запрос без тела; ответ целиком в buf. Возвращает код HTTP или -1.
static int request(const char *host, const char *path, esp_http_client_method_t method, char *buf, size_t size)
{
    esp_http_client_handle_t h = http(host, path, method);
    if (!h) return -1;
    int code = -1, n = 0;
    if (esp_http_client_open(h, 0) == ESP_OK && esp_http_client_fetch_headers(h) >= 0) {
        code = esp_http_client_get_status_code(h);
        n = esp_http_client_read_response(h, buf, size - 1);
    }
    buf[n > 0 ? n : 0] = 0;
    http_close(h);
    return code;
}

/* ------------------------------------------------------------------ связь: отметиться у кубика */

static const char *str_of(cJSON *j, const char *k)
{
    cJSON *x = cJSON_GetObjectItem(j, k);
    return cJSON_IsString(x) ? x->valuestring : "";
}

static double num_of(cJSON *j, const char *k, double def)
{
    cJSON *x = cJSON_GetObjectItem(j, k);
    return cJSON_IsNumber(x) ? x->valuedouble : def;
}

// ETA поменяли здесь — отдать кубику
static void eta_push(const char *host)
{
    eta_t e;
    eta_get(&e);
    char port[ETA_PORT_MAX * 3], ports[ETA_PORTS_MAX * 3], ans[64];
    enc(port, sizeof(port), e.port);
    enc(ports, sizeof(ports), e.ports);
    char *path = malloc(1024);
    if (!path) return;
    snprintf(path, 1024, "/api/eta?rev=%lu&upd=%lld&on=%d&only=%d&slp=%d&iv=%d&sty=%d&pil=%d&eta=%s&port=%s&ports=%s", (unsigned long)e.rev,
             (long long)e.upd, e.on, e.only, e.slp, e.iv, e.sty, e.pil, e.eta, port, ports);
    if (request(host, path, HTTP_METHOD_POST, ans, sizeof(ans)) != 200) ESP_LOGW(TAG, "CubiX did not take the ETA");
    free(path);
}

static bool ping(const char *host)
{
    app_state_t st;
    app_state_get(&st);
    char path[360];
    portENTER_CRITICAL(&s_mux);
    bool on = s_cfg.on; int iv = s_cfg.iv; uint32_t srev = s_cfg.srev;
    portEXIT_CRITICAL(&s_mux);
    snprintf(path, sizeof(path), "/api/peer?ver=%s&ip=%s&on=%d&iv=%d&srev=%lu&last=%lld&n=%d&st=%s", esp_app_get_description()->version,
             st.ip, on, iv, (unsigned long)srev, (long long)s_last, s_copied, s_state);
    eta_t et;
    eta_get(&et);
    if (et.slp) {
        bat_info_t b;
        bat_get(&b);
        snprintf(path + strlen(path), sizeof(path) - strlen(path), "&slp=%d&bat=%d&pct=%d&up=%ld&rate=%d&left=%d", et.iv, b.mv, b.pct, b.up_s, b.rate, b.left);
    }
    char *buf = heap_caps_malloc_prefer(8192, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_8BIT);
    if (!buf) return false;
    int code = request(host, path, HTTP_METHOD_POST, buf, 8192);
    bool fresh = code == 200;
    if (code > 0 && !fresh) code = request(host, "/api/status", HTTP_METHOD_GET, buf, 8192);    // прошивка кубика без синхронизации
    cJSON *j = code == 200 ? cJSON_Parse(buf) : NULL;
    free(buf);
    // под этим адресом может оказаться другое устройство
    if (!j || strcmp(str_of(j, "name"), "CubiX") != 0) { cJSON_Delete(j); return false; }
    s_new_api = fresh;
    s_cube_rev = (uint32_t)num_of(j, "fsRev", 0);
    s_cube_vol = fresh ? (uint32_t)num_of(j, "vol", 0) : 0;
    if (cJSON_GetObjectItem(j, "time")) clock_from_cube((int64_t)num_of(j, "time", 0), (int)num_of(j, "tz", 0));
    bool give = fresh && eta_from_json(cJSON_GetObjectItem(j, "eta"));
    bool save = false;
    portENTER_CRITICAL(&s_mux);
    strlcpy(s_ver, str_of(j, "ver"), sizeof(s_ver));
    if (fresh) {
        uint32_t r = (uint32_t)num_of(j, "srev", 0);
        int v = (int)num_of(j, "iv", s_cfg.iv);
        bool o = cJSON_IsTrue(cJSON_GetObjectItem(j, "on"));
        int32_t d = (int32_t)(r - s_cfg.srev);
        // на кубике настройку поменяли позже (или обе стороны одновременно — тогда прав кубик)
        if (iv_ok(v) && (d > 0 || (d == 0 && (o != s_cfg.on || v != s_cfg.iv)))) {
            s_cfg.srev = r;
            s_cfg.on = o;
            s_cfg.iv = v;
            save = true;
        }
    }
    portEXIT_CRITICAL(&s_mux);
    uint32_t clr = fresh ? (uint32_t)num_of(j, "clr", 0) : 0;
    int age = (int)num_of(j, "clrAge", -1);
    s_clr = clr;
    s_clr_now = s_cfg.on && age >= 0 && age < WIPE_NOW_S;
    if (!s_clr_now) s_clr_done = clr;                  // давняя очистка: хватит обычного переноса удалений
    if (s_clr != s_clr_done) s_now = true;
    if (cJSON_IsTrue(cJSON_GetObjectItem(j, "now"))) s_now = true;     // «Sync now» нажали на странице кубика
    cJSON_Delete(j);
    if (save) cfg_save();
    if (give) eta_push(host);
    if (!connected()) ESP_LOGI(TAG, "CubiX found at %s", host);
    seen();
    return true;
}

static bool find_cube(void)
{
    char host[SYNC_HOST_MAX];
    portENTER_CRITICAL(&s_mux);
    memcpy(host, s_cfg.host, sizeof(host));
    portEXIT_CRITICAL(&s_mux);
    if (host[0]) {
        if (!ping(host)) return false;
        portENTER_CRITICAL(&s_mux);
        strlcpy(s_ip, host, sizeof(s_ip));
        portEXIT_CRITICAL(&s_mux);
        return true;
    }
    if (s_ip[0] && ping(s_ip)) return true;
    if (connected()) return false;                    // пропустил одну отметку — ещё не потерялся
    esp_ip4_addr_t a = { 0 };
    if (mdns_query_a("cubix", 3000, &a) != ESP_OK || !a.addr) return false;
    char ip[16];
    snprintf(ip, sizeof(ip), IPSTR, IP2STR(&a));
    if (!ping(ip)) return false;
    if (strcmp(ip, s_ip) != 0) {
        portENTER_CRITICAL(&s_mux);
        strlcpy(s_ip, ip, sizeof(s_ip));
        portEXIT_CRITICAL(&s_mux);
        ip_save();
    }
    return true;
}

bool sync_once(void)
{
    cfg_load();
    if (find_cube()) return true;
    vTaskDelay(pdMS_TO_TICKS(500));
    return find_cube();
}

/* ------------------------------------------------------------------ списки файлов */

// Служебное (точка в начале) и чужие системные папки не трогаем
static bool skip_name(const char *n)
{
    return n[0] == '.' || !strcasecmp(n, "System Volume Information") || !strcasecmp(n, "$RECYCLE.BIN");
}

static const char *walk(char *path, size_t root_len, int depth, list_t *out)
{
    DIR *d = opendir(path);
    if (!d) return "card";
    const char *err = NULL;
    size_t len = strlen(path);
    struct dirent *e;
    while (!err && (errno = 0, e = readdir(d)) != NULL) {
        if (skip_name(e->d_name) || len + 1 + strlen(e->d_name) - root_len - 1 > REL_MAX) continue;
        sprintf(path + len, "/%s", e->d_name);
        struct stat st;
        if (stat(path, &st) != 0) err = "card";        // неполный список приняли бы за удаление файлов
        else {
            if (S_ISDIR(st.st_mode)) {
                if (depth < DEPTH_MAX) err = walk(path, root_len, depth + 1, out);
            } else if (st.st_size > 0) {              // 0 байт — файл ещё копируют с компьютера
                if (!list_add(out, path + root_len + 1, st.st_size, st.st_mtime)) err = "many";
            }
        }
        path[len] = 0;
    }
    if (!err && errno) err = "card";
    closedir(d);
    return err;
}

static const char *list_here(list_t *out)
{
    if (!storage_acquire()) return "pcusb";
    char *path = malloc(REL_MAX + 32);
    const char *err = "mem";
    if (path) {
        strcpy(path, storage_root());
        err = walk(path, strlen(path), 1, out);
        free(path);
    }
    storage_release();
    if (!err) qsort(out->e, out->n, sizeof(ent_t), cmp_ent);
    return err;
}

// Список с кубика: строки «размер \t время \t путь», в конце «#end»
static const char *list_cube(list_t *out)
{
    esp_http_client_handle_t h = http(s_ip, "/api/tree", HTTP_METHOD_GET);
    if (!h) return "mem";
    const char *err = "net";
    if (esp_http_client_open(h, 0) == ESP_OK && esp_http_client_fetch_headers(h) >= 0) {
        int code = esp_http_client_get_status_code(h);
        if (code == 503) err = "cubeusb";
        else if (code == 409) err = "cubesd";
        else if (code == 200) {
            static char buf[1024], line[REL_MAX + 64];
            int n, o = 0;
            bool end = false, long_line = false;
            err = NULL;
            while (!err && !end && (n = esp_http_client_read(h, buf, sizeof(buf))) > 0) {
                for (int i = 0; i < n && !err && !end; i++) {
                    if (buf[i] != '\n') {
                        if (o < (int)sizeof(line) - 1) line[o++] = buf[i];
                        else long_line = true;
                        continue;
                    }
                    line[o] = 0;
                    o = 0;
                    if (!strcmp(line, "#end")) { end = true; break; }
                    char *p1, *p2;
                    unsigned long long size = strtoull(line, &p1, 10);
                    long long mt = strtoll(p1, &p2, 10);
                    if (!long_line && *p2 == '\t' && p2[1] && size > 0 && strlen(p2 + 1) <= REL_MAX &&
                        !list_add(out, p2 + 1, (uint32_t)size, mt)) err = "many";
                    long_line = false;
                }
            }
            if (!err && !end) err = "net";             // список оборвался: по неполному сверять нельзя
        }
    }
    http_close(h);
    if (!err) qsort(out->e, out->n, sizeof(ent_t), cmp_ent);
    return err;
}

/* ------------------------------------------------------------------ индекс (что и когда сверено) */

static uint32_t index_sum(const index_t *x)
{
    uint32_t s = 2166136261u;
    for (int i = 0; i < x->n; i++) {
        const base_t *b = &x->b[i];
        for (const char *p = b->path; *p; p++) s = (s ^ (uint8_t)*p) * 16777619u;
        uint32_t v[4] = { b->cs, b->ps, (uint32_t)b->ct, (uint32_t)b->pt };
        for (int k = 0; k < 4; k++) s = (s ^ v[k]) * 16777619u;
    }
    return s ? s : 1;
}

static void index_load(index_t *x)
{
    if (!storage_acquire()) return;
    char path[64], *line = malloc(REL_MAX + 100);
    snprintf(path, sizeof(path), "%s/" INDEX_FILE, storage_private());
    FILE *f = line ? fopen(path, "r") : NULL;
    unsigned long want = 0;
    if (f) {
        while (fgets(line, REL_MAX + 100, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0] == '#') {
                long long last = 0;
                unsigned long vol = 0, cube = 0;
                sscanf(line + 1, "%lld %lu %lu %lu", &last, &vol, &cube, &want);
                s_last = last;
                // карта здесь или в кубике другая либо отформатирована: сверяем с нуля, а не считаем файлы удалёнными
                if (vol != storage_volume_id() || (s_cube_vol && cube != s_cube_vol)) { want = 0; break; }
                continue;
            }
            unsigned long cs, ps; long long ct, pt; int off = 0;
            if (sscanf(line, "%lu %lld %lu %lld %n", &cs, &ct, &ps, &pt, &off) < 4 || !off || !line[off]) continue;
            base_t *b = index_add(x, line + off);
            if (!b) break;
            b->cs = cs; b->ct = ct; b->ps = ps; b->pt = pt;
        }
        fclose(f);
        s_index_sum = index_sum(x);
        if (s_index_sum != want) {             // файл повреждён: лучше сверить с нуля, чем принять это за удаления
            ESP_LOGW(TAG, "Sync list is for another card or damaged, starting over");
            index_free(x);
            s_index_sum = 0;
        }
        s_index_vol = s_cube_vol;
    }
    free(line);
    storage_release();
}

static void index_save(index_t *x)
{
    qsort(x->b, x->n, sizeof(base_t), cmp_base);
    uint32_t sum = index_sum(x);
    if ((sum == s_index_sum && s_cube_vol == s_index_vol) || !storage_acquire()) return;
    char path[64], tmp[72];
    snprintf(path, sizeof(path), "%s/" INDEX_FILE, storage_private());
    snprintf(tmp, sizeof(tmp), "%s.part", path);
    FILE *f = fopen(tmp, "w");
    if (f) {
        bool ok = fprintf(f, "#%lld %lu %lu %lu\n", (long long)time(NULL), (unsigned long)storage_volume_id(), (unsigned long)s_cube_vol, (unsigned long)sum) > 0;
        for (int i = 0; ok && i < x->n; i++) {
            const base_t *b = &x->b[i];
            ok = fprintf(f, "%lu %lld %lu %lld %s\n", (unsigned long)b->cs, (long long)b->ct, (unsigned long)b->ps, (long long)b->pt, b->path) > 0;
        }
        ok = fclose(f) == 0 && ok;
        if (ok) { remove(path); ok = rename(tmp, path) == 0; }
        if (ok) { s_index_sum = sum; s_index_vol = s_cube_vol; }
        else { remove(tmp); ESP_LOGW(TAG, "Sync list not saved"); }
    }
    storage_release();
}

// Синхронизацию выключили: пока она выключена, стороны живут отдельно. Что сверено раньше — забываем,
// чтобы после включения удалённое за это время не стёрлось и на второй плате.
static void index_drop(void)
{
    static bool done = false;
    if (done && !s_index_sum) return;
    if (!storage_acquire()) return;
    char path[64];
    snprintf(path, sizeof(path), "%s/" INDEX_FILE, storage_private());
    unlink(path);
    s_index_sum = 0;
    done = true;
    storage_release();
}

/* ------------------------------------------------------------------ копирование */

static void make_dirs(char *full, size_t root_len)
{
    for (char *p = full + root_len + 1; (p = strchr(p, '/')) != NULL; p++) {
        *p = 0;
        if (mkdir(full, 0775) == 0) usb_mtp_file_added(full);
        *p = '/';
    }
}

// Файл с кубика сюда. dst — под каким именем положить. Возвращает NULL или код ошибки.
static const char *fetch(const char *rel, const char *dst, uint32_t size, ent_t *res)
{
    storage_update_usage();
    app_state_t st;
    app_state_get(&st);
    if ((uint64_t)size + SPACE_RESERVE > st.storage_free) return "full";
    if (!storage_acquire()) return "pcusb";
    char *full = malloc(2 * (REL_MAX + 48)), *q = malloc(REL_MAX * 3 + 32), *buf = NULL;
    const char *err = "mem";
    esp_http_client_handle_t h = NULL;
    FILE *f = NULL;
    char *tmp = NULL;
    if (!full || !q) goto out;
    size_t root_len = strlen(storage_root());
    snprintf(full, REL_MAX + 48, "%s/%s", storage_root(), dst);
    tmp = full + REL_MAX + 48;
    snprintf(tmp, REL_MAX + 48, "%s/" PART_FILE, storage_root());   // на той же карте, но не в списках
    strcpy(q, "/api/file?dl=1&raw=1&path=");
    enc(q + strlen(q), REL_MAX * 3 + 32 - strlen(q), rel);
    buf = heap_caps_malloc(IO_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) buf = malloc(IO_SIZE);
    h = http(s_ip, q, HTTP_METHOD_GET);
    if (!buf || !h) goto out;
    err = "net";
    if (esp_http_client_open(h, 0) != ESP_OK || esp_http_client_fetch_headers(h) < 0) goto out;
    int code = esp_http_client_get_status_code(h);
    if (code != 200) { err = code == 404 ? "gone" : code == 503 ? "cubeusb" : "net"; goto out; }
    f = fopen(tmp, "wb");
    if (!f) { err = "card"; goto out; }
    uint32_t got = 0;
    int n;
    while ((n = esp_http_client_read(h, buf, IO_SIZE)) > 0) {
        if (fwrite(buf, 1, n, f) != (size_t)n) { err = "card"; goto out; }
        got += n;
        seen();
    }
    int c = fclose(f);
    f = NULL;
    if (c != 0) { err = "card"; goto out; }
    if (n < 0 || got != size) { err = "net"; goto out; }        // файл успели поменять или связь оборвалась
    make_dirs(full, root_len);
    struct stat old;
    bool had = stat(full, &old) == 0;
    if (had) remove(full);
    if (rename(tmp, full) != 0) { err = "card"; goto out; }
    struct stat now;
    if (stat(full, &now) != 0) { err = "card"; goto out; }
    res->size = now.st_size;
    res->mt = now.st_mtime;
    if (had) usb_mtp_file_changed(full);
    else usb_mtp_file_added(full);
    storage_fs_changed();
    web_recent_add(dst, size);
    err = NULL;
    ESP_LOGI(TAG, "From CubiX: %s (%lu bytes)", dst, (unsigned long)size);
out:
    if (f) fclose(f);
    if (err && tmp) remove(tmp);
    if (h) http_close(h);
    free(buf);
    free(q);
    free(full);
    storage_release();
    return err;
}

// Файл отсюда на кубик (заменяет одноимённый). Кубик принимает его молча: без галочки и звука.
static const char *push(const char *rel, ent_t *res)
{
    if (!storage_acquire()) return "pcusb";
    char *full = malloc(REL_MAX + 48), *q = malloc(REL_MAX * 3 + 96), *buf = NULL;
    const char *err = "mem";
    esp_http_client_handle_t h = NULL;
    FILE *f = NULL;
    if (!full || !q) goto out;
    snprintf(full, REL_MAX + 48, "%s/%s", storage_root(), rel);
    const char *slash = strrchr(rel, '/');
    size_t qs = REL_MAX * 3 + 96;
    snprintf(q, qs, "/api/upload?over=1&path=");
    if (slash) {
        char dir[REL_MAX + 1];
        snprintf(dir, sizeof(dir), "%.*s", (int)(slash - rel), rel);
        enc(q + strlen(q), qs - strlen(q), dir);
    }
    strlcat(q, "&name=", qs);
    enc(q + strlen(q), qs - strlen(q), slash ? slash + 1 : rel);
    f = fopen(full, "rb");
    struct stat st;
    if (!f || stat(full, &st) != 0) { err = "gone"; goto out; }
    buf = heap_caps_malloc(IO_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) buf = malloc(IO_SIZE);
    h = http(s_ip, q, HTTP_METHOD_POST);
    if (!buf || !h) goto out;
    err = "net";
    if (esp_http_client_open(h, st.st_size) != ESP_OK) goto out;
    size_t n, sent = 0;
    while (sent < (size_t)st.st_size && (n = fread(buf, 1, IO_SIZE, f)) > 0) {
        for (size_t o = 0; o < n; ) {
            int w = esp_http_client_write(h, buf + o, n - o);
            if (w <= 0) break;
            o += w;
            sent += w;
        }
        if (ftell(f) != (long)sent) break;
        seen();
    }
    // при ошибке (например, нет места) кубик отвечает, не дочитав файл
    if (esp_http_client_fetch_headers(h) < 0) goto out;
    int code = esp_http_client_get_status_code(h);
    n = esp_http_client_read_response(h, buf, 1023);
    buf[(int)n > 0 ? n : 0] = 0;
    if (code == 507) { err = "cubefull"; goto out; }
    if (code == 503) { err = "cubeusb"; goto out; }
    if (code != 200) { ESP_LOGW(TAG, "CubiX did not take %s: %d %s", rel, code, buf); err = "file"; goto out; }
    cJSON *j = cJSON_Parse(buf);
    res->size = (uint32_t)num_of(j, "size", 0);
    res->mt = (int64_t)num_of(j, "t", 0);
    cJSON_Delete(j);
    if (res->size != (uint32_t)st.st_size) goto out;
    err = NULL;
    ESP_LOGI(TAG, "To CubiX: %s (%lu bytes)", rel, (unsigned long)st.st_size);
out:
    if (f) fclose(f);
    if (h) http_close(h);
    free(buf);
    free(q);
    free(full);
    storage_release();
    return err;
}

/* ------------------------------------------------------------------ сверка */

enum { A_NONE, A_FETCH, A_PUSH, A_BOTH, A_DEL_CUBE, A_DEL_HERE };     // A_BOTH — изменили с обеих сторон

static bool is_clip(const char *p) { return !strcasecmp(p, "Clipboard.txt") || !strcasecmp(p, "Clipboard.docx"); }

// Файл был с обеих сторон, а теперь с одной: его удалили. W_KNOWN — удалить и вторую копию, если она с тех пор
// не менялась; W_ALL — нажали Clear, удалить всё; W_NO — кубик не сообщает, та ли в нём карта, не удаляем ничего.
enum { W_NO, W_KNOWN, W_ALL };

// wipe_c — что стирать на кубике, если нет здесь; wipe_p — что стирать здесь, если нет на кубике
static int decide(const ent_t *c, const ent_t *p, const base_t *b, int wipe_c, int wipe_p)
{
    bool dc = c && (!b || c->size != b->cs || c->mt != b->ct);      // на кубике новый или изменён
    bool dp = p && (!b || p->size != b->ps || p->mt != b->pt);      // здесь новый или изменён
    if (!c && !p) return A_NONE;
    if (!p) return wipe_c == W_ALL || (wipe_c && !dc) ? A_DEL_CUBE : dc ? A_FETCH : A_NONE;
    if (!c) return wipe_p == W_ALL || (wipe_p && !dp) ? A_DEL_HERE : dp ? A_PUSH : A_NONE;
    if (!b && c->size == p->size) return A_NONE;                     // одинаковый уже лежит с обеих сторон
    if (dc && dp) {
        if (c->size == p->size) return A_NONE;
        if (is_clip(c->path)) return c->mt > p->mt ? A_FETCH : A_PUSH;
        return A_BOTH;
    }
    return dc ? A_FETCH : dp ? A_PUSH : A_NONE;
}

static const char *del_cube(const char *rel)
{
    struct stat st;
    char *q = malloc(REL_MAX * 3 + 48), buf[96];
    if (!q) return "mem";
    snprintf(q, REL_MAX + 48, "%s/%s", storage_root() ? storage_root() : "", rel);
    if (stat(q, &st) == 0) { free(q); return "gone"; }         // файл тут всё-таки есть: сверим ещё раз
    strcpy(q, "/api/delete?up=1&path=");
    enc(q + strlen(q), REL_MAX * 3 + 48 - strlen(q), rel);
    int code = request(s_ip, q, HTTP_METHOD_POST, buf, sizeof(buf));
    free(q);
    if (code == 200) seen();
    return code == 200 ? NULL : code == 503 ? "cubeusb" : code > 0 ? "file" : "net";
}

static const char *del_here(const char *rel)
{
    char *q = malloc(REL_MAX * 3 + 48), buf[96];
    if (!q) return "mem";
    strcpy(q, "/api/file?path=");
    enc(q + strlen(q), REL_MAX * 3 + 48 - strlen(q), rel);
    int code = request(s_ip, q, HTTP_METHOD_GET, buf, sizeof(buf));
    free(q);
    if (code != 404) return code == 503 ? "cubeusb" : code > 0 ? "gone" : "net";    // удаляем, только если кубик подтвердил, что файла нет
    if (!storage_acquire()) return "pcusb";
    char *full = malloc(REL_MAX + 48);
    const char *err = "mem";
    if (full) {
        size_t root = strlen(storage_root());
        snprintf(full, REL_MAX + 48, "%s/%s", storage_root(), rel);
        err = unlink(full) == 0 ? NULL : "file";
        for (char *s; !err; ) {                        // и опустевшие папки
            usb_mtp_file_removed(full);
            s = strrchr(full, '/');
            if (!s || (size_t)(s - full) <= root) break;
            *s = 0;
            if (rmdir(full) != 0) break;
        }
        storage_fs_changed();
    }
    free(full);
    storage_release();
    return err;
}

// «Отчёт.docx» -> «Отчёт (CubiX).docx»
static void copy_name(char *out, size_t size, const char *rel)
{
    const char *slash = strrchr(rel, '/'), *dot = strrchr(rel, '.');
    if (!dot || dot <= (slash ? slash + 1 : rel)) dot = rel + strlen(rel);
    snprintf(out, size, "%.*s (CubiX)%s", (int)(dot - rel), rel, dot);
}

static bool fatal(const char *e)                   // с такими ошибками продолжать бессмысленно
{
    return e && strcmp(e, "gone") != 0 && strcmp(e, "file") != 0;
}

typedef struct { const char *path; ent_t *c, *p; base_t *b; uint8_t act; } job_t;

static const char *sync_pass(int *copied)
{
    app_state_t st;
    app_state_get(&st);
#ifndef SYNC_WITHOUT_CARD
    if (!st.storage_sd) return "nosd";
#endif
    bool here_now = s_wipe && app_millis() - s_wipe_ms < WIPE_NOW_S * 1000, cube_now = s_clr != s_clr_done && s_clr_now;
    bool sure = s_cube_vol && storage_volume_id();     // обе карты опознаны: пустая или чужая карта не сойдёт за удаление
    int wipe_c = !sure ? W_NO : here_now ? W_ALL : W_KNOWN;
    int wipe_p = !sure ? W_NO : cube_now ? W_ALL : W_KNOWN;
    uint32_t clr = s_clr;
    s_wipe = false;                                    // нажмут Clear ещё раз во время сверки — повторим
    list_t cl = { 0 }, pl = { 0 };
    index_t x = { 0 }, nx = { 0 };
    job_t *jobs = NULL;
    int nj = 0, got = 0, gone = 0;
    const char *err = list_cube(&cl), *soft = NULL;
    if (!err) err = list_here(&pl);
    if (err) goto out;
    index_load(&x);
    qsort(x.b, x.n, sizeof(base_t), cmp_base);
    err = "mem";
    jobs = xrealloc(NULL, (cl.n + pl.n + x.n + 1) * sizeof(job_t));
    if (!jobs) goto out;
    for (int i = 0, k = 0, m = 0; i < cl.n || k < pl.n || m < x.n; ) {     // слияние трёх отсортированных списков
        const char *best = i < cl.n ? cl.e[i].path : NULL;
        if (k < pl.n && (!best || strcasecmp(pl.e[k].path, best) < 0)) best = pl.e[k].path;
        if (m < x.n && (!best || strcasecmp(x.b[m].path, best) < 0)) best = x.b[m].path;
        job_t *j = &jobs[nj++];
        *j = (job_t){ .path = best };
        if (i < cl.n && !strcasecmp(cl.e[i].path, best)) j->c = &cl.e[i++];
        if (k < pl.n && !strcasecmp(pl.e[k].path, best)) j->p = &pl.e[k++];
        if (m < x.n && !strcasecmp(x.b[m].path, best)) j->b = &x.b[m++];
        j->act = decide(j->c, j->p, j->b, wipe_c, wipe_p);
    }
    err = NULL;
    uint32_t mark = app_millis();
    bool told = false;                                 // кубик знает, что идёт копирование (значок на его странице)
    for (int i = 0; i < nj; i++) {
        job_t *j = &jobs[i];
        if (j->act != A_NONE && !err && app_millis() - mark > PING_MS) { mark = app_millis(); ping(s_ip); }   // в длинной пачке тоже отмечаемся
        ent_t c = j->c ? *j->c : (ent_t){ 0 }, p = j->p ? *j->p : (ent_t){ 0 };
        const char *e = NULL;
        bool keep = j->act == A_NONE;                  // запись индекса остаётся как была (или файлы уже одинаковы)
        if (!err && j->act != A_NONE) {
            s_state = "work";
            if (!told) { told = true; mark = app_millis(); ping(s_ip); }
            char alt[REL_MAX + 16];
            if (j->act == A_BOTH) {                    // не теряем ни одну версию: кубикова — рядом, с пометкой
                copy_name(alt, sizeof(alt), j->path);
                ent_t tmp;
                e = strlen(alt) > REL_MAX ? "file" : fetch(j->path, alt, c.size, &tmp);
                if (!e) got++;
            }
            if (j->act == A_DEL_CUBE || j->act == A_DEL_HERE) {
                e = j->act == A_DEL_CUBE ? del_cube(j->c->path) : del_here(j->p->path);
                if (!e) { gone++; continue; }          // нет с обеих сторон — и помнить нечего
            } else if (!e && j->act == A_FETCH) {
                e = fetch(j->c->path, j->p ? j->p->path : j->c->path, c.size, &p);
                if (!e) got++;
            } else if (!e) {
                e = push(j->p->path, &c);
                if (!e) (*copied)++;
            }
            if (e) {
                ESP_LOGW(TAG, "%s: %s", j->path, e);
                if (fatal(e)) err = e;
                else if (!strcmp(e, "file")) soft = e;
            }
        }
        base_t *b;
        if (j->act != A_NONE && !e && !err) {
            if ((b = index_add(&nx, j->path))) { b->cs = c.size; b->ct = c.mt; b->ps = p.size; b->pt = p.mt; }
        } else if (keep && j->c && j->p) {
            if ((b = index_add(&nx, j->path))) { b->cs = c.size; b->ct = c.mt; b->ps = p.size; b->pt = p.mt; }
        } else if (j->b && (j->c || j->p)) {           // удалён с одной стороны или не вышло скопировать: помним прежнее
            if ((b = index_add(&nx, j->path))) { char *own = b->path; *b = *j->b; b->path = own; }
        }
        if ((i & 63) == 63) vTaskDelay(1);
    }
    index_save(&nx);
    if (got || gone) storage_update_usage();
    *copied += got;
    if (gone) ESP_LOGI(TAG, "Deleted on one side, now on both: %d files", gone);
    if (!err) s_clr_done = clr;
    if (!err) err = soft;
out:
    if (err && fatal(err) && here_now) s_wipe = true;    // не вышло — в следующий раз
    free(jobs);
    list_free(&cl);
    list_free(&pl);
    index_free(&x);
    index_free(&nx);
    return err;
}

/* ------------------------------------------------------------------ задача */

static void sync_task(void *arg)
{
    if (storage_acquire()) {                           // недокачанный файл после выключения питания
        char path[64];
        snprintf(path, sizeof(path), "%s/" PART_FILE, storage_root());
        unlink(path);
        storage_release();
    }
    uint32_t copied_ms = 0;
    uint32_t done_ms = 0, chg_ms = 0, try_ms = 0;      // последняя удачная сверка, последнее изменение, последняя попытка
    uint32_t rev_c = 0, rev_p = 0;                     // счётчики изменений, при которых сверяли
    uint32_t see_c = 0, see_p = 0;
    bool ever = false;
    {
        index_t x = { 0 };                             // время последней сверки — для страницы
        index_load(&x);
        index_free(&x);
    }
    while (1) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(PING_MS));
        app_state_t st;
        app_state_get(&st);
        if (st.mode != NET_CONNECTED || st.ota_running) continue;
        if (!s_cfg.on) index_drop();
        if (!find_cube()) continue;
        uint32_t now = app_millis(), here = storage_fs_rev();
        if (s_cube_rev != see_c || here != see_p) { see_c = s_cube_rev; see_p = here; chg_ms = now; }
        if (!s_cfg.on) { s_now = false; s_wipe = false; if (s_state[0]) s_state = ""; continue; }
        if (!s_new_api) { s_state = "old"; s_now = false; continue; }
        bool changed = !ever || rev_c != s_cube_rev || rev_p != here;
        uint32_t age = now - done_ms, every = s_cfg.iv ? s_cfg.iv * 60000u : FULL_MS;
        bool due = s_now || (s_cfg.iv ? !ever || age >= every : (changed && now - chg_ms >= SETTLE_MS) || age >= every);
        bool failed = s_state[0] && strcmp(s_state, "ok") != 0 && strcmp(s_state, "file") != 0;
        if (!due && !failed) {
            if (changed && !s_cfg.iv) { vTaskDelay(pdMS_TO_TICKS(2000)); xTaskNotifyGive(s_task); }   // ждём, пока изменения улягутся
            continue;
        }
        if (!s_now && failed && now - try_ms < RETRY_MS) continue;
        s_now = false;
        try_ms = now;
        uint32_t c0 = s_cube_rev;
        int copied = 0;
        const char *e = sync_pass(&copied);
        // после копирования идёт пустая проверочная сверка: она не должна сразу стереть «файлов: N»
        if (copied) copied_ms = app_millis();
        if (copied || (!fatal(e) && app_millis() - copied_ms > 60000)) s_copied = copied;
        if (fatal(e)) {
            s_state = e;
            ESP_LOGW(TAG, "Sync stopped: %s", e);
        } else {                                       // "file": часть файлов кубик не принял, остальное сверено
            s_state = e ? e : "ok";
            s_last = time(NULL);
            done_ms = app_millis();
            ever = true;
            // счётчики — какими были ДО сверки: если что-то скопировали или изменили за это время, сверим ещё раз
            rev_c = c0;
            rev_p = here;
            if (copied) ESP_LOGI(TAG, "Sync done, files copied: %d", copied);
        }
        find_cube();                                   // сразу рассказать кубику, чем кончилось
    }
}

void sync_start(void)
{
    cfg_load();
    xTaskCreate(sync_task, "sync", 8192, NULL, 2, &s_task);
}
