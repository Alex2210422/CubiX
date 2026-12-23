#include "web_server.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "net_state.h"
#include "wifi_mgr.h"
#include "logbuf.h"

static const char *TAG = "web";
#define OTA_BUF 8192

extern const char index_start[] asm("_binary_index_html_start");

static esp_err_t send_json(httpd_req_t *req, const char *status, const char *json)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

static esp_err_t send_ok(httpd_req_t *req) { return send_json(req, "200 OK", "{\"ok\":true}"); }

static esp_err_t send_err(httpd_req_t *req, const char *status, const char *msg)
{
    char b[128];
    snprintf(b, sizeof(b), "{\"error\":\"%s\"}", msg);
    httpd_resp_set_hdr(req, "Connection", "close");
    return send_json(req, status, b);
}

static void json_escape(char *out, size_t size, const char *in)
{
    size_t o = 0;
    for (; *in && o + 2 < size; in++) {
        if ((unsigned char)*in < 0x20) continue;
        if (*in == '"' || *in == '\\') out[o++] = '\\';
        out[o++] = *in;
    }
    out[o] = 0;
}

static void reboot_cb(void *arg)
{
    esp_ota_mark_app_valid_cancel_rollback();   // перезапуск по просьбе человека — не сбой
    esp_restart();
}

static void reboot_later(int ms)
{
    static esp_timer_handle_t t;
    if (!t) {
        esp_timer_create_args_t a = { .callback = reboot_cb, .name = "reboot" };
        if (esp_timer_create(&a, &t) != ESP_OK) esp_restart();
    }
    esp_timer_start_once(t, (uint64_t)ms * 1000);
}

static esp_err_t h_index(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, index_start);
}

// Любой другой адрес → главная (так телефон сам открывает страницу настройки)
static esp_err_t h_404(httpd_req_t *req, httpd_err_code_t err)
{
    app_state_t st;
    app_state_get(&st);
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", st.ap_on ? "http://192.168.4.1/" : "/");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, "CubiX Paper");
}

// GET /api/status
static esp_err_t h_status(httpd_req_t *req)
{
    app_state_t st;
    app_state_get(&st);
    char ssid[70], b[420];
    json_escape(ssid, sizeof(ssid), st.ssid);
    snprintf(b, sizeof(b),
             "{\"version\":\"%s\",\"connected\":%s,\"ssid\":\"%s\",\"ip\":\"%s\",\"rssi\":%d,"
             "\"uptime\":%lu,\"heap\":%u,\"psram\":%u,\"reset\":%d}",
             esp_app_get_description()->version, st.mode == NET_CONNECTED ? "true" : "false", ssid, st.ip, st.rssi,
             (unsigned long)(app_millis() / 1000), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_total_size(MALLOC_CAP_SPIRAM), (int)esp_reset_reason());
    return send_json(req, "200 OK", b);
}

// GET /api/wifi/scan
static esp_err_t h_scan(httpd_req_t *req)
{
    const size_t size = 4096;
    char *b = malloc(size);
    if (!b) return send_err(req, "500 Internal Server Error", "no memory");
    esp_err_t r = wifi_mgr_scan_json(b, size) < 0 ? send_err(req, "503 Service Unavailable", "scan failed")
                                                  : send_json(req, "200 OK", b);
    free(b);
    return r;
}

// POST /api/wifi — тело: первая строка имя сети, вторая пароль
static esp_err_t h_wifi(httpd_req_t *req)
{
    char b[128];
    if (req->content_len == 0 || req->content_len >= sizeof(b)) return send_err(req, "400 Bad Request", "bad size");
    size_t have = 0;
    int timeouts = 0;
    while (have < req->content_len) {
        int n = httpd_req_recv(req, b + have, req->content_len - have);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) continue;
        if (n <= 0) return ESP_FAIL;
        have += n;
    }
    b[have] = 0;
    char *pass = strchr(b, '\n');
    if (pass) *pass++ = 0;
    if (wifi_mgr_set_network(b, pass) != ESP_OK) return send_err(req, "400 Bad Request", "bad network name or password");
    return send_ok(req);
}

static void ota_state(bool on)
{
    app_state_lock()->ota_running = on;
    app_state_unlock();
    esp_wifi_set_ps(on ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM);
}

// POST /api/ota — тело запроса = файл cubix_paper.bin
static esp_err_t h_ota(httpd_req_t *req)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part) return send_err(req, "500 Internal Server Error", "no ota partition");
    if (req->content_len < 1024 || req->content_len > part->size) return send_err(req, "400 Bad Request", "wrong file size");
    char *buf = malloc(OTA_BUF);
    if (!buf) return send_err(req, "500 Internal Server Error", "no memory");

    // раз страница открылась и файл идёт — текущая прошивка рабочая (иначе запись нового слота запрещена)
    esp_ota_mark_app_valid_cancel_rollback();
    ota_state(true);

    const size_t need = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
    esp_ota_handle_t h = 0;
    bool begun = false;
    const char *err = NULL;
    size_t left = req->content_len, have = 0;     // have — начало файла, собранное до проверки
    int timeouts = 0;
    while (left > 0) {
        size_t room = OTA_BUF - have, want = left - have;
        int n = httpd_req_recv(req, buf + have, want < room ? want : room);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) continue;
        if (n <= 0) { err = "receive failed"; break; }
        timeouts = 0;
        if (!begun) {
            have += n;
            if (have < need) continue;            // файл не меньше 1024 байт, так что начало дойдёт
            n = have;
            have = 0;
            const esp_image_header_t *ih = (const esp_image_header_t *)buf;
            const esp_app_desc_t *nd = (const esp_app_desc_t *)(buf + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
            if (ih->magic != ESP_IMAGE_HEADER_MAGIC || ih->chip_id != ESP_CHIP_ID_ESP32S3 ||
                nd->magic_word != ESP_APP_DESC_MAGIC_WORD ||
                strncmp(nd->project_name, "cubix_paper", sizeof(nd->project_name)) != 0) {
                err = "not a CubiX Paper update (use cubix_paper.bin)";
                break;
            }
            ESP_LOGI(TAG, "Updating to version %.32s", nd->version);
            if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) { err = "ota begin failed"; break; }
            begun = true;
        }
        if (esp_ota_write(h, buf, n) != ESP_OK) { err = "flash write failed"; break; }
        left -= n;
    }
    free(buf);

    if (err) { if (begun) esp_ota_abort(h); }
    else if (esp_ota_end(h) != ESP_OK) err = "image check failed";
    else if (esp_ota_set_boot_partition(part) != ESP_OK) err = "set boot failed";
    if (err) {
        ESP_LOGE(TAG, "OTA: %s", err);
        ota_state(false);
        return send_err(req, "400 Bad Request", err);
    }
    ESP_LOGI(TAG, "Firmware written, restarting");
    send_ok(req);
    reboot_later(1500);
    return ESP_OK;
}

static esp_err_t h_restart(httpd_req_t *req)
{
    send_ok(req);
    reboot_later(800);
    return ESP_OK;
}

// GET /api/log — лог с момента запуска
static esp_err_t h_log(httpd_req_t *req)
{
    const size_t size = 65536;
    char *b = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    if (!b) return send_err(req, "500 Internal Server Error", "no memory");
    size_t n = logbuf_copy(b, size);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t r = httpd_resp_send(req, b, n);
    free(b);
    return r;
}

bool web_server_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 12;
    httpd_handle_t s = NULL;
    esp_err_t err = httpd_start(&s, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Web server: %s", esp_err_to_name(err));
        return false;
    }
    const httpd_uri_t uris[] = {
        { .uri = "/",              .method = HTTP_GET,  .handler = h_index },
        { .uri = "/api/status",    .method = HTTP_GET,  .handler = h_status },
        { .uri = "/api/wifi/scan", .method = HTTP_GET,  .handler = h_scan },
        { .uri = "/api/wifi",      .method = HTTP_POST, .handler = h_wifi },
        { .uri = "/api/ota",       .method = HTTP_POST, .handler = h_ota },
        { .uri = "/api/restart",   .method = HTTP_POST, .handler = h_restart },
        { .uri = "/api/log",       .method = HTTP_GET,  .handler = h_log },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) httpd_register_uri_handler(s, &uris[i]);
    httpd_register_err_handler(s, HTTPD_404_NOT_FOUND, h_404);
    return true;
}
