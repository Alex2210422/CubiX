// Проигрывание файлов с карты (WAV и MP3) через динамик кубика — для экрана «Files».
#pragma once
#include <stdbool.h>

bool media_play(const char *path);     // начать играть файл (что играло — остановить)
void media_stop(void);                 // остановить и дождаться (до ~0,5 с)
void media_pause(bool on);
bool media_paused(void);
bool media_playing(void);              // файл открыт и играет или на паузе
bool media_failed(void);               // не смог открыть/распознать файл
int  media_pos_s(void);                // прошло секунд
int  media_len_s(void);                // длина, с (0 — неизвестно)
int  media_volume(void);               // 0..100 %
void media_set_volume(int pct);
