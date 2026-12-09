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
#include <dirent.h>
#include <strings.h>
#include "storage.h"
#include <sys/stat.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"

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

// Встроенных звуков два (остальные пользователь кладёт своими файлами в папку Sounds)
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
static char s_req_file[AUDIO_NAME_MAX];     // свой звук (имя файла без .wav) или пусто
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

// ---------------------------------------------------------------- свои звуки: WAV из папки Sounds
// Формат: PCM 16 бит, моно или стерео, любая частота (4–96 кГц). Сайт сам переводит MP3/M4A в WAV
// 16 кГц моно; файл, скопированный с компьютера, должен быть WAV.
// Звук целиком загружается во внешнюю память (PSRAM) уже пересчитанным в 16 кГц моно и играет только
// оттуда: карта во время игры не нужна, Wi-Fi и экран не могут его «задушить». Последний короткий звук
// (обычно звук уведомления) остаётся в памяти; будильник загружается перед звонком и потом освобождается.
#define FILE_PREVIEW_MS 6000                         // один раз (уведомление, проба) — не дольше 6 с
#define FILE_ALARM_MS   60000                        // будильник — до минуты, дальше по кругу
#define RAW_BLOCK       (16 * 1024)                  // читаем с карты крупными блоками

typedef struct { char name[AUDIO_NAME_MAX]; int16_t *pcm; uint32_t n; long size; long mtime; } snd_t;
static snd_t s_short, s_long;                        // короткий (уведомление) и будильник
static char s_pre_file[AUDIO_NAME_MAX];              // заранее загрузить этот звук уведомления
static volatile bool s_pre_req;

bool audio_name_ok(const char *name)
{
    size_t n = name ? strlen(name) : 0;
    if (n == 0 || n >= AUDIO_NAME_MAX) return false;
    if (strchr(name, '/') || strchr(name, '\\') || name[0] == '.') return false;
    for (size_t i = 0; i < n; i++) if ((unsigned char)name[i] < 0x20) return false;
    return true;
}

static bool sound_path(const char *name, char *out, size_t size)
{
    const char *root = storage_root();
    if (!root || !audio_name_ok(name)) return false;
    return snprintf(out, size, "%s/" AUDIO_DIR "/%s.wav", root, name) < (int)size;
}

typedef struct { FILE *f; uint32_t data_len; int ch, rate; } wav_t;

static uint32_t rd32le(const uint8_t *b) { return b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t)b[3] << 24); }

static bool wav_open(wav_t *w, const char *path)
{
    memset(w, 0, sizeof(*w));
    w->f = fopen(path, "rb");
    if (!w->f) return false;
    setvbuf(w->f, NULL, _IONBF, 0);
    uint8_t h[12];
    if (fread(h, 1, 12, w->f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) goto bad;
    bool fmt_ok = false;
    while (true) {                                   // ищем куски «fmt » и «data»
        uint8_t c[8];
        if (fread(c, 1, 8, w->f) != 8) goto bad;
        uint32_t len = rd32le(c + 4);
        if (!memcmp(c, "fmt ", 4)) {
            uint8_t f[16];
            if (len < 16 || fread(f, 1, 16, w->f) != 16) goto bad;
            int fmt = f[0] | (f[1] << 8), bits = f[14] | (f[15] << 8);
            w->ch = f[2] | (f[3] << 8);
            w->rate = (int)rd32le(f + 4);
            if ((fmt != 1 && fmt != 0xFFFE) || bits != 16 || w->ch < 1 || w->ch > 2 || w->rate < 4000 || w->rate > 96000) goto bad;
            fmt_ok = true;
            if (len > 16 && fseek(w->f, (len - 16 + 1) & ~1u, SEEK_CUR)) goto bad;
        } else if (!memcmp(c, "data", 4)) {
            if (!fmt_ok) goto bad;
            w->data_len = len;
            return true;
        } else if (fseek(w->f, (len + 1) & ~1u, SEEK_CUR)) goto bad;
    }
bad:
    ESP_LOGW(TAG, "Sound file is not a 16-bit PCM WAV: %s", path);
    fclose(w->f);
    w->f = NULL;
    return false;
}

static void snd_free(snd_t *c)
{
    heap_caps_free(c->pcm);
    memset(c, 0, sizeof(*c));
}

// звук уже в памяти и файл на карте не меняли (карты нет — играем то, что в памяти)
static bool snd_ready(const snd_t *c, const char *name)
{
    if (!c->pcm || strcmp(c->name, name) != 0) return false;
    char path[160];
    struct stat st;
    if (!sound_path(name, path, sizeof(path)) || stat(path, &st) != 0) return true;
    return (long)st.st_size == c->size && (long)st.st_mtime == c->mtime;
}

// Загрузить файл в PSRAM: моно, 16 кГц (линейный пересчёт), не длиннее max_ms
static bool snd_load(snd_t *c, const char *name, uint32_t max_ms)
{
    snd_free(c);
    char path[160];
    struct stat st;
    wav_t w;
    if (!sound_path(name, path, sizeof(path)) || stat(path, &st) != 0 || !wav_open(&w, path)) return false;
    uint32_t t0 = (uint32_t)(esp_timer_get_time() / 1000);
    const int fsz = w.ch * 2;
    uint64_t in_frames = w.data_len / fsz;
    uint64_t out_max = in_frames * RATE / w.rate;
    uint64_t cap = (uint64_t)RATE * max_ms / 1000;
    if (out_max > cap) out_max = cap;
    uint64_t need_in = out_max * w.rate / RATE + 2;       // столько входных кадров хватит
    if (need_in > in_frames) need_in = in_frames;
    int16_t *pcm = out_max >= 2 ? heap_caps_malloc(out_max * 2, MALLOC_CAP_SPIRAM) : NULL;
    int16_t *raw = heap_caps_malloc(RAW_BLOCK, MALLOC_CAP_SPIRAM);
    if (!pcm || !raw) {
        ESP_LOGW(TAG, "No memory for sound %s", name);
        heap_caps_free(pcm); heap_caps_free(raw); fclose(w.f);
        return false;
    }
    // входные кадры (моно) читаем блоками; prev/cur — два соседних отсчёта для пересчёта частоты
    uint64_t in_idx = 0, left = need_in;                  // in_idx — номер следующего входного кадра
    int blk_n = 0, blk_i = 0;
    int16_t prev = 0, cur = 0;
    bool have = false;
    uint32_t o = 0;
    const double step = (double)w.rate / RATE;
    double pos = 0;                                       // позиция выхода во входных кадрах
    while (o < out_max) {
        while (!have || in_idx <= (uint64_t)pos + 1) {    // нужен кадр с номером floor(pos)+1
            if (blk_i >= blk_n) {
                if (!left) goto done;
                uint32_t want = RAW_BLOCK / fsz;
                if (want > left) want = left;
                size_t r = fread(raw, fsz, want, w.f);
                if (!r) goto done;
                left -= r; blk_n = r; blk_i = 0;
            }
            int16_t v = w.ch == 2 ? (int16_t)(((int)raw[2 * blk_i] + raw[2 * blk_i + 1]) / 2) : raw[blk_i];
            blk_i++;
            prev = have ? cur : v;
            cur = v;
            have = true;
            in_idx++;
        }
        double fr = pos - (double)(in_idx - 2);           // prev — кадр in_idx-2, cur — in_idx-1
        if (fr < 0) fr = 0;
        if (fr > 1) fr = 1;
        pcm[o++] = (int16_t)(prev + (cur - prev) * fr);
        pos += step;
    }
done:
    fclose(w.f);
    heap_caps_free(raw);
    if (o < 2) { heap_caps_free(pcm); return false; }
    snprintf(c->name, sizeof(c->name), "%s", name);
    c->pcm = pcm; c->n = o; c->size = (long)st.st_size; c->mtime = (long)st.st_mtime;
    ESP_LOGI(TAG, "Sound %s in memory: %u ms of sound (%d Hz, %d ch), loaded in %u ms", name, (unsigned)(o * 1000ULL / RATE),
             w.rate, w.ch, (unsigned)((uint32_t)(esp_timer_get_time() / 1000) - t0));
    return true;
}

// Играть из памяти: один раз (не дольше 6 с) или по кругу с нарастанием громкости за 30 с (будильник)
static void play_pcm(const int16_t *pcm, uint32_t n, bool loop)
{
    float v0 = loop ? 0.55f : nvol() / 100.0f;
    float ramp = 30.0f * RATE;
    uint32_t total = 0, p = 0, limit = loop ? UINT32_MAX : (uint32_t)RATE * FILE_PREVIEW_MS / 1000;
    bool fade = false;
    int fade_left = RATE / 40;
    while (true) {
        for (int i = 0; i < CHUNK; i++) {
            int16_t smp = 0;
            if (p < n) smp = pcm[p++];
            else if (loop) { p = 0; smp = pcm[p++]; }
            float g = loop ? fminf(1.0f, v0 + (1.0f - v0) * total / ramp) : v0;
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

// Свой звук в память (если ещё не там): короткий — в постоянное место, будильник — во второе
static const snd_t *snd_get(const char *name, bool loop)
{
    snd_t *c = loop ? &s_long : &s_short;
    if (snd_ready(c, name)) return c;
    return snd_load(c, name, loop ? FILE_ALARM_MS : FILE_PREVIEW_MS + 100) ? c : NULL;
}

int audio_list_files(char names[][AUDIO_NAME_MAX], int max)
{
    const char *root = storage_root();
    if (!root) return 0;
    char dir[96];
    snprintf(dir, sizeof(dir), "%s/" AUDIO_DIR, root);
    DIR *d = opendir(dir);
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        size_t l = strlen(e->d_name);
        if (l < 5 || strcasecmp(e->d_name + l - 4, ".wav") || l - 4 >= AUDIO_NAME_MAX) continue;
        memcpy(names[n], e->d_name, l - 4);
        names[n][l - 4] = 0;
        if (audio_name_ok(names[n])) n++;
    }
    closedir(d);
    for (int i = 1; i < n; i++)                      // по алфавиту
        for (int j = i; j > 0 && strcasecmp(names[j - 1], names[j]) > 0; j--) {
            char t[AUDIO_NAME_MAX];
            memcpy(t, names[j], sizeof(t)); memcpy(names[j], names[j - 1], sizeof(t)); memcpy(names[j - 1], t, sizeof(t));
        }
    return n;
}

static void audio_task(void *arg)
{
    // кодек открываем перед каждым звуком; драйвер I2S при этом пишет безвредную ошибку
    // «channel has not been enabled yet» — прячем её, чтобы не засоряла журнал
    esp_log_level_set("i2s_common", ESP_LOG_NONE);
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_pre_req) {                                 // выбрали звук уведомления — сразу в память
            char pre[AUDIO_NAME_MAX];
            memcpy(pre, s_pre_file, sizeof(pre));
            pre[AUDIO_NAME_MAX - 1] = 0;
            s_pre_req = false;
            if (pre[0]) snd_get(pre, false);
        }
        while (s_req_sound >= 0) {
            int idx = s_req_sound;
            bool loop = s_req_loop;
            char file[AUDIO_NAME_MAX];
            memcpy(file, s_req_file, sizeof(file));
            file[AUDIO_NAME_MAX - 1] = 0;
            s_req_sound = -1;
            s_stop = false;
            const snd_t *snd = file[0] ? snd_get(file, loop) : NULL;   // своего файла нет или не WAV — встроенный
            if (!s_dev) {
                s_dev = bsp_audio_codec_speaker_init();
                if (!s_dev) { ESP_LOGE(TAG, "Speaker codec init failed"); break; }
            }
            esp_codec_dev_sample_info_t fs = { .sample_rate = RATE, .channel = 2, .bits_per_sample = 16 };
            if (esp_codec_dev_open(s_dev, &fs) != ESP_CODEC_DEV_OK) { ESP_LOGE(TAG, "Codec open failed"); break; }
            esp_codec_dev_set_out_vol(s_dev, CODEC_VOL);
            if (snd) {
                ESP_LOGI(TAG, "Play file %s%s", file, loop ? " (alarm)" : "");
                play_pcm(snd->pcm, snd->n, loop);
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
    if (!s_task && xTaskCreate(audio_task, "audio", 6144, NULL, AUDIO_TASK_PRIO, &s_task) != pdPASS) {
        s_task = NULL;
        return false;
    }
    return true;
}

void audio_preload(const char *name)
{
    if (!name || !audio_name_ok(name) || !task_ok()) return;
    snprintf(s_pre_file, sizeof(s_pre_file), "%s", name);
    s_pre_req = true;
    xTaskNotifyGive(s_task);
}

bool audio_play_file(const char *name, int fallback, bool loop)
{
    if (fallback < 0 || fallback >= AUDIO_SOUND_COUNT) return false;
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
