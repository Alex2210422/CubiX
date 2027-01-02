#include "wifi_mgr.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "clock.h"

static void sntp_synced(struct timeval *tv);
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "nvs.h"
#include "mdns.h"
#include "app_state.h"
#include "dns_captive.h"
#include "esp_heap_caps.h"
#include "health.h"
#include "ble.h"
#include "smb_share.h"
#include "lwip/ip4_addr.h"

static const char *TAG = "wifi";

#define NVS_NS            "wifi"
#define AP_DEFAULT_PASS   "cube1234"     // пароль своей точки доступа по умолчанию
#define CONNECT_GIVEUP_MS 20000          // столько ждём сеть, потом включаем точку доступа
#define AP_OFF_DELAY_MS   20000          // после подключения к сети точка доступа гаснет через 20 с
#define RETRY_AP_MS       60000          // в режиме настройки пробуем сеть раз в минуту

static esp_netif_t *s_sta, *s_ap;
static bool s_have_creds = false;
static bool s_ap_on = false;
static bool s_connected = false;
static bool s_sntp_started = false;
static bool s_scanning = false;
static uint32_t s_connect_start_ms = 0;
static uint32_t s_last_try_ms = 0;
static volatile uint32_t s_retry_at_ms = 0;  // когда повторить подключение (0 = не нужно)
static SemaphoreHandle_t s_lock;
static volatile bool s_soft = false;          // идёт мягкий перезапуск Wi-Fi: задача wifi ждёт
static int s_ps_last = -1;                    // какая экономия Wi-Fi сейчас включена (-1 = неизвестно)
static wifi_init_config_t s_init_cfg;         // для мягкого перезапуска: те же буферы и настройки
static wifi_config_t s_ap_cfg, s_sta_cfg;

static void set_mode_state(net_mode_t m)
{
    app_state_t *st = app_state_lock();
    st->mode = m;
    if (m != NET_CONNECTED) st->ip[0] = 0;
    app_state_unlock();
}

static void ap_enable(bool on)
{
    if (on == s_ap_on) return;
    s_ap_on = on;
    esp_wifi_set_mode(on ? WIFI_MODE_APSTA : WIFI_MODE_STA);
    if (on) {
        dns_captive_start();
        ESP_LOGI(TAG, "Access point on");
    } else {
        dns_captive_stop();
        ESP_LOGI(TAG, "Access point off");
    }
}

static void try_connect(void)
{
    if (!s_have_creds || s_scanning) return;
    s_last_try_ms = app_millis();
    esp_wifi_connect();
}

// Раз в секунду: решаем, когда включить/выключить точку доступа и когда повторять подключение
static void tick(void)
{
    if (s_soft) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint32_t now = app_millis();
    if (s_retry_at_ms && (int32_t)(now - s_retry_at_ms) >= 0) {
        s_retry_at_ms = 0;
        if (!s_connected && !s_ap_on) try_connect();
    }
    if (!s_connected) {
        if (!s_ap_on && (!s_have_creds || now - s_connect_start_ms > CONNECT_GIVEUP_MS)) {
            ap_enable(true);
            set_mode_state(NET_SETUP_AP);
        }
        if (s_have_creds && s_ap_on && now - s_last_try_ms > RETRY_AP_MS) {
            // не мешаем человеку, который сейчас настраивает кубик через точку доступа
            wifi_sta_list_t list;
            if (esp_wifi_ap_get_sta_list(&list) != ESP_OK || list.num == 0) try_connect();
            else s_last_try_ms = now;
        }
    } else if (s_ap_on && (int32_t)(now - s_connect_start_ms) > AP_OFF_DELAY_MS) {
        ap_enable(false);
    }
    if (s_connected) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            app_state_lock()->rssi = ap.rssi;
            app_state_unlock();
        }
    }
    xSemaphoreGive(s_lock);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        try_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        bool was = s_connected;
        s_connected = false;
        if (was) {
            ESP_LOGW(TAG, "Network connection lost");
            s_connect_start_ms = app_millis();
        }
        if (!s_ap_on) {
            set_mode_state(NET_CONNECTING);
            s_retry_at_ms = app_millis() + 1500;   // повтор через 1.5 с (из задачи wifi)
            if (!s_retry_at_ms) s_retry_at_ms = 1;
        } else {
            set_mode_state(NET_SETUP_AP);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        s_connected = true;
        s_connect_start_ms = app_millis();   // отсчёт до выключения точки доступа
        app_state_t *st = app_state_lock();
        st->mode = NET_CONNECTED;
        snprintf(st->ip, sizeof(st->ip), IPSTR, IP2STR(&e->ip_info.ip));
        app_state_unlock();
        ESP_LOGI(TAG, "Connected, IP " IPSTR, IP2STR(&e->ip_info.ip));
        if (!s_sntp_started) {
            s_sntp_started = true;
            esp_sntp_config_t c = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            c.sync_cb = sntp_synced;
            esp_netif_sntp_init(&c);
        }
    }
}

static void sntp_synced(struct timeval *tv)
{
    clock_sntp_synced();     // сохранить точное время в микросхеме часов
}

static void wifi_task(void *arg)
{
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        tick();
    }
}

static void load_creds(wifi_config_t *sta)
{
    nvs_handle_t h;
    s_have_creds = false;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t l1 = sizeof(sta->sta.ssid), l2 = sizeof(sta->sta.password);
    if (nvs_get_str(h, "ssid", (char *)sta->sta.ssid, &l1) == ESP_OK && sta->sta.ssid[0]) {
        if (nvs_get_str(h, "pass", (char *)sta->sta.password, &l2) != ESP_OK) sta->sta.password[0] = 0;
        s_have_creds = true;
    }
    nvs_close(h);
}

static void load_ap_pass(char *out, size_t size)
{
    nvs_handle_t h;
    strlcpy(out, AP_DEFAULT_PASS, size);
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t l = size;
    if (nvs_get_str(h, "ap_pass", out, &l) != ESP_OK || strlen(out) < 8) strlcpy(out, AP_DEFAULT_PASS, size);
    nvs_close(h);
}


// ---- Постоянный адрес (static IP). NVS wifi/sip (вкл), sip_ip, sip_mask, sip_gw (u32 как в esp_ip4_addr)
static void static_ip_apply(void)
{
    nvs_handle_t h;
    uint8_t on = 0;
    uint32_t ip = 0, mask = 0, gw = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "sip", &on);
        nvs_get_u32(h, "sip_ip", &ip);
        nvs_get_u32(h, "sip_mask", &mask);
        nvs_get_u32(h, "sip_gw", &gw);
        nvs_close(h);
    }
    if (!on || !ip || !mask) {
        esp_netif_dhcpc_start(s_sta);     // уже запущен — вернёт ошибку, это нормально
        return;
    }
    esp_netif_dhcpc_stop(s_sta);
    esp_netif_ip_info_t info = { 0 };
    info.ip.addr = ip;
    info.netmask.addr = mask;
    info.gw.addr = gw;
    esp_err_t e = esp_netif_set_ip_info(s_sta, &info);
    esp_netif_dns_info_t dns = { 0 };
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    dns.ip.u_addr.ip4.addr = gw;
    esp_netif_set_dns_info(s_sta, ESP_NETIF_DNS_MAIN, &dns);
    dns.ip.u_addr.ip4.addr = ESP_IP4TOADDR(8, 8, 8, 8);
    esp_netif_set_dns_info(s_sta, ESP_NETIF_DNS_BACKUP, &dns);
    ESP_LOGW(TAG, "Fixed address " IPSTR " (gateway " IPSTR ")%s", IP2STR(&info.ip), IP2STR(&info.gw),
             e == ESP_OK ? "" : " - could not set");
}

static void static_ip_clear(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "sip", 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

esp_err_t wifi_mgr_set_static_ip(bool on, const char *ip, const char *mask, const char *gw)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return ESP_FAIL;
    if (on) {
        ip4_addr_t a, m, g;
        if (!ip4addr_aton(ip, &a) || !ip4addr_aton(mask, &m) || !ip4addr_aton(gw, &g) ||
            !ip4_addr_netmask_valid(m.addr) || a.addr == 0 || ip4_addr_isany_val(m) ||
            (a.addr & m.addr) != (g.addr & m.addr) || a.addr == g.addr) {
            nvs_close(h);
            return ESP_ERR_INVALID_ARG;
        }
        nvs_set_u32(h, "sip_ip", a.addr);
        nvs_set_u32(h, "sip_mask", m.addr);
        nvs_set_u32(h, "sip_gw", g.addr);
    }
    nvs_set_u8(h, "sip", on ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
    return ESP_OK;
}

void wifi_mgr_static_ip(bool *on, char *ip, char *mask, char *gw, size_t n)
{
    nvs_handle_t h;
    uint8_t o = 0;
    uint32_t a = 0, m = 0, g = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "sip", &o);
        nvs_get_u32(h, "sip_ip", &a);
        nvs_get_u32(h, "sip_mask", &m);
        nvs_get_u32(h, "sip_gw", &g);
        nvs_close(h);
    }
    *on = o && a;
    esp_ip4_addr_t x;
    x.addr = a; snprintf(ip, n, a ? IPSTR : "", IP2STR(&x));
    x.addr = m; snprintf(mask, n, m ? IPSTR : "", IP2STR(&x));
    x.addr = g; snprintf(gw, n, g ? IPSTR : "", IP2STR(&x));
}

void wifi_mgr_current_net(char *mask, char *gw, size_t n)
{
    esp_netif_ip_info_t info = { 0 };
    mask[0] = gw[0] = 0;
    if (!s_sta || !s_connected || esp_netif_get_ip_info(s_sta, &info) != ESP_OK) return;
    snprintf(mask, n, IPSTR, IP2STR(&info.netmask));
    snprintf(gw, n, IPSTR, IP2STR(&info.gw));
}

void wifi_mgr_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(esp_netif_init());
    s_sta = esp_netif_create_default_wifi_sta();
    s_ap = esp_netif_create_default_wifi_ap();
    esp_netif_set_hostname(s_sta, "cubix");
    static_ip_apply();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    // Bluetooth выключен — его память свободна: больше буферов Wi-Fi, файлы идут быстрее.
    // С Bluetooth — урезанные буферы из sdkconfig (иначе не хватает внутренней памяти).
    bool fast = !ble_enabled() && !smb_share_wanted();   // сетевому диску нужна внутренняя память
    if (fast) {
        cfg.static_rx_buf_num = 16;
        cfg.dynamic_rx_buf_num = 64;
        cfg.rx_ba_win = 16;
        cfg.static_tx_buf_num = 12;
        cfg.dynamic_tx_buf_num = 64;
    } else if (ble_enabled()) {
        cfg.static_rx_buf_num = 4;      // с Bluetooth каждый килобайт на счету: −2 буфера = +3 КБ внутренней
    }
    ESP_LOGI(TAG, "Wi-Fi buffers: %s (RX %d, BA %d, TX %d)", fast ? "fast, Bluetooth off" : "small, Bluetooth on",
             cfg.static_rx_buf_num, cfg.rx_ba_win, cfg.static_tx_buf_num);
    // Не падать, если памяти не хватило: несколько попыток, потом работаем без Wi-Fi
    esp_err_t werr = ESP_FAIL;
    for (int i = 0; i < 5 && werr != ESP_OK; i++) {
        werr = esp_wifi_init(&cfg);
        if (werr != ESP_OK && fast) {             // большие буферы не влезли — обычные
            wifi_init_config_t def = WIFI_INIT_CONFIG_DEFAULT();
            cfg = def;
            fast = false;
        }
        if (werr != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi init failed (%s), free internal %u B, try %d", esp_err_to_name(werr),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), i + 1);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    if (werr != ESP_OK) {
        health_log("Wi-Fi did not start: %s", esp_err_to_name(werr));
        return;
    }
    s_init_cfg = cfg;
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);

    // Точка доступа: имя CubiX-XXXX (по MAC), пароль из настроек
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    wifi_config_t ap = { 0 };
    snprintf((char *)ap.ap.ssid, sizeof(ap.ap.ssid), "CubiX-%02X%02X", mac[4], mac[5]);
    ap.ap.ssid_len = strlen((char *)ap.ap.ssid);
    load_ap_pass((char *)ap.ap.password, sizeof(ap.ap.password));
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.max_connection = 4;
    ap.ap.channel = 1;

    wifi_config_t sta = { 0 };
    load_creds(&sta);
    sta.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    sta.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    sta.sta.threshold.authmode = WIFI_AUTH_OPEN;

    app_state_t *st = app_state_lock();
    strlcpy(st->ap_ssid, (char *)ap.ap.ssid, sizeof(st->ap_ssid));
    strlcpy(st->ap_pass, (char *)ap.ap.password, sizeof(st->ap_pass));
    strlcpy(st->ssid, (char *)sta.sta.ssid, sizeof(st->ssid));
    st->mode = s_have_creds ? NET_CONNECTING : NET_SETUP_AP;
    app_state_unlock();
    s_ap_cfg = ap;
    s_sta_cfg = sta;

    // Сразу APSTA, чтобы обе конфигурации применились; лишнюю точку доступа потом выключим
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_config(WIFI_IF_STA, &sta));
    s_ap_on = true;
    if (s_have_creds) {
        esp_wifi_set_mode(WIFI_MODE_STA);
        s_ap_on = false;
    } else {
        dns_captive_start();
    }
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);          // без экономии — только от USB и без Bluetooth (wifi_mgr_power_poll)
    s_connect_start_ms = app_millis();
    esp_err_t serr = esp_wifi_start();
    if (serr != ESP_OK) health_log("Wi-Fi start failed: %s", esp_err_to_name(serr));

    // mDNS: адрес http://cubix.local
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set("cubix");
        mdns_instance_name_set("CubiX");
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    }

    xTaskCreate(wifi_task, "wifi_mgr", 4096, NULL, 4, NULL);
}

/* Мягкий перезапуск Wi-Fi (ночью, когда кубик на USB и полную перезагрузку делать нельзя — выскочит окно):
 * драйвер Wi-Fi отдаёт все свои буферы и берёт их заново, внутренняя память меньше раздроблена.
 * Сетевые интерфейсы, веб-сервер, mDNS и сетевой диск остаются: их сокеты переживут 5–10 с без связи. */
bool wifi_mgr_soft_restart(void)
{
    if (!s_have_creds || s_ap_on || s_scanning) return false;   // настраивают кубик — не мешаем
    s_soft = true;
    xSemaphoreTake(s_lock, portMAX_DELAY);       // дождаться, пока задача wifi закончит свой шаг
    xSemaphoreGive(s_lock);
    esp_wifi_disconnect();
    esp_wifi_stop();
    esp_err_t err = esp_wifi_deinit();
    vTaskDelay(pdMS_TO_TICKS(500));
    if (err == ESP_OK) {
        err = ESP_FAIL;
        for (int i = 0; i < 3 && err != ESP_OK; i++) {
            err = esp_wifi_init(&s_init_cfg);
            if (err != ESP_OK) {
                wifi_init_config_t def = WIFI_INIT_CONFIG_DEFAULT();   // большие буферы не влезли — обычные
                s_init_cfg = def;
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        }
    }
    if (err != ESP_OK) {
        health_log("Wi-Fi soft restart failed (%s), full restart", esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();                            // без Wi-Fi кубик бесполезен: лучше окно USB, чем нет связи
    }
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_wifi_set_config(WIFI_IF_AP, &s_ap_cfg);
    esp_wifi_set_config(WIFI_IF_STA, &s_sta_cfg);
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    s_ps_last = 0;                                // wifi_mgr_power_poll снова решит по питанию
    s_connected = false;
    s_connect_start_ms = app_millis();
    err = esp_wifi_start();                       // STA_START → подключение, как при запуске
    s_soft = false;
    if (err != ESP_OK) health_log("Wi-Fi start after soft restart failed: %s", esp_err_to_name(err));
    return err == ESP_OK;
}

esp_err_t wifi_mgr_set_network(const char *ssid, const char *pass)
{
    if (!ssid || !ssid[0] || strlen(ssid) > 32 || (pass && strlen(pass) > 63)) return ESP_ERR_INVALID_ARG;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    nvs_set_str(h, "ssid", ssid);
    nvs_set_str(h, "pass", pass ? pass : "");
    nvs_commit(h);
    nvs_close(h);

    xSemaphoreTake(s_lock, portMAX_DELAY);
    wifi_config_t sta = { 0 };
    esp_wifi_get_config(WIFI_IF_STA, &sta);
    if (strncmp((char *)sta.sta.ssid, ssid, sizeof(sta.sta.ssid)) != 0) {
        static_ip_clear();    // другая сеть — постоянный адрес от старой не подойдёт
        static_ip_apply();
    }
    memset(sta.sta.ssid, 0, sizeof(sta.sta.ssid));
    memset(sta.sta.password, 0, sizeof(sta.sta.password));
    strlcpy((char *)sta.sta.ssid, ssid, sizeof(sta.sta.ssid));
    strlcpy((char *)sta.sta.password, pass ? pass : "", sizeof(sta.sta.password));
    s_have_creds = true;
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &sta);
    app_state_t *st = app_state_lock();
    strlcpy(st->ssid, ssid, sizeof(st->ssid));
    if (!s_ap_on) st->mode = NET_CONNECTING;
    app_state_unlock();
    s_connect_start_ms = app_millis();
    try_connect();
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

void wifi_mgr_forget(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "ssid");
        nvs_erase_key(h, "pass");
        nvs_commit(h);
        nvs_close(h);
    }
    static_ip_clear();        // другая сеть — адрес снова автоматически
    static_ip_apply();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_have_creds = false;
    esp_wifi_disconnect();
    app_state_lock()->ssid[0] = 0;
    app_state_unlock();
    ap_enable(true);
    set_mode_state(NET_SETUP_AP);
    xSemaphoreGive(s_lock);
}

void wifi_mgr_start_setup_ap(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    ap_enable(true);
    // если сеть уже есть — точка доступа поработает 5 минут, потом погаснет
    if (s_connected) s_connect_start_ms = app_millis() + 5 * 60 * 1000 - AP_OFF_DELAY_MS;
    else set_mode_state(NET_SETUP_AP);
    xSemaphoreGive(s_lock);
}

static void json_str(char **p, char *end, const char *s)
{
    // строка JSON с экранированием
    if (*p < end) *(*p)++ = '"';
    for (; *s && *p < end - 2; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { *(*p)++ = '\\'; *(*p)++ = c; }
        else if (c < 0x20) { /* пропускаем */ }
        else *(*p)++ = c;
    }
    if (*p < end) *(*p)++ = '"';
}

int wifi_mgr_scan_json(char *buf, size_t size)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_scanning = true;
    wifi_scan_config_t sc = { .show_hidden = false };
    esp_err_t err = esp_wifi_scan_start(&sc, true);
    s_scanning = false;
    if (err != ESP_OK) { xSemaphoreGive(s_lock); return -1; }
    uint16_t n = 20;
    wifi_ap_record_t *recs = calloc(n, sizeof(wifi_ap_record_t));
    if (!recs) { xSemaphoreGive(s_lock); return -1; }
    esp_wifi_scan_get_ap_records(&n, recs);
    xSemaphoreGive(s_lock);

    char *p = buf, *end = buf + size - 1;
    *p++ = '[';
    int count = 0;
    for (int i = 0; i < n && p < end - 120; i++) {
        if (!recs[i].ssid[0]) continue;
        bool dup = false;   // одинаковые сети (несколько роутеров) показываем один раз
        for (int j = 0; j < i; j++) if (!strcmp((char *)recs[i].ssid, (char *)recs[j].ssid)) { dup = true; break; }
        if (dup) continue;
        if (count++) *p++ = ',';
        p += snprintf(p, end - p, "{\"ssid\":");
        json_str(&p, end, (char *)recs[i].ssid);
        p += snprintf(p, end - p, ",\"rssi\":%d,\"open\":%s}", recs[i].rssi,
                      recs[i].authmode == WIFI_AUTH_OPEN ? "true" : "false");
    }
    *p++ = ']';
    *p = 0;
    free(recs);
    return p - buf;
}

// Без Bluetooth и от USB — Wi-Fi без экономии энергии (файлы быстрее). На батарее экономия
// нужна всегда: без неё батарея садилась ~1 % в минуту. С Bluetooth экономия обязательна.
void wifi_mgr_power_poll(void)
{
    if (s_soft) return;
    app_state_t *st = app_state_lock();
    bool usb = st->usb_power;
    app_state_unlock();
    int want = (!ble_enabled() && usb) ? 1 : 0;
    if (want == s_ps_last) return;
    if (esp_wifi_set_ps(want ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM) == ESP_OK) s_ps_last = want;
}
