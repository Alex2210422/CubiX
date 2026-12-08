// Звук: кодек ES8311 (драйвер из BSP Waveshare) + синтез сигналов будильника.
// Каждый сигнал — короткая «партитура» из нот, которую задача audio проигрывает по кругу.
#include "audio.h"
#include <math.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "bsp/esp-bsp.h"
#include "esp_codec_dev.h"
#include "nvs.h"

static const char *TAG = "audio";

#define RATE        16000
#define CHUNK       256                 // кадров за одну запись (16 мс)
#define CODEC_VOL   100                 // громкость кодека (максимум, как в демо Waveshare); нарастание — в цифре
#define TWO_PI      6.28318530718f

enum { W_SQ, W_SINE, W_BELL, W_MARIMBA };

typedef struct {
    uint16_t f0, f1;     // частота в начале и в конце ноты, Гц (0 — пауза)
    uint16_t ms;         // длительность
    uint8_t wave;
    uint16_t decay;      // затухание, мс (0 — ровный звук)
} note_t;

#define REST(ms) { 0, 0, ms, 0, 0 }
#define BEEP(f, ms) { f, f, ms, W_SQ, 0 }

static const note_t S_CLASSIC[] = {
    BEEP(2048, 90), REST(70), BEEP(2048, 90), REST(70), BEEP(2048, 90), REST(70), BEEP(2048, 90), REST(600),
};
static const note_t S_BUZZER[] = {
    BEEP(2700, 45), REST(35), BEEP(2700, 45), REST(35), BEEP(2700, 45), REST(35), BEEP(2700, 45), REST(35),
    BEEP(2700, 45), REST(35), BEEP(2700, 45), REST(35), BEEP(2700, 45), REST(35), BEEP(2700, 45), REST(350),
};
static const note_t S_SIREN[] = {
    { 650, 1500, 600, W_SQ, 0 }, { 1500, 650, 600, W_SQ, 0 },
};
static const note_t S_CHIME[] = {
    { 1319, 1319, 700, W_BELL, 900 }, { 1047, 1047, 1800, W_BELL, 1200 }, REST(900),
};
static const note_t S_MARIMBA[] = {
    { 784, 784, 220, W_MARIMBA, 180 }, { 659, 659, 220, W_MARIMBA, 180 }, { 523, 523, 220, W_MARIMBA, 180 },
    { 659, 659, 220, W_MARIMBA, 180 }, { 784, 784, 220, W_MARIMBA, 180 }, { 1047, 1047, 700, W_MARIMBA, 320 },
    REST(1300),
};
static const note_t S_DAWN[] = {
    { 523, 523, 700, W_SINE, 900 }, { 587, 587, 700, W_SINE, 900 }, { 659, 659, 700, W_SINE, 900 },
    { 784, 784, 700, W_SINE, 900 }, { 880, 880, 1100, W_SINE, 1200 }, { 784, 784, 700, W_SINE, 900 },
    { 659, 659, 700, W_SINE, 900 }, { 587, 587, 1400, W_SINE, 1400 }, REST(600),
};

static const note_t S_PING[] = {           // «пим» — пришло уведомление
    { 1760, 1760, 90, W_BELL, 120 }, { 2349, 2349, 260, W_BELL, 160 },
};

static const note_t S_DROP[] = {           // «капля»: быстрый спад тона
    { 1900, 700, 70, W_SINE, 90 }, { 1100, 1100, 180, W_SINE, 90 },
};
static const note_t S_CHIME3[] = {         // три ноты вверх
    { 1047, 1047, 110, W_BELL, 160 }, { 1319, 1319, 110, W_BELL, 160 }, { 1568, 1568, 380, W_BELL, 260 },
};
static const note_t S_POP[] = {            // пузырёк: короткий подъём тона
    { 350, 1100, 45, W_SINE, 40 }, REST(40), { 500, 1500, 45, W_SINE, 40 },
};
static const note_t S_BELL1[] = {          // один колокольчик
    { 2093, 2093, 700, W_BELL, 320 },
};

static const struct { const note_t *n; int cnt; float v0; int ramp_s; } SOUNDS[AUDIO_SOUND_COUNT] = {
    { S_CLASSIC, sizeof(S_CLASSIC) / sizeof(note_t), 0.45f, 30 },
    { S_BUZZER,  sizeof(S_BUZZER) / sizeof(note_t),  0.45f, 30 },
    { S_SIREN,   sizeof(S_SIREN) / sizeof(note_t),   0.45f, 30 },
    { S_CHIME,   sizeof(S_CHIME) / sizeof(note_t),   0.30f, 45 },
    { S_MARIMBA, sizeof(S_MARIMBA) / sizeof(note_t), 0.30f, 45 },
    { S_DAWN,    sizeof(S_DAWN) / sizeof(note_t),    0.10f, 90 },
    { S_PING,    sizeof(S_PING) / sizeof(note_t),    0.60f, 1 },
    { S_DROP,    sizeof(S_DROP) / sizeof(note_t),    0.65f, 1 },
    { S_CHIME3,  sizeof(S_CHIME3) / sizeof(note_t),  0.60f, 1 },
    { S_POP,     sizeof(S_POP) / sizeof(note_t),     0.70f, 1 },
    { S_BELL1,   sizeof(S_BELL1) / sizeof(note_t),   0.55f, 1 },
};

static TaskHandle_t s_task;
static esp_codec_dev_handle_t s_dev;
static volatile int s_nvol = -1;           // громкость уведомлений, % (NVS "audio"/"nvol"), -1 — не прочитана

static int nvol(void)
{
    if (s_nvol < 0) {
        int v = 100;
        nvs_handle_t h;
        if (nvs_open("audio", NVS_READONLY, &h) == ESP_OK) {
            uint8_t u;
            if (nvs_get_u8(h, "nvol", &u) == ESP_OK && u >= 10 && u <= 100) v = u;
            nvs_close(h);
        }
        s_nvol = v;
    }
    return s_nvol;
}

int audio_ntf_volume(void) { return nvol(); }

static volatile int s_mute = -1;           // «Sound off» из шторки (NVS "audio"/"mute"), -1 — не прочитано

bool audio_muted(void)
{
    if (s_mute < 0) {
        int v = 0;
        nvs_handle_t h;
        if (nvs_open("audio", NVS_READONLY, &h) == ESP_OK) {
            uint8_t u;
            if (nvs_get_u8(h, "mute", &u) == ESP_OK) v = u ? 1 : 0;
            nvs_close(h);
        }
        s_mute = v;
    }
    return s_mute == 1;
}

void audio_set_muted(bool on)
{
    s_mute = on ? 1 : 0;
    if (on) audio_stop();                  // сразу глушим, что играет (и будильник тоже)
    nvs_handle_t h;
    if (nvs_open("audio", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "mute", on ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool audio_set_ntf_volume(int pct)
{
    if (pct < 10 || pct > 100) return false;
    s_nvol = pct;
    nvs_handle_t h;
    if (nvs_open("audio", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "nvol", (uint8_t)pct);
        nvs_commit(h);
        nvs_close(h);
    }
    return true;
}

static volatile int s_req_sound = -1;
static volatile bool s_req_loop;
static volatile bool s_stop;
static volatile bool s_busy;
static int16_t s_buf[CHUNK * 2];

static float wave_sample(int wave, float ph, float t_ms)
{
    float s = sinf(ph);
    switch (wave) {
    case W_SQ:          // «мягкий» меандр: основной тон + нечётные гармоники
        return 0.75f * (s + sinf(3 * ph) / 3 + sinf(5 * ph) / 5 + sinf(7 * ph) / 7);
    case W_BELL:        // колокольчик: неровный обертон, который гаснет быстрее
        return 0.7f * s + 0.3f * sinf(2.76f * ph) * expf(-t_ms / 250.0f);
    case W_MARIMBA:     // дерево: короткий яркий удар четвёртой гармоникой
        return 0.8f * s + 0.2f * sinf(4 * ph) * expf(-t_ms / 60.0f);
    default:
        return s;
    }
}

// Проиграть сигнал. Возвращает, когда закончился или его остановили.
static void play(int idx, bool loop)
{
    const note_t *n = SOUNDS[idx].n;
    int cnt = SOUNDS[idx].cnt;
    bool shortsnd = idx >= AUDIO_PING;             // звуки уведомлений: один раз, своей громкостью
    // уведомления — на полный уровень, умноженный на громкость со страницы (раньше было ~40 %)
    float v0 = loop ? SOUNDS[idx].v0 : shortsnd ? nvol() / 100.0f : 0.8f;
    float ramp = loop ? SOUNDS[idx].ramp_s * (float)RATE : 1;
    uint32_t total = 0;                             // проиграно кадров
    uint32_t limit = loop ? UINT32_MAX : RATE * 4;  // прослушивание — до 4 с (но хотя бы одна нота)
    float ph = 0;
    int ni = 0;
    uint32_t nf = 0;                                // кадр внутри ноты
    bool fade = false;
    int fade_left = RATE / 40;
    while (true) {
        for (int i = 0; i < CHUNK; i++) {
            const note_t *x = &n[ni];
            uint32_t len = (uint32_t)x->ms * RATE / 1000;
            float out = 0;
            if (x->f0) {
                float t = (float)nf / len;
                float f = x->f0 + (x->f1 - x->f0) * t;
                float t_ms = nf * 1000.0f / RATE;
                ph += TWO_PI * f / RATE;
                if (ph > TWO_PI) ph -= TWO_PI;
                float env = x->decay ? expf(-t_ms / x->decay) : 1.0f;
                float a = fminf(1.0f, t_ms / 5.0f);                     // мягкое начало (без щелчка)
                float r = fminf(1.0f, (x->ms - t_ms) / 5.0f);           // и конец
                out = wave_sample(x->wave, ph, t_ms) * env * a * (r > 0 ? r : 0);
            }
            float g = loop ? fminf(1.0f, v0 + (1.0f - v0) * total / ramp) : v0;
            g *= g;                                                    // на слух громкость ~ квадрат
            if (fade) g *= (float)fade_left / (RATE / 40);
            int16_t v = (int16_t)(out * g * 30000.0f);
            s_buf[i * 2] = v;
            s_buf[i * 2 + 1] = v;
            total++;
            if (++nf >= len) {
                nf = 0;
                ph = 0;
                if (++ni >= cnt) { ni = 0; if (!loop && (total >= RATE * 2 || shortsnd)) limit = total; }
            }
            if (fade && fade_left > 0) fade_left--;
        }
        esp_codec_dev_write(s_dev, s_buf, sizeof(s_buf));
        if (fade && fade_left <= 0) break;
        if (!fade && (s_stop || total >= limit)) fade = true;           // плавно гасим ~25 мс
    }
    memset(s_buf, 0, sizeof(s_buf));
    esp_codec_dev_write(s_dev, s_buf, sizeof(s_buf));
}

static void audio_task(void *arg)
{
    // кодек открываем перед каждым звуком; драйвер I2S при этом пишет безвредную ошибку
    // «channel has not been enabled yet» — прячем её, чтобы не засоряла журнал
    esp_log_level_set("i2s_common", ESP_LOG_NONE);
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (s_req_sound >= 0) {
            int idx = s_req_sound;
            bool loop = s_req_loop;
            s_req_sound = -1;
            s_stop = false;
            if (!s_dev) {
                s_dev = bsp_audio_codec_speaker_init();
                if (!s_dev) { ESP_LOGE(TAG, "Speaker codec init failed"); break; }
            }
            esp_codec_dev_sample_info_t fs = { .sample_rate = RATE, .channel = 2, .bits_per_sample = 16 };
            if (esp_codec_dev_open(s_dev, &fs) != ESP_CODEC_DEV_OK) { ESP_LOGE(TAG, "Codec open failed"); break; }
            esp_codec_dev_set_out_vol(s_dev, CODEC_VOL);
            ESP_LOGI(TAG, "Play sound %d%s", idx, loop ? " (alarm)" : "");
            play(idx, loop);
            esp_codec_dev_close(s_dev);
        }
        s_busy = false;
    }
}

bool audio_play(int sound, bool loop)
{
    if (sound < 0 || sound >= AUDIO_SOUND_COUNT) return false;
    if (!s_task && xTaskCreate(audio_task, "audio", 4096, NULL, 6, &s_task) != pdPASS) {
        s_task = NULL;
        return false;
    }
    s_req_loop = loop;
    s_req_sound = sound;
    s_stop = true;                 // текущий сигнал (если играет) уступает новому
    s_busy = true;
    xTaskNotifyGive(s_task);
    return true;
}

void audio_stop(void)
{
    s_req_sound = -1;
    s_stop = true;
}

bool audio_busy(void)
{
    return s_busy;
}
