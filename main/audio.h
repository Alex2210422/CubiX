// Звук через кодек ES8311 и динамик кубика. Сигналы рисуются кодом (синтез), файлы не нужны.
#pragma once
#include <stdbool.h>

#define AUDIO_SOUND_COUNT 6   // 0 Classic, 1 Buzzer, 2 Siren, 3 Chime, 4 Marimba, 5 Dawn

// Проиграть сигнал. loop: повторять, пока не вызовут audio_stop() (будильник), громкость нарастает;
// иначе — один раз (около 3 секунд), чтобы послушать.
bool audio_play(int sound, bool loop);
void audio_stop(void);
bool audio_busy(void);
