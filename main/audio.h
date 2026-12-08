// Звук через кодек ES8311 и динамик кубика. Сигналы рисуются кодом (синтез), файлы не нужны.
#pragma once
#include <stdbool.h>

#define AUDIO_SOUND_COUNT 11  // 0 Classic, 1 Buzzer, 2 Siren, 3 Chime, 4 Marimba, 5 Dawn,
                              // 6 Ping, 7 Drop, 8 Chime3, 9 Pop, 10 Bell (короткие — для уведомлений)
#define AUDIO_ALARM_SOUNDS 6  // для будильника — первые шесть
#define AUDIO_PING 6          // первый из звуков уведомлений
#define AUDIO_NTF_COUNT 5

// Проиграть сигнал. loop: повторять, пока не вызовут audio_stop() (будильник), громкость нарастает;
// иначе — один раз (около 3 секунд), чтобы послушать.
bool audio_play(int sound, bool loop);
void audio_stop(void);
bool audio_busy(void);
// Громкость звуков уведомлений и «Файл получен», 10..100 % (хранится в NVS)
int  audio_ntf_volume(void);
bool audio_set_ntf_volume(int pct);
// «Sound off»: кубик молчит совсем — уведомления, «файл получен», будильник (он только мигает экраном).
// Кнопка ▶ на веб-странице играет всё равно — это проба звука по просьбе.
bool audio_muted(void);
void audio_set_muted(bool on);
