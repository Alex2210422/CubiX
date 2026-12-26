// CubiX Paper — вторая плата (e-Paper): раз в 10 с отмечается у кубика, сама сверяет и копирует файлы.
// Кубик только помнит, на связи ли она, и общие настройки синхронизации.
#pragma once
#include "esp_http_server.h"
#include "cJSON.h"

void peer_init(void);
void peer_status(cJSON *root);               // раздел "peer" в /api/status
esp_err_t peer_h_ping(httpd_req_t *req);     // POST /api/peer  — отметка от платы
esp_err_t peer_h_set(httpd_req_t *req);      // POST /api/psync — настройки и «Sync now» со страницы кубика
esp_err_t peer_h_eta(httpd_req_t *req);      // POST /api/eta   — табло ETA: со страницы и копия с платы
void peer_cleared(void);                     // карту очистили кнопкой Clear: плата удалит у себя те же файлы
esp_err_t peer_h_tree(httpd_req_t *req);     // GET  /api/tree  — список всех файлов карты
