#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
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
#include <stdio.h>
#include "esp_heap_caps.h"
#include "media.h"

#define AUDIO_MIN_FREE  12000   // меньше — динамик (I2S + буферы ~10 КБ) не создаём, звук пропускаем
#define AUDIO_MIN_BLOCK 4000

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
static const note_t S_BELL1[] = {          // один колокольчик
    { 2093, 2093, 700, W_BELL, 320 },
};

// Сигналы, которые рисует код: Classic (будильник «бип-бип») и Bell (уведомление)
static const struct { const note_t *n; int cnt; float v0; int ramp_s; } SOUNDS[AUDIO_SOUND_COUNT] = {
    { S_CLASSIC, sizeof(S_CLASSIC) / sizeof(note_t), 0.45f, 30 },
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

static volatile int s_avol = -1;           // громкость будильника, % (NVS "audio"/"avol")

static int avol(void)
{
    if (s_avol < 0) {
        int v = 100;
        nvs_handle_t h;
        if (nvs_open("audio", NVS_READONLY, &h) == ESP_OK) {
            uint8_t u;
            if (nvs_get_u8(h, "avol", &u) == ESP_OK && u >= 10 && u <= 100) v = u;
            nvs_close(h);
        }
        s_avol = v;
    }
    return s_avol;
}

int audio_alarm_volume(void) { return avol(); }

bool audio_set_alarm_volume(int pct)
{
    if (pct < 10 || pct > 100) return false;
    s_avol = pct;
    nvs_handle_t h;
    if (nvs_open("audio", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "avol", (uint8_t)pct);
        nvs_commit(h);
        nvs_close(h);
    }
    return true;
}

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
static char s_req_file[AUDIO_NAME_MAX];     // звук из прошивки (Io, Timer…) или пусто — нарисованный кодом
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
    bool shortsnd = idx == AUDIO_BELL;             // звук уведомлений: один раз, своей громкостью
    // уведомления — на полный уровень, умноженный на громкость со страницы (раньше было ~40 %)
    // будильник нарастает от своей доли до громкости будильника; проба будильника — сразу на ней
    const float top = shortsnd ? 1.0f : avol() / 100.0f;
    float v0 = loop ? SOUNDS[idx].v0 : shortsnd ? nvol() / 100.0f : top;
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
            float g = loop ? top * fminf(1.0f, v0 + (1.0f - v0) * total / ramp) : v0;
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

// ---------------------------------------------------------------- звуки из прошивки
// Записанные звуки лежат в самой прошивке (флеш), сжатые: короткие — mu-law (8 бит), длинный Argon —
// IMA ADPCM (4 бита). Перед игрой звук распаковывается во внешнюю память (PSRAM) и играет оттуда:
// ни карта, ни внутренняя память не нужны, запинок нет. Последний короткий звук (обычно уведомление)
// остаётся распакованным; будильник распаковывается перед звонком и потом освобождается.
#define FILE_PREVIEW_MS 6000                         // один раз (уведомление, проба) — не дольше 6 с

#define SND_EXT(n) extern const uint8_t n##_start[] asm("_binary_" #n "_ima_start"); \
                   extern const uint8_t n##_end[] asm("_binary_" #n "_ima_end");
SND_EXT(io) SND_EXT(rhea) SND_EXT(tethys) SND_EXT(timer) SND_EXT(argon)
typedef struct { const char *name; const uint8_t *start, *end; bool alarm; } bsnd_t;
static const bsnd_t BUILTIN[] = {
    { "Io",     io_start,     io_end,     false },
    { "Rhea",   rhea_start,   rhea_end,   false },
    { "Tethys", tethys_start, tethys_end, false },
    { "Timer",  timer_start,  timer_end,  true },
    { "Argon",  argon_start,  argon_end,  true },
};
#define BUILTIN_N (sizeof(BUILTIN) / sizeof(BUILTIN[0]))

typedef struct { const bsnd_t *b; int16_t *pcm; uint32_t n; } snd_t;
static snd_t s_short, s_long;                        // короткий (уведомление) и будильник

static const bsnd_t *builtin_find(const char *name)
{
    if (!name || !name[0]) return NULL;
    for (size_t i = 0; i < BUILTIN_N; i++)
        if (strcmp(BUILTIN[i].name, name) == 0) return &BUILTIN[i];
    return NULL;
}

bool audio_name_ok(const char *name) { return builtin_find(name) != NULL; }

static void snd_free(snd_t *c)
{
    heap_caps_free(c->pcm);
    memset(c, 0, sizeof(*c));
}

static int16_t ulaw_dec(uint8_t u)
{
    u = ~u;
    int x = ((((u & 0x0F) << 3) + 0x84) << ((u >> 4) & 7)) - 0x84;
    return (int16_t)((u & 0x80) ? -x : x);
}

static const int16_t IMA_STEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
    1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
    7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};
static const int8_t IMA_IDX[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };

// Распаковать звук из прошивки в PSRAM. Заголовок: число отсчётов (4 байта), формат (1 — ADPCM, 2 — mu-law), 3 байта запаса.
static bool snd_load(snd_t *c, const bsnd_t *b)
{
    snd_free(c);
    if (b->end - b->start < 8) return false;
    const uint8_t *h = b->start, *d = b->start + 8;
    uint32_t n = h[0] | (h[1] << 8) | (h[2] << 16) | ((uint32_t)h[3] << 24);
    int fmt = h[4];
    size_t have = b->end - d;
    if (fmt == 2 && n > have) n = have;
    if (fmt == 1 && n > have * 2) n = have * 2;
    if (n < 2 || (fmt != 1 && fmt != 2)) return false;
    int16_t *pcm = heap_caps_malloc(n * 2, MALLOC_CAP_SPIRAM);
    if (!pcm) { ESP_LOGW(TAG, "No memory for sound %s", b->name); return false; }
    if (fmt == 2) {
        for (uint32_t i = 0; i < n; i++) pcm[i] = ulaw_dec(d[i]);
    } else {
        int pred = 0, idx = 0;
        for (uint32_t i = 0; i < n; i++) {
            int code = (d[i >> 1] >> (4 * (i & 1))) & 15;
            int step = IMA_STEP[idx], vp = step >> 3;
            if (code & 4) vp += step;
            if (code & 2) vp += step >> 1;
            if (code & 1) vp += step >> 2;
            pred += (code & 8) ? -vp : vp;
            pred = pred < -32768 ? -32768 : pred > 32767 ? 32767 : pred;
            idx += IMA_IDX[code & 7];
            idx = idx < 0 ? 0 : idx > 88 ? 88 : idx;
            pcm[i] = (int16_t)pred;
        }
    }
    c->b = b; c->pcm = pcm; c->n = n;
    return true;
}

// Играть из памяти: один раз (не дольше 6 с) или по кругу, нарастая до громкости будильника за 30 с
static void play_pcm(const snd_t *c, bool loop)
{
    const int16_t *pcm = c->pcm;
    const uint32_t n = c->n;
    const float top = c->b->alarm ? avol() / 100.0f : 1.0f;
    float v0 = loop ? 0.55f : c->b->alarm ? top : nvol() / 100.0f;
    float ramp = 30.0f * RATE;
    uint32_t total = 0, p = 0, limit = loop ? UINT32_MAX : (uint32_t)RATE * FILE_PREVIEW_MS / 1000;
    bool fade = false;
    int fade_left = RATE / 40;
    while (true) {
        for (int i = 0; i < CHUNK; i++) {
            int16_t smp = 0;
            if (p < n) smp = pcm[p++];
            else if (loop) { p = 0; smp = pcm[p++]; }
            float g = loop ? top * fminf(1.0f, v0 + (1.0f - v0) * total / ramp) : v0;
            g *= g;
            if (fade) g *= (float)fade_left / (RATE / 40);
            int16_t v = (int16_t)(smp * g);
            s_buf[i * 2] = v;
            s_buf[i * 2 + 1] = v;
            total++;
            if (fade && fade_left > 0) fade_left--;
        }
        esp_codec_dev_write(s_dev, s_buf, sizeof(s_buf));
        if (fade && fade_left <= 0) break;
        if (!loop && p >= n) break;
        if (!fade && (s_stop || total >= limit)) fade = true;            // плавно гасим ~25 мс
    }
    memset(s_buf, 0, sizeof(s_buf));
    esp_codec_dev_write(s_dev, s_buf, sizeof(s_buf));
}

// Звук из прошивки — распакованным в памяти (если ещё не там): короткий — в постоянное место, будильник — во второе
static const snd_t *snd_get(const char *name, bool loop)
{
    const bsnd_t *b = builtin_find(name);
    if (!b) return NULL;
    snd_t *c = loop ? &s_long : &s_short;
    if (c->pcm && c->b == b) return c;
    return snd_load(c, b) ? c : NULL;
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
            char file[AUDIO_NAME_MAX];
            memcpy(file, s_req_file, sizeof(file));
            file[AUDIO_NAME_MAX - 1] = 0;
            s_req_sound = -1;
            s_stop = false;
            const snd_t *snd = file[0] ? snd_get(file, loop) : NULL;   // нет такого — нарисованный кодом
            // первый звук создаёт динамик (I2S и его буферы, ~14 КБ внутренней памяти). Если её мало (Bluetooth + Wi-Fi),
            // лучше промолчать, чем упасть: будильник всё равно показывается на экране
            if (!s_dev && (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < AUDIO_MIN_FREE ||
                           heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA) < AUDIO_MIN_BLOCK)) {
                ESP_LOGW(TAG, "Sound skipped: not enough memory (free %u B, largest %u B)",
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                         (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
                break;
            }
            if (!audio_codec()) { ESP_LOGE(TAG, "Speaker codec init failed"); break; }
            esp_codec_dev_sample_info_t fs = { .sample_rate = RATE, .channel = 2, .bits_per_sample = 16 };
            if (esp_codec_dev_open(s_dev, &fs) != ESP_CODEC_DEV_OK) { ESP_LOGE(TAG, "Codec open failed"); break; }
            esp_codec_dev_set_out_vol(s_dev, CODEC_VOL);
            if (snd) {
                ESP_LOGI(TAG, "Play %s%s", file, loop ? " (alarm)" : "");
                play_pcm(snd, loop);
            } else {
                ESP_LOGI(TAG, "Play sound %d%s", idx, loop ? " (alarm)" : "");
                play(idx, loop);
            }
            esp_codec_dev_close(s_dev);
            if (loop) snd_free(&s_long);                 // будильник отзвонил — память обратно
        }
        s_busy = false;
    }
}

// Задача звука выше экрана и веб-сервера: анимации и передача файлов не должны рвать звук
#define AUDIO_TASK_PRIO 10
static bool task_ok(void)
{
    // стек во внешней памяти (PSRAM): внутренняя нужна Bluetooth и Wi-Fi
    if (!s_task && xTaskCreateWithCaps(audio_task, "audio", 4096, NULL, AUDIO_TASK_PRIO, &s_task, MALLOC_CAP_SPIRAM) != pdPASS) {
        s_task = NULL;
        return false;
    }
    return true;
}

void *audio_codec(void)
{
    if (!s_dev) s_dev = bsp_audio_codec_speaker_init();
    return s_dev;
}

bool audio_play_file(const char *name, int fallback, bool loop)
{
    if (fallback < 0 || fallback >= AUDIO_SOUND_COUNT) return false;
    // играет файл с экрана «Files»: уведомления молчат, будильник его останавливает
    if (media_playing()) {
        if (!loop) return true;
        media_stop();
    }
    if (!task_ok()) return false;
    snprintf(s_req_file, sizeof(s_req_file), "%s", name && audio_name_ok(name) ? name : "");
    s_req_loop = loop;
    s_req_sound = fallback;
    s_stop = true;
    s_busy = true;
    xTaskNotifyGive(s_task);
    return true;
}

bool audio_play(int sound, bool loop)
{
    return audio_play_file(NULL, sound, loop);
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
