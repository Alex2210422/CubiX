// Звук «файл получен»: те же сигналы, что на кубике, через кодек ES8311 и динамик платы.
// Bell рисуется кодом, Io, Rhea и Tethys лежат в прошивке (main/sounds кубика, mu-law 16 кГц).
#include "audio.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "board.h"

static const char *TAG = "audio";
#define RATE        16000
#define CHUNK       256                 // кадров за одну запись (16 мс)
#define MAX_MS      6000                // дольше уведомление не играет
#define BELL_MS     700
#define TWO_PI      6.28318530718f

#define SND_EXT(n) extern const uint8_t n##_start[] asm("_binary_" #n "_ima_start"); \
                   extern const uint8_t n##_end[] asm("_binary_" #n "_ima_end");
SND_EXT(io) SND_EXT(rhea) SND_EXT(tethys)
static const struct { const char *name; const uint8_t *start, *end; } SOUNDS[] = {
    { "Io",     io_start,     io_end },
    { "Rhea",   rhea_start,   rhea_end },
    { "Tethys", tethys_start, tethys_end },
};
#define SOUND_N (int)(sizeof(SOUNDS) / sizeof(SOUNDS[0]))
#define BELL    (-1)

static TaskHandle_t s_task;
static esp_codec_dev_handle_t s_dev;
static volatile bool s_busy;
static volatile int s_req_snd, s_req_vol;
static int16_t s_buf[CHUNK * 2];

static int find(const char *name)
{
    for (int i = 0; name && i < SOUND_N; i++) if (!strcmp(SOUNDS[i].name, name)) return i;
    return BELL;
}

bool audio_name_ok(const char *name) { return !name[0] || find(name) != BELL; }

static int16_t ulaw_dec(uint8_t u)
{
    u = ~u;
    int x = ((((u & 0x0F) << 3) + 0x84) << ((u >> 4) & 7)) - 0x84;
    return (int16_t)((u & 0x80) ? -x : x);
}

// Один колокольчик: основной тон и неровный обертон, который гаснет быстрее
static float bell(uint32_t frame)
{
    float ms = frame * 1000.0f / RATE;
    if (ms >= BELL_MS) return 0;
    float ph = fmodf(TWO_PI * 2093 * frame / RATE, TWO_PI * 100);
    float env = expf(-ms / 320) * fminf(1, ms / 5) * fminf(1, (BELL_MS - ms) / 5);
    return (0.7f * sinf(ph) + 0.3f * sinf(2.76f * ph) * expf(-ms / 250)) * env;
}

static bool codec_open(void)
{
    if (!s_dev) {
        i2s_chan_handle_t tx = NULL;
        i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
        cc.auto_clear = true;
        i2s_std_config_t sc = {
            .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
            .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
            .gpio_cfg = { .mclk = PIN_I2S_MCLK, .bclk = PIN_I2S_BCLK, .ws = PIN_I2S_WS, .dout = PIN_I2S_DOUT, .din = I2S_GPIO_UNUSED },
        };
        if (i2s_new_channel(&cc, &tx, NULL) != ESP_OK) return false;
        if (i2s_channel_init_std_mode(tx, &sc) != ESP_OK || i2s_channel_enable(tx) != ESP_OK) { i2s_del_channel(tx); return false; }
        audio_codec_i2s_cfg_t ic = { .port = I2S_NUM_0, .tx_handle = tx };
        audio_codec_i2c_cfg_t cc2 = { .port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = board_i2c() };
        es8311_codec_cfg_t es = {
            .ctrl_if = audio_codec_new_i2c_ctrl(&cc2), .gpio_if = audio_codec_new_gpio(),
            .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC, .pa_pin = PIN_PA, .use_mclk = true, .hw_gain.pa_gain = 6,
        };
        esp_codec_dev_cfg_t dc = {
            .dev_type = ESP_CODEC_DEV_TYPE_OUT, .data_if = audio_codec_new_i2s_data(&ic),
            .codec_if = es.ctrl_if ? es8311_codec_new(&es) : NULL,
        };
        s_dev = dc.codec_if ? esp_codec_dev_new(&dc) : NULL;
        if (!s_dev) {                      // кодек не ответил: больше не пробуем, чтобы не копить память
            ESP_LOGE(TAG, "Speaker chip is not responding, no sound");
            return false;
        }
    }
    esp_codec_dev_sample_info_t fs = { .sample_rate = RATE, .channel = 2, .bits_per_sample = 16 };
    if (esp_codec_dev_open(s_dev, &fs) != ESP_CODEC_DEV_OK) { ESP_LOGE(TAG, "Codec open failed"); return false; }
    esp_codec_dev_set_out_vol(s_dev, 100);          // громкость — в цифре, как на кубике
    return true;
}

static void play(int snd, int vol)
{
    const uint8_t *d = snd == BELL ? NULL : SOUNDS[snd].start + 8;        // 8 байт заголовка
    uint32_t n = snd == BELL ? BELL_MS * RATE / 1000 : (uint32_t)(SOUNDS[snd].end - d);
    if (n > MAX_MS * RATE / 1000) n = MAX_MS * RATE / 1000;
    float g = vol / 100.0f;
    g *= g;                                         // на слух громкость ~ квадрат
    for (uint32_t p = 0; p < n; ) {
        for (int i = 0; i < CHUNK; i++, p++) {
            float v = p >= n ? 0 : d ? ulaw_dec(d[p]) : bell(p) * 30000;
            s_buf[i * 2] = s_buf[i * 2 + 1] = (int16_t)(v * g);
        }
        esp_codec_dev_write(s_dev, s_buf, sizeof(s_buf));
    }
    memset(s_buf, 0, sizeof(s_buf));                // хвост из буферов I2S должен успеть прозвучать
    for (int i = 0; i < 8; i++) esp_codec_dev_write(s_dev, s_buf, sizeof(s_buf));
}

static void audio_task(void *arg)
{
    esp_log_level_set("i2s_common", ESP_LOG_NONE);  // безвредная «channel has not been enabled yet»
    bool dead = false;
    while (1) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (!dead) {
            if (codec_open()) {
                play(s_req_snd, s_req_vol);
                esp_codec_dev_close(s_dev);         // выключает и усилитель
            } else if (!s_dev) {
                dead = true;
            }
        }
        s_busy = false;
    }
}

void audio_play(const char *name, int volume)
{
    if (s_busy) return;
    if (!s_task && xTaskCreate(audio_task, "audio", 4096, NULL, 10, &s_task) != pdPASS) { s_task = NULL; return; }
    s_req_snd = find(name);
    s_req_vol = volume;
    s_busy = true;
    xTaskNotifyGive(s_task);
}
