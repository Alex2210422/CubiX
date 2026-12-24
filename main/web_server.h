#pragma once
#include "esp_err.h"
esp_err_t web_server_start(void);
#include <stdint.h>
void web_recent_add(const char *rel, uint32_t size);   // файл с компьютера (MTP) — в «Just received»
// Общее для других файлов с запросами страницы (peer.c)
#include <stdbool.h>
#include <stddef.h>
#include "esp_http_server.h"
#include "cJSON.h"
bool web_param(httpd_req_t *req, const char *key, char *out, size_t size);
esp_err_t web_send_json(httpd_req_t *req, cJSON *root);
esp_err_t web_send_err(httpd_req_t *req, const char *status, const char *msg);
esp_err_t web_send_ok(httpd_req_t *req);
