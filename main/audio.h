// Звук через кодек ES8311 и динамик кубика. Сигналы рисуются кодом (синтез), файлы не нужны.
#pragma once
#include <stdbool.h>

// Встроенные звуки. Нарисованные кодом: Classic (будильник «бип-бип») и Bell (уведомление).
// Записанные — в самой прошивке, по имени: уведомления Io, Rhea, Tethys; будильник Timer, Argon.
#define AUDIO_CLASSIC 0       // будильник
#define AUDIO_BELL 1          // уведомления и «файл получен»
#define AUDIO_SOUND_COUNT 2
#define AUDIO_NAME_MAX 48     // имя звука с нулём на конце

// Проиграть сигнал, нарисованный кодом. loop: повторять, пока не вызовут audio_stop() (будильник),
// громкость нарастает; иначе — один раз, чтобы послушать.
bool audio_play(int sound, bool loop);
// Записанный звук по имени (Io, Timer…); пустое или неизвестное имя — сигнал fallback.
bool audio_play_file(const char *name, int fallback, bool loop);
bool audio_name_ok(const char *name);
void audio_stop(void);
bool audio_busy(void);
// Кодек динамика (открывается один раз) — им же играет экран «Files»
void *audio_codec(void);
// Громкость звуков уведомлений и «Файл получен», 10..100 % (хранится в NVS)
int  audio_ntf_volume(void);
bool audio_set_ntf_volume(int pct);
// Громкость будильника, 10..100 %: до неё он плавно нарастает (хранится в NVS)
int  audio_alarm_volume(void);
bool audio_set_alarm_volume(int pct);
// «Sound off»: кубик молчит совсем — уведомления, «файл получен», будильник (он только мигает экраном).
// Кнопка ▶ на веб-странице играет всё равно — это проба звука по просьбе.
bool audio_muted(void);
void audio_set_muted(bool on);
