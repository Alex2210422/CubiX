// Лог без компьютера: всё, что прошивка печатает в порт, дублируется в кольцевой буфер в PSRAM.
// Строки W/E (предупреждения и ошибки) дополнительно копятся отдельно и раз в 30 с
// дописываются в журнал .cube/log.txt (см. health.c) — так они переживают перезапуск.
#include "logbuf.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

#define RING_SZ  (64 * 1024)
#define WARN_SZ  (8 * 1024)

static char *s_ring, *s_warn;
static size_t s_head, s_len, s_wlen;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_orig;

static void ring_put(const char *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        s_ring[s_head] = p[i];
        s_head = (s_head + 1) % RING_SZ;
        if (s_len < RING_SZ) s_len++;
    }
}

// убрать цветовые коды терминала (ESC[...m)
static size_t strip_ansi(char *s, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == 0x1b && i + 1 < n && s[i + 1] == '[') {
            i += 2;
            while (i < n && s[i] != 'm') i++;
            continue;
        }
        s[o++] = s[i];
    }
    return o;
}

static int hook(const char *fmt, va_list ap)
{
    va_list ap2;
    va_copy(ap2, ap);
    int r = s_orig ? s_orig(fmt, ap) : 0;
    char line[256];
    int n = vsnprintf(line, sizeof(line), fmt, ap2);
    va_end(ap2);
    if (n <= 0) return r;
    size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
    len = strip_ansi(line, len);
    bool warn = len > 2 && (line[0] == 'W' || line[0] == 'E') && line[1] == ' ' && line[2] == '(';
    portENTER_CRITICAL(&s_mux);
    ring_put(line, len);
    if (warn && s_wlen + len < WARN_SZ) {
        memcpy(s_warn + s_wlen, line, len);
        s_wlen += len;
    }
    portEXIT_CRITICAL(&s_mux);
    return r;
}

void logbuf_init(void)
{
    s_ring = heap_caps_malloc(RING_SZ, MALLOC_CAP_SPIRAM);
    s_warn = heap_caps_malloc(WARN_SZ, MALLOC_CAP_SPIRAM);
    if (!s_ring || !s_warn) return;
    s_orig = esp_log_set_vprintf(hook);
}

size_t logbuf_copy(char *out, size_t max)
{
    if (!s_ring || !max) return 0;
    portENTER_CRITICAL(&s_mux);
    size_t n = s_len < max ? s_len : max;
    size_t start = (s_head + RING_SZ - n) % RING_SZ;
    for (size_t i = 0; i < n; i++) out[i] = s_ring[(start + i) % RING_SZ];
    portEXIT_CRITICAL(&s_mux);
    return n;
}

size_t logbuf_take_warnings(char *out, size_t max)
{
    if (!s_warn || !max) return 0;
    portENTER_CRITICAL(&s_mux);
    size_t n = s_wlen < max ? s_wlen : max;
    memcpy(out, s_warn, n);
    s_wlen = 0;
    portEXIT_CRITICAL(&s_mux);
    return n;
}
