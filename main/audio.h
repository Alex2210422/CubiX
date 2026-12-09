// Звук через кодек ES8311 и динамик кубика. Сигналы рисуются кодом (синтез), файлы не нужны.
#pragma once
#include <stdbool.h>

// Встроенных звуков два, остальные — свои файлы WAV в папке Sounds на карте.
#define AUDIO_CLASSIC 0       // будильник
#define AUDIO_BELL 1          // уведомления и «файл получен»
#define AUDIO_SOUND_COUNT 2
#define AUDIO_DIR "Sounds"    // папка своих звуков в корне карты
#define AUDIO_NAME_MAX 48     // имя своего звука (без .wav) с нулём на конце

// Проиграть встроенный сигнал. loop: повторять, пока не вызовут audio_stop() (будильник), громкость
// нарастает; иначе — один раз, чтобы послушать.
bool audio_play(int sound, bool loop);
// Свой звук Sounds/<name>.wav; если имени нет, файла нет или он не WAV — встроенный fallback.
bool audio_play_file(const char *name, int fallback, bool loop);
// Заранее положить свой звук уведомления в память кубика (выбрали на странице, после включения)
void audio_preload(const char *name);
// Свои звуки (имена без .wav, по алфавиту) — для страницы
int  audio_list_files(char names[][AUDIO_NAME_MAX], int max);
bool audio_name_ok(const char *name);
void audio_stop(void);
bool audio_busy(void);
// Громкость звуков уведомлений и «Файл получен», 10..100 % (хранится в NVS)
int  audio_ntf_volume(void);
bool audio_set_ntf_volume(int pct);
// «Sound off»: кубик молчит совсем — уведомления, «файл получен», будильник (он только мигает экраном).
// Кнопка ▶ на веб-странице играет всё равно — это проба звука по просьбе.
bool audio_muted(void);
void audio_set_muted(bool on);
