#pragma once
#include <stddef.h>
// Копия лога (то же, что видно по кабелю) в кольцевом буфере во внешней памяти (PSRAM).
void logbuf_init(void);                              // самым первым в app_main
size_t logbuf_copy(char *out, size_t max);           // весь лог с момента запуска (старое вытесняется)
// Предупреждения и ошибки, ещё не записанные в журнал на карте; забирает и очищает
size_t logbuf_take_warnings(char *out, size_t max);
