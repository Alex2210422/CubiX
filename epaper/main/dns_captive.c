#include "dns_captive.h"
#include <string.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "esp_log.h"

static const char *TAG = "dns";
static volatile bool s_run = false;
static TaskHandle_t s_task = NULL;

#define AP_IP_0 192
#define AP_IP_1 168
#define AP_IP_2 4
#define AP_IP_3 1

static void dns_task(void *arg)
{
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) { s_task = NULL; vTaskDelete(NULL); return; }
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "bind failed");
        close(sock); s_task = NULL; vTaskDelete(NULL); return;
    }
    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    uint8_t buf[512];
    while (s_run) {
        struct sockaddr_in from; socklen_t fl = sizeof(from);
        int n = recvfrom(sock, buf, sizeof(buf) - 16, 0, (struct sockaddr *)&from, &fl);
        if (n < 12) continue;
        if (buf[2] & 0x80) continue;                 // это ответ, а не вопрос
        uint16_t qd = (buf[4] << 8) | buf[5];
        if (qd < 1) continue;
        // конец первого вопроса
        int p = 12;
        while (p < n && buf[p] != 0) p += buf[p] + 1;
        p += 5;                                       // 0 + QTYPE + QCLASS
        if (p > n) continue;
        uint16_t qtype = (buf[p - 4] << 8) | buf[p - 3];
        // заголовок ответа
        buf[2] = 0x84 | (buf[2] & 0x01);              // QR=1, AA=1, RD как было
        buf[3] = 0x80;                                // RA=1, RCODE=0
        buf[4] = 0; buf[5] = 1;                       // один вопрос
        buf[8] = 0; buf[9] = 0; buf[10] = 0; buf[11] = 0;
        int len = p;
        if (qtype == 1) {                             // A-запрос -> наш IP
            buf[6] = 0; buf[7] = 1;
            uint8_t ans[] = { 0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4, AP_IP_0, AP_IP_1, AP_IP_2, AP_IP_3 };
            memcpy(buf + p, ans, sizeof(ans));
            len += sizeof(ans);
        } else {                                      // остальное — пустой ответ
            buf[6] = 0; buf[7] = 0;
        }
        sendto(sock, buf, len, 0, (struct sockaddr *)&from, fl);
    }
    close(sock);
    s_task = NULL;
    vTaskDelete(NULL);
}

void dns_captive_start(void)
{
    s_run = true;
    if (s_task) return;
    xTaskCreate(dns_task, "dns", 3072, NULL, 4, &s_task);
}

void dns_captive_stop(void)
{
    s_run = false;
}
