// Сетевой диск (SMB2/3, компонент mrwheel/smb_server): карта microSD видна в iPhone «Файлы»
// («Подключиться к серверу» → smb://cubix.local, вход «Гость») и на компьютере.
// Серверу нужна внутренняя память под стеки задач (~12 КБ на задачу), поэтому перед запуском
// проверяем, хватает ли её; с Bluetooth обычно не хватает — тогда пишем, что выключить.
#include "smb_share.h"
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "mdns.h"
#include "smb_server.h"
#include "storage.h"
#include "health.h"
#include "app_state.h"

static const char *TAG = "smb";
static bool s_on;
static char s_err[64];
static char s_root[16];

#define SMB_NEED_FREE  (2 * CONFIG_SMB_SERVER_TASK_STACK_SIZE + 16 * 1024)

static void try_start(void)
{
    s_err[0] = 0;
    if (smb_server_is_running()) return;
    if (storage_usb_mode() == USB_MODE_FLASH) {
        strlcpy(s_err, "flash", sizeof(s_err));             // карта бывает у компьютера целиком
        return;
    }
    const char *root = storage_root();
    if (!root) { strlcpy(s_err, "storage", sizeof(s_err)); return; }
    size_t fr = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t big = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (fr < SMB_NEED_FREE || big < CONFIG_SMB_SERVER_TASK_STACK_SIZE + 1024) {
        ESP_LOGW(TAG, "Network drive not started: free internal %u B, largest %u B (need %u)",
                 (unsigned)fr, (unsigned)big, (unsigned)SMB_NEED_FREE);
        strlcpy(s_err, "memory", sizeof(s_err));
        return;
    }
    strlcpy(s_root, root, sizeof(s_root));
    smb_server_config_t c = SMB_SERVER_DEFAULT_CONFIG();
    c.share_name = "CubiX";
    c.mount_point = s_root;
    c.read_only = false;
    esp_err_t e = smb_server_start(&c);
    if (e != ESP_OK) {
        health_log("Network drive failed to start: %s", esp_err_to_name(e));
        strlcpy(s_err, esp_err_to_name(e), sizeof(s_err));
        return;
    }
    mdns_service_add(NULL, "_smb", "_tcp", CONFIG_SMB_SERVER_PORT, NULL, 0);
    ESP_LOGW(TAG, "Network drive started (share CubiX, %s), free internal %u B",
             s_root, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

static void stop(void)
{
    if (!smb_server_is_running()) return;
    smb_server_stop();
    mdns_service_remove("_smb", "_tcp");
    ESP_LOGW(TAG, "Network drive stopped");
}

bool smb_share_wanted(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open("net", NVS_READONLY, &h) == ESP_OK) { nvs_get_u8(h, "smb", &v); nvs_close(h); }
    return v;
}

void smb_share_init(void)
{
    s_on = smb_share_wanted();
    if (s_on) try_start();
}

bool smb_share_enabled(void) { return s_on; }
bool smb_share_running(void) { return smb_server_is_running(); }
const char *smb_share_error(void) { return s_err; }

esp_err_t smb_share_set(bool on)
{
    nvs_handle_t h;
    if (nvs_open("net", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "smb", on);
        nvs_commit(h);
        nvs_close(h);
    }
    s_on = on;
    if (!on) { stop(); s_err[0] = 0; }
    return ESP_OK;                                   // включение — после перезапуска (см. h_smb)
}

// Настоящий размер карты для сетевого диска (иначе сервер показывает заглушку 512 МБ)
void smb_fs_space(uint64_t *total, uint64_t *avail)
{
    app_state_t *st = app_state_lock();
    uint64_t t = st->storage_total, f = st->storage_free;
    app_state_unlock();
    if (t) { *total = t; *avail = f; }
}
