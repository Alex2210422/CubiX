// Табло «следующий порт и ETA». Одна запись на двух платах: её правят на странице кубика или e-Paper,
// новее та, у которой больше rev. Копию кубику передаёт и забирает e-Paper (sync.c).
// Файлы eta.c и eta.h одинаковые в main/ и epaper/main/.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "cJSON.h"

#define ETA_PORT_MAX  28
#define ETA_PORTS_MAX 241

typedef struct {
    uint32_t rev;                 // номер последнего изменения, 0 — ещё не пользовались
    bool on;                      // показывать табло вместо часов
    bool only;                    // «Только ETA»: часы, календарь и QR скрыты
    bool slp;                     // «От аккумулятора»: e-Paper спит и просыпается раз в iv минут
    uint8_t iv;                   // 15, 30 или 60
    uint8_t sty;                  // что крупно: 0 — время, 1 — дата и время поровну, 2 — дата
    bool pil;                     // ETA на лоцманскую станцию: сверху «PILOT STATION», а не «NEXT PORT»
    char port[ETA_PORT_MAX];      // латиница: других букв в шрифте экрана нет
    char eta[17];                 // «2026-12-28T06:00» — как ввели, без пересчёта поясов; пусто — не задано
    int64_t upd;                  // когда изменили порт или время (UTC), 0 — часы не стояли
    char ports[ETA_PORTS_MAX];    // список портов через «|»
} eta_t;

void eta_init(void);                                   // после nvs_flash_init
void eta_get(eta_t *out);
// Правка со страницы: param(ctx, ключ, куда, размер) достаёт параметры on, port, eta, only, slp, iv, sty, pil, ports.
// С параметрами rev и upd это копия со второй платы: берём, только если она новее. false — неверные значения.
bool eta_apply(bool (*param)(void *ctx, const char *key, char *out, size_t size), void *ctx);
void eta_json(cJSON *parent);                          // раздел "eta"
bool eta_from_json(const cJSON *o);                    // копия кубика; true — у нас новее, её надо отдать кубику
bool eta_parse(const char *s, int *y, int *mo, int *d, int *h, int *mi);
