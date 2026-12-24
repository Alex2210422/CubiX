// Синхронизация файлов с кубиком CubiX по общей сети Wi-Fi. Вся работа — на этой плате:
// она находит кубик, отмечается у него («я на связи») и копирует новые и изменённые файлы в обе стороны.
// Удаления не переносятся: удалил здесь — на кубике файл остаётся (и обратно сам не возвращается).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define SYNC_HOST_MAX 40

typedef struct {
    bool on;                     // синхронизация включена (общая настройка с кубиком)
    int  iv;                     // минуты между проверками; 0 — сразу после изменений
    char host[SYNC_HOST_MAX];    // адрес кубика; пусто — искать самой
    bool conn;                   // кубик на связи
    int  seen_s;                 // сколько секунд назад отвечал, -1 — ещё ни разу
    char ip[SYNC_HOST_MAX];      // где нашли
    char ver[32];                // версия его прошивки
    int64_t last;                // когда последний раз сверяли файлы (UTC), 0 — ни разу
    const char *state;           // "", "work", "ok" или код ошибки (см. страницу)
    int  copied;                 // сколько файлов скопировано в последний раз
} sync_info_t;

void sync_start(void);
void sync_get(sync_info_t *out);
bool sync_set(bool on, int iv, const char *host);     // host NULL — не менять
void sync_now(void);
