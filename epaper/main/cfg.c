#include "cfg.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "nvs.h"
#include "views.h"

#define NS "paper"
static cfg_t s_cfg = { .led = true, .snd = true, .vol = 70, .qf = 22 * 60, .qt = 7 * 60 };
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static bool valid(const cfg_t *c)
{
    return c->rot >= 0 && c->rot < 4 && c->face >= 0 && c->face < FACE_COUNT && c->vol >= 10 && c->vol <= 100 && c->qf >= 0 && c->qf < 1440 && c->qt >= 0 && c->qt < 1440 && audio_name_ok(c->nsf);
}

static void rd_bool(nvs_handle_t h, const char *k, bool *v)
{
    uint8_t u;
    if (nvs_get_u8(h, k, &u) == ESP_OK) *v = u != 0;
}

void cfg_init(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return;
    cfg_t c = s_cfg;
    rd_bool(h, "inv", &c.inv);
    rd_bool(h, "led", &c.led);
    rd_bool(h, "snd", &c.snd);
    rd_bool(h, "quiet", &c.quiet);
    size_t n = sizeof(c.nsf);
    if (nvs_get_str(h, "nsf", c.nsf, &n) != ESP_OK) c.nsf[0] = 0;
    uint8_t v; uint16_t m;
    if (nvs_get_u8(h, "vol", &v) == ESP_OK) c.vol = v;
    if (nvs_get_u8(h, "rot", &v) == ESP_OK && v < 4) c.rot = v;
    if (nvs_get_u8(h, "face", &v) == ESP_OK) {
        if (v < FACE_COUNT) c.face = v;
        else if (v == 4) c.tmp = true;       // до 0.14 был отдельный вид с температурой: теперь это обычный и выключатель
    }
    rd_bool(h, "tmp", &c.tmp);
    if (nvs_get_u16(h, "qf", &m) == ESP_OK) c.qf = m;
    if (nvs_get_u16(h, "qt", &m) == ESP_OK) c.qt = m;
    nvs_close(h);
    if (valid(&c)) s_cfg = c;
}

void cfg_get(cfg_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_cfg;
    portEXIT_CRITICAL(&s_mux);
}

bool cfg_set(const cfg_t *c)
{
    if (!valid(c)) return false;
    portENTER_CRITICAL(&s_mux);
    s_cfg = *c;
    portEXIT_CRITICAL(&s_mux);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return true;
    nvs_set_u8(h, "inv", c->inv);
    nvs_set_u8(h, "rot", c->rot);
    nvs_set_u8(h, "face", c->face);
    nvs_set_u8(h, "tmp", c->tmp);
    nvs_set_u8(h, "led", c->led);
    nvs_set_u8(h, "snd", c->snd);
    nvs_set_u8(h, "quiet", c->quiet);
    nvs_set_str(h, "nsf", c->nsf);
    nvs_set_u8(h, "vol", c->vol);
    nvs_set_u16(h, "qf", c->qf);
    nvs_set_u16(h, "qt", c->qt);
    nvs_commit(h);
    nvs_close(h);
    return true;
}
