#pragma once
#include <stdbool.h>

#define AUDIO_NAME_MAX 16

// Проиграть звук один раз: "Io", "Rhea", "Tethys" или "" — Bell. volume 10..100. Если уже играет — ничего не делает.
void audio_play(const char *name, int volume);
bool audio_name_ok(const char *name);
