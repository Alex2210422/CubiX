#include "eta.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "nvs.h"

#define NS         "eta"
#define VALID_FROM 1735689600       // раньше 2025 года — часы не стоят

static eta_t s_eta = { .iv = 15, .ports = "Miami|Rio Haina|St. John's|Bridgetown|Point Lisas|Kingston" };
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

bool eta_parse(const char *s, int *y, int *mo, int *d, int *h, int *mi)
{
    static const uint8_t LEN[] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (strlen(s) != 16) return false;
    for (int i = 0; i < 16; i++) {
        char want = i == 4 || i == 7 ? '-' : i == 10 ? 'T' : i == 13 ? ':' : 0;
        if (want ? s[i] != want : s[i] < '0' || s[i] > '9') return false;
    }
    *y = atoi(s); *mo = atoi(s + 5); *d = atoi(s + 8); *h = atoi(s + 11); *mi = atoi(s + 14);
    if (*y < 2025 || *y > 2099 || *mo < 1 || *mo > 12 || *d < 1 || *d > LEN[*mo - 1] || *h > 23 || *mi > 59) return false;
    return *mo != 2 || *d < 29 || *y % 4 == 0;
}

static bool ascii(const char *s)
{
    for (; *s; s++) if (*s < 0x20 || *s > 0x7E) return false;
    return true;
}

static bool valid(const eta_t *e)
{
    int y, mo, d, h, mi;
    if (!ascii(e->port) || strchr(e->port, '|') || !ascii(e->ports)) return false;
    if (e->eta[0] && !eta_parse(e->eta, &y, &mo, &d, &h, &mi)) return false;
    for (const char *p = e->ports; *p;) {
        size_t n = strcspn(p, "|");
        if (n >= ETA_PORT_MAX) return false;
        p += n;
        if (*p) p++;
    }
    return (e->iv == 15 || e->iv == 30 || e->iv == 60) && e->sty <= 2;
}

static bool same(const eta_t *a, const eta_t *b)
{
    return a->on == b->on && a->only == b->only && a->slp == b->slp && a->iv == b->iv && a->upd == b->upd &&
           a->sty == b->sty && a->pil == b->pil &&
           !strcmp(a->port, b->port) && !strcmp(a->eta, b->eta) && !strcmp(a->ports, b->ports);
}

static void rd_str(nvs_handle_t h, const char *k, char *out, size_t size)
{
    char v[ETA_PORTS_MAX];
    size_t n = size;
    if (nvs_get_str(h, k, v, &n) == ESP_OK) strlcpy(out, v, size);
}

void eta_init(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return;
    eta_t e = s_eta;
    uint8_t v;
    nvs_get_u32(h, "rev", &e.rev);
    if (nvs_get_u8(h, "on", &v) == ESP_OK) e.on = v;
    if (nvs_get_u8(h, "only", &v) == ESP_OK) e.only = v;
    if (nvs_get_u8(h, "slp", &v) == ESP_OK) e.slp = v;
    if (nvs_get_u8(h, "iv", &v) == ESP_OK) e.iv = v;
    if (nvs_get_u8(h, "sty", &v) == ESP_OK) e.sty = v;
    if (nvs_get_u8(h, "pil", &v) == ESP_OK) e.pil = v;
    nvs_get_i64(h, "upd", &e.upd);
    rd_str(h, "port", e.port, sizeof(e.port));
    rd_str(h, "eta", e.eta, sizeof(e.eta));
    rd_str(h, "ports", e.ports, sizeof(e.ports));
    nvs_close(h);
    if (valid(&e)) s_eta = e;
}

void eta_get(eta_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_eta;
    portEXIT_CRITICAL(&s_mux);
}

static void put(const eta_t *e)
{
    portENTER_CRITICAL(&s_mux);
    s_eta = *e;
    portEXIT_CRITICAL(&s_mux);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, "rev", e->rev);
    nvs_set_u8(h, "on", e->on);
    nvs_set_u8(h, "only", e->only);
    nvs_set_u8(h, "slp", e->slp);
    nvs_set_u8(h, "iv", e->iv);
    nvs_set_u8(h, "sty", e->sty);
    nvs_set_u8(h, "pil", e->pil);
    nvs_set_i64(h, "upd", e->upd);
    nvs_set_str(h, "port", e->port);
    nvs_set_str(h, "eta", e->eta);
    nvs_set_str(h, "ports", e->ports);
    nvs_commit(h);
    nvs_close(h);
}

bool eta_apply(bool (*param)(void *ctx, const char *key, char *out, size_t size), void *ctx)
{
    eta_t old, e;
    char v[24];
    eta_get(&old);
    e = old;
    if (param(ctx, "on", v, sizeof(v))) e.on = v[0] == '1';
    if (param(ctx, "only", v, sizeof(v))) e.only = v[0] == '1';
    if (param(ctx, "slp", v, sizeof(v))) e.slp = v[0] == '1';
    if (param(ctx, "iv", v, sizeof(v))) e.iv = atoi(v);
    if (param(ctx, "sty", v, sizeof(v))) e.sty = atoi(v);
    if (param(ctx, "pil", v, sizeof(v))) e.pil = v[0] == '1';
    // param возвращает false и для слишком длинного значения: тогда буфер пуст, а старое не трогаем
    char port[ETA_PORT_MAX], eta[sizeof(e.eta)], ports[ETA_PORTS_MAX];
    if (param(ctx, "port", port, sizeof(port))) strcpy(e.port, port);
    if (param(ctx, "eta", eta, sizeof(eta))) strcpy(e.eta, eta);
    if (param(ctx, "ports", ports, sizeof(ports))) strcpy(e.ports, ports);
    if (!valid(&e)) return false;
    if (param(ctx, "rev", v, sizeof(v))) {
        e.rev = strtoul(v, NULL, 10);
        if ((int32_t)(e.rev - old.rev) <= 0) return true;          // здесь новее
        if (param(ctx, "upd", v, sizeof(v))) e.upd = strtoll(v, NULL, 10);
        put(&e);
        return true;
    }
    if (strcmp(e.port, old.port) || strcmp(e.eta, old.eta) || e.pil != old.pil || (e.on && !old.on)) {
        time_t now = time(NULL);
        e.upd = now >= VALID_FROM ? now : 0;
    }
    if (same(&e, &old)) return true;
    e.rev++;
    put(&e);
    return true;
}

void eta_json(cJSON *parent)
{
    eta_t e;
    eta_get(&e);
    cJSON *o = cJSON_AddObjectToObject(parent, "eta");
    cJSON_AddNumberToObject(o, "rev", e.rev);
    cJSON_AddBoolToObject(o, "on", e.on);
    cJSON_AddBoolToObject(o, "only", e.only);
    cJSON_AddBoolToObject(o, "slp", e.slp);
    cJSON_AddNumberToObject(o, "iv", e.iv);
    cJSON_AddNumberToObject(o, "sty", e.sty);
    cJSON_AddBoolToObject(o, "pil", e.pil);
    cJSON_AddStringToObject(o, "port", e.port);
    cJSON_AddStringToObject(o, "eta", e.eta);
    cJSON_AddNumberToObject(o, "upd", (double)e.upd);
    cJSON_AddStringToObject(o, "ports", e.ports);
}

static void js_str(const cJSON *o, const char *k, char *out, size_t size)
{
    const cJSON *x = cJSON_GetObjectItem(o, k);
    if (cJSON_IsString(x) && strlen(x->valuestring) < size) strcpy(out, x->valuestring);
}

static double js_num(const cJSON *o, const char *k)
{
    const cJSON *x = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(x) ? x->valuedouble : 0;
}

bool eta_from_json(const cJSON *o)
{
    if (!cJSON_IsObject(o)) return false;              // прошивка кубика ещё не знает про ETA
    eta_t old, e;
    eta_get(&old);
    e = old;
    e.rev = (uint32_t)js_num(o, "rev");
    e.on = cJSON_IsTrue(cJSON_GetObjectItem(o, "on"));
    e.only = cJSON_IsTrue(cJSON_GetObjectItem(o, "only"));
    e.slp = cJSON_IsTrue(cJSON_GetObjectItem(o, "slp"));
    e.iv = (uint8_t)js_num(o, "iv");
    // старая прошивка кубика этих полей не знает: оставляем свои
    if (cJSON_HasObjectItem(o, "sty")) e.sty = (uint8_t)js_num(o, "sty");
    if (cJSON_HasObjectItem(o, "pil")) e.pil = cJSON_IsTrue(cJSON_GetObjectItem(o, "pil"));
    e.upd = (int64_t)js_num(o, "upd");
    js_str(o, "port", e.port, sizeof(e.port));
    js_str(o, "eta", e.eta, sizeof(e.eta));
    js_str(o, "ports", e.ports, sizeof(e.ports));
    int32_t d = (int32_t)(e.rev - old.rev);
    if (d < 0) return true;
    // поменяли на обеих платах одинаковое число раз — прав кубик
    if (valid(&e) && (d > 0 || !same(&e, &old))) put(&e);
    return false;
}
