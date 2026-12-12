// Проигрывание WAV (16 бит) и MP3 с карты. Своя задача: читает файл кусками, MP3 распаковывает
// декодером minimp3 (общественное достояние), пишет звук в кодек. Большие буферы — во внешней
// памяти (PSRAM); внутренней нужен только стек задачи (~6 КБ), и только пока играет.
#include "media.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_codec_dev.h"
#include "audio.h"
#include "storage.h"

static void *g_mp3_scratch;
#define MINIMP3_SCRATCH g_mp3_scratch
#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

static const char *TAG = "media";

#define IN_SZ   (16 * 1024)
#define OUT_FR  1152                       // кадров за одну запись

static TaskHandle_t s_task;
static char s_path[256];
static volatile bool s_stop, s_pause, s_run, s_fail;
static volatile int s_pos_s, s_len_s, s_vol = 60;
static uint8_t *s_in;                      // PSRAM: сырые байты файла
static int16_t *s_out;                     // PSRAM: стерео-отсчёты для кодека
static int16_t *s_pcm;                     // PSRAM: кадр MP3
static mp3dec_t *s_dec;

int  media_volume(void) { return s_vol; }
void media_set_volume(int pct) { s_vol = pct < 0 ? 0 : pct > 100 ? 100 : pct; }
void media_pause(bool on) { s_pause = on; }
bool media_paused(void) { return s_pause; }
bool media_playing(void) { return s_run; }
bool media_failed(void) { return s_fail; }
int  media_pos_s(void) { return s_pos_s; }
int  media_len_s(void) { return s_len_s; }

static bool bufs(void)
{
    if (!s_in) s_in = heap_caps_malloc(IN_SZ, MALLOC_CAP_SPIRAM);
    if (!s_out) s_out = heap_caps_malloc(OUT_FR * 4, MALLOC_CAP_SPIRAM);
    if (!s_pcm) s_pcm = heap_caps_malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * 2, MALLOC_CAP_SPIRAM);
    if (!s_dec) s_dec = heap_caps_malloc(sizeof(mp3dec_t), MALLOC_CAP_SPIRAM);
    if (!g_mp3_scratch) g_mp3_scratch = heap_caps_malloc(sizeof(mp3dec_scratch_t), MALLOC_CAP_SPIRAM);
    return s_in && s_out && s_pcm && s_dec && g_mp3_scratch;
}

// громкость на слух ~ квадрат
static inline int16_t vol(int s, int g) { s = s * g >> 12; return (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s); }
static int gain(void) { return s_vol * s_vol * 4096 / 10000; }

static bool codec_open(esp_codec_dev_handle_t dev, int rate)
{
    esp_codec_dev_sample_info_t fs = { .sample_rate = rate, .channel = 2, .bits_per_sample = 16 };
    if (esp_codec_dev_open(dev, &fs) != ESP_CODEC_DEV_OK) return false;
    esp_codec_dev_set_out_vol(dev, 100);
    return true;
}

static void silence(esp_codec_dev_handle_t dev)
{
    memset(s_out, 0, OUT_FR * 4);
    esp_codec_dev_write(dev, s_out, 256 * 4);
}

static void play_wav(FILE *f, esp_codec_dev_handle_t dev)
{
    uint8_t h[12];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) { s_fail = true; return; }
    int ch = 0, rate = 0, bits = 0;
    uint32_t data = 0;
    while (true) {                                   // ищем «fmt » и «data»
        uint8_t c[8];
        if (fread(c, 1, 8, f) != 8) { s_fail = true; return; }
        uint32_t n = c[4] | c[5] << 8 | c[6] << 16 | (uint32_t)c[7] << 24;
        if (!memcmp(c, "fmt ", 4)) {
            uint8_t fm[16];
            if (n < 16 || fread(fm, 1, 16, f) != 16) { s_fail = true; return; }
            if ((fm[0] | fm[1] << 8) != 1) { s_fail = true; return; }           // только PCM
            ch = fm[2] | fm[3] << 8;
            rate = fm[4] | fm[5] << 8 | fm[6] << 16;
            bits = fm[14] | fm[15] << 8;
            fseek(f, n - 16 + (n & 1), SEEK_CUR);
        } else if (!memcmp(c, "data", 4)) { data = n; break; }
        else fseek(f, n + (n & 1), SEEK_CUR);
    }
    if (bits != 16 || ch < 1 || ch > 2 || rate < 8000 || rate > 48000) { s_fail = true; return; }
    s_len_s = data / (rate * ch * 2);
    if (!codec_open(dev, rate)) { s_fail = true; return; }
    uint32_t done = 0;
    while (!s_stop && done < data) {
        if (s_pause) { silence(dev); continue; }
        size_t want = OUT_FR * ch * 2;
        if (want > data - done) want = data - done;
        size_t got = fread(s_in, 1, want, f);
        if (!got) break;
        done += got;
        int fr = got / (ch * 2), g = gain();
        const int16_t *src = (const int16_t *)s_in;
        for (int i = 0; i < fr; i++) {
            int l = src[i * ch], r = ch == 2 ? src[i * 2 + 1] : l;
            s_out[i * 2] = vol(l, g);
            s_out[i * 2 + 1] = vol(r, g);
        }
        esp_codec_dev_write(dev, s_out, fr * 4);
        s_pos_s = done / (rate * ch * 2);
    }
    silence(dev);
    esp_codec_dev_close(dev);
}

static void play_mp3(FILE *f, long size, esp_codec_dev_handle_t dev)
{
    mp3dec_init(s_dec);
    size_t have = fread(s_in, 1, IN_SZ, f);
    size_t off = 0;
    // тег ID3v2 в начале — пропустить
    if (have >= 10 && !memcmp(s_in, "ID3", 3)) {
        uint32_t t = ((s_in[6] & 127) << 21 | (s_in[7] & 127) << 14 | (s_in[8] & 127) << 7 | (s_in[9] & 127)) + 10;
        if (t < have) off = t;
        else { fseek(f, t, SEEK_SET); have = fread(s_in, 1, IN_SZ, f); }
    }
    int rate = 0;
    long frames = 0;
    bool eof = false;
    while (!s_stop) {
        if (s_pause && rate) { silence(dev); continue; }
        if (!eof && have - off < IN_SZ / 2) {            // долить буфер
            memmove(s_in, s_in + off, have - off);
            have -= off; off = 0;
            size_t got = fread(s_in + have, 1, IN_SZ - have, f);
            if (!got) eof = true;
            have += got;
        }
        if (have <= off) break;
        mp3dec_frame_info_t fi;
        int n = mp3dec_decode_frame(s_dec, s_in + off, have - off, s_pcm, &fi);
        if (!fi.frame_bytes) { if (eof) break; off = have; continue; }  // мусор — дальше
        off += fi.frame_bytes;
        if (!n) continue;
        if (!rate) {
            rate = fi.hz;
            if (fi.bitrate_kbps) s_len_s = size * 8 / (fi.bitrate_kbps * 1000);
            if (!codec_open(dev, rate)) { s_fail = true; return; }
            ESP_LOGI(TAG, "MP3 %d Hz, %d ch, %d kbps", fi.hz, fi.channels, fi.bitrate_kbps);
        }
        int g = gain();
        for (int i = 0; i < n; i++) {
            int l = s_pcm[i * fi.channels], r = fi.channels == 2 ? s_pcm[i * 2 + 1] : l;
            s_out[i * 2] = vol(l, g);
            s_out[i * 2 + 1] = vol(r, g);
        }
        esp_codec_dev_write(dev, s_out, n * 4);
        frames += n;
        s_pos_s = frames / rate;
    }
    if (!rate) { s_fail = true; return; }
    silence(dev);
    esp_codec_dev_close(dev);
}

// Задача живёт, только пока играет файл: доиграла — удалилась, стек (внутренняя память) освобождён
static void media_task(void *arg)
{
    do {
        s_fail = false;
        s_pos_s = 0; s_len_s = 0;
        esp_codec_dev_handle_t dev = audio_codec();
        if (!dev || !bufs() || !storage_acquire()) { s_fail = true; break; }
        FILE *f = fopen(s_path, "rb");
        if (!f) { s_fail = true; storage_release(); break; }
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        const char *ext = strrchr(s_path, '.');
        ESP_LOGI(TAG, "Play %s", s_path);
        if (ext && !strcasecmp(ext, ".wav")) play_wav(f, dev);
        else play_mp3(f, size, dev);
        fclose(f);
        storage_release();
    } while (0);
    if (s_fail) ESP_LOGW(TAG, "Cannot play %s", s_path);
    s_task = NULL;
    s_run = false;
    vTaskDelete(NULL);
}

bool media_play(const char *path)
{
    media_stop();
    audio_stop();
    for (int i = 0; i < 30 && audio_busy(); i++) vTaskDelay(pdMS_TO_TICKS(10));
    for (int i = 0; i < 50 && s_task; i++) vTaskDelay(pdMS_TO_TICKS(10));   // прошлая задача ещё закрывается
    if (s_task) return false;
    snprintf(s_path, sizeof(s_path), "%s", path);
    s_stop = false; s_pause = false; s_fail = false; s_run = true;
    s_pos_s = 0; s_len_s = 0;
    if (xTaskCreate(media_task, "media", 6144, NULL, 10, &s_task) != pdPASS) { s_task = NULL; s_run = false; s_fail = true; return false; }
    return true;
}

void media_stop(void)
{
    if (!s_run) return;
    s_stop = true;
    for (int i = 0; i < 50 && s_run; i++) vTaskDelay(pdMS_TO_TICKS(10));
}
