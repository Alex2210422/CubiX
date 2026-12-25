#include "storage.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "esp_partition.h"
#include <stdlib.h>
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "wear_levelling.h"
#include "nvs.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"
#include "app_state.h"
#include "board.h"
#include "health.h"
#include "ff.h"
#include "diskio_impl.h"
#include "diskio_sdmmc.h"
#include <stdio.h>
#include "esp_heap_caps.h"
#include "usb_mtp.h"

static const char *TAG = "storage";
#define FLASH_MOUNT "/data"
#define FLASH_LABEL "storage"
#define SD_MOUNT    "/sdcard"
#define NVS_NS      "usb"

static const char *s_root = NULL;
static wl_handle_t s_wl = WL_INVALID_HANDLE;
static SemaphoreHandle_t s_lock;
static int s_busy = 0;                         // сколько запросов веб-сервера сейчас работают с файлами
static bool s_flash_mode = false;
static bool s_mtp_mode = false;
static tinyusb_msc_storage_handle_t s_msc = NULL;
static volatile bool s_host = false;           // компьютер подключён (USB настроен хостом)
static volatile uint32_t s_fs_rev = 1;       // счётчик изменений файлов
static bool s_on_usb = false;                  // память сейчас у компьютера
static bool s_want_usb = true;                 // отдавать память компьютеру (false после «Обновить»)

// Ключ "mode" (0 зарядка, 1 флешка, 2 MTP)
static usb_mode_t load_mode(void)
{
    nvs_handle_t h;
    uint8_t mode = 0xFF;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "mode", &mode);
        nvs_close(h);
    }
    if (mode <= USB_MODE_MTP) return (usb_mode_t)mode;
    return USB_MODE_MTP;                         // по умолчанию — как телефон
}

static void usb_event(tinyusb_event_t *event, void *arg)
{
    if (event->id == TINYUSB_EVENT_ATTACHED) s_host = true;
    else if (event->id == TINYUSB_EVENT_DETACHED) s_host = false;
    static const char *names[] = { "connected", "disconnected", "suspended", "resumed" };
    ESP_LOGI(TAG, "USB event: %s", event->id <= 3 ? names[event->id] : "other");
}

// Переключить владельца памяти. Вызывать под s_lock.
static void set_owner(bool usb)
{
    if (usb == s_on_usb || !s_msc) return;
    esp_err_t err = tinyusb_msc_set_storage_mount_point(s_msc, usb ? TINYUSB_MSC_STORAGE_MOUNT_USB : TINYUSB_MSC_STORAGE_MOUNT_APP);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Storage switch failed: %s", esp_err_to_name(err));
        return;
    }
    s_on_usb = usb;
    s_fs_rev++;                                  // список файлов на странице перечитать
    ESP_LOGI(TAG, "%s", usb ? "Storage given to computer" : "Storage with CubiX");
}

// Карта microSD (1 бит). Только инициализация, без монтирования:
// монтирует её TinyUSB MSC, чтобы карту можно было отдавать компьютеру как флешку.
static sdmmc_card_t *init_sd_card(void)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = PIN_SD_CLK;
    slot.cmd = PIN_SD_CMD;
    slot.d0 = PIN_SD_D0;
    slot.d1 = slot.d2 = slot.d3 = GPIO_NUM_NC;
    slot.d4 = slot.d5 = slot.d6 = slot.d7 = GPIO_NUM_NC;
    slot.cd = SDMMC_SLOT_NO_CD;
    slot.wp = SDMMC_SLOT_NO_WP;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    if (host.init() != ESP_OK) return NULL;
    if (sdmmc_host_init_slot(host.slot, &slot) != ESP_OK) { sdmmc_host_deinit(); return NULL; }
    sdmmc_card_t *card = calloc(1, sizeof(sdmmc_card_t));
    if (card && sdmmc_card_init(&host, card) == ESP_OK) return card;
    free(card);
    sdmmc_host_deinit();
    return NULL;
}

static bool s_priv = false;     // внутренняя память смонтирована отдельно, под служебное
static uint32_t s_volume = 0;
static bool s_sd_bad = false;   // карта есть, но файловая система не читается

static bool take_format_flag(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    nvs_get_u8(h, "fmt_sd", &v);
    if (v) { nvs_erase_key(h, "fmt_sd"); nvs_commit(h); }   // флаг снимаем сразу, чтобы не форматировать по кругу
    nvs_close(h);
    return v != 0;
}

esp_err_t storage_request_sd_format(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, "fmt_sd", 1);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

// Форматирование карты в FAT32 (кластер 32 КБ, две FAT — как делает Windows)
static esp_err_t format_card_fat32(sdmmc_card_t *card)
{
    BYTE pdrv = 0xFF;
    if (ff_diskio_get_drive(&pdrv) != ESP_OK || pdrv == 0xFF) return ESP_FAIL;
    ff_diskio_register_sdmmc(pdrv, card);
    char drv[3] = { (char)('0' + pdrv), ':', 0 };
    const UINT work_sz = 32 * 1024;
    void *work = heap_caps_malloc(work_sz, MALLOC_CAP_8BIT);
    FRESULT r = FR_NOT_ENOUGH_CORE;
    if (work) {
        const MKFS_PARM opt = { .fmt = FM_FAT32, .n_fat = 2, .align = 0, .n_root = 0, .au_size = 32 * 1024 };
        r = f_mkfs(drv, &opt, work, work_sz);
        free(work);
    }
    ff_diskio_unregister(pdrv);
    ESP_LOGI(TAG, "Format microSD: %s (FatFs %d)", r == FR_OK ? "done" : "FAILED", (int)r);
    return r == FR_OK ? ESP_OK : ESP_FAIL;
}

static esp_err_t init_storage(bool *sd)
{
    tinyusb_msc_driver_config_t dcfg = { 0 };
    dcfg.user_flags.auto_mount_off = 1;     // переключаем память сами, чтобы не выдернуть её во время загрузки
    esp_err_t err = tinyusb_msc_install_driver(&dcfg);
    if (err != ESP_OK) return err;

    tinyusb_msc_storage_config_t scfg = { 0 };
    scfg.mount_point = TINYUSB_MSC_STORAGE_MOUNT_APP;
    scfg.fat_fs.config.max_files = 6;

    sdmmc_card_t *card = init_sd_card();
    if (card && take_format_flag()) {
        uint64_t mb = (uint64_t)card->csd.capacity * card->csd.sector_size / (1024 * 1024);
        health_log("Formatting microSD (%llu MB) to FAT32", (unsigned long long)mb);
        if (format_card_fat32(card) != ESP_OK) health_log("microSD format failed");
    }
    if (card) {
        scfg.medium.card = card;
        scfg.fat_fs.base_path = (char *)SD_MOUNT;
        scfg.fat_fs.do_not_format = true;               // чужую карту никогда не форматируем сами
        err = tinyusb_msc_new_storage_sdmmc(&scfg, &s_msc);
        if (err == ESP_OK) {
            *sd = true;
            char drv[3] = { (char)('0' + ff_diskio_get_pdrv_card(card)), ':', 0 };
            DWORD vsn = 0;
            if (f_getlabel(drv, NULL, &vsn) == FR_OK) s_volume = vsn;
            s_root = SD_MOUNT;
            return ESP_OK;
        }
        ESP_LOGE(TAG, "Card unreadable (%s), using internal memory", esp_err_to_name(err));
        s_msc = NULL;
        s_sd_bad = true;
    }

    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, FLASH_LABEL);
    if (!part) return ESP_ERR_NOT_FOUND;
    err = wl_mount(part, &s_wl);
    if (err != ESP_OK) return err;
    scfg.medium.wl_handle = s_wl;
    scfg.fat_fs.base_path = (char *)FLASH_MOUNT;
    scfg.fat_fs.do_not_format = false;
    scfg.fat_fs.config.format_if_mount_failed = true;
    scfg.fat_fs.config.allocation_unit_size = 4096;
    err = tinyusb_msc_new_storage_spiflash(&scfg, &s_msc);
    if (err != ESP_OK) return err;
    *sd = false;
    s_root = FLASH_MOUNT;
    return ESP_OK;
}

esp_err_t storage_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    usb_mode_t mode = load_mode();
    s_flash_mode = mode == USB_MODE_FLASH;
    s_mtp_mode = mode == USB_MODE_MTP;
    bool sd = false;
    esp_err_t err = init_storage(&sd);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Storage mount failed: %s", esp_err_to_name(err));
        s_root = NULL;
        return err;
    }
    if (s_flash_mode) {
        // USB включаем только в режимах флешки и MTP; в режиме «только зарядка» компьютер кубик не видит
        usb_flash_start(usb_event);
    } else if (s_mtp_mode) {
        // Как телефон: память всегда у кубика, компьютер работает с файлами по MTP
        usb_mtp_start(usb_event, s_root, sd);
    }
    ESP_LOGI(TAG, "Files: %s, USB: %s", sd ? "microSD card" : "internal memory",
             s_flash_mode ? "flash drive" : s_mtp_mode ? "phone (MTP)" : "charge only");
    app_state_t *st = app_state_lock();
    st->storage_ok = true;
    st->storage_sd = sd;
    st->storage_sd_bad = s_sd_bad;
    app_state_unlock();
    if (sd) {                        // карта — только для файлов, своё держим во внутренней памяти
        const esp_vfs_fat_mount_config_t cfg = { .format_if_mount_failed = true, .max_files = 2, .allocation_unit_size = 4096 };
        err = esp_vfs_fat_spiflash_mount_rw_wl(FLASH_MOUNT, FLASH_LABEL, &cfg, &s_wl);
        s_priv = err == ESP_OK;
        if (!s_priv) ESP_LOGW(TAG, "Internal memory not mounted: %s", esp_err_to_name(err));
    }
    storage_update_usage();
    return ESP_OK;
}

const char *storage_root(void)
{
    return s_on_usb ? NULL : s_root;
}

const char *storage_private(void) { return s_priv ? FLASH_MOUNT : storage_root(); }
uint32_t storage_volume_id(void) { return s_volume; }

bool storage_acquire(void)
{
    if (!s_root) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = !s_on_usb;
    if (ok) s_busy++;
    xSemaphoreGive(s_lock);
    return ok;
}

int storage_busy(void)
{
    return s_busy;
}

void storage_release(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_busy > 0) s_busy--;
    xSemaphoreGive(s_lock);
}

void storage_fs_changed(void) { s_fs_rev++; }
uint32_t storage_fs_rev(void) { return s_fs_rev; }

void storage_update_usage(void)
{
    if (!storage_acquire()) return;
    uint64_t total = 0, freeb = 0;
    esp_err_t err = esp_vfs_fat_info(s_root, &total, &freeb);
    storage_release();
    if (err != ESP_OK) return;
    app_state_t *st = app_state_lock();
    st->storage_total = total;
    st->storage_free = freeb;
    app_state_unlock();
}

usb_mode_t storage_usb_mode(void)
{
    return load_mode();
}

esp_err_t storage_set_usb_mode(usb_mode_t m)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, "mode", (uint8_t)m);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

usb_state_t storage_usb_state(void)
{
    if (s_mtp_mode) return usb_mtp_connected() ? USB_MTP : USB_WAIT;
    if (!s_flash_mode || !s_msc) return USB_OFF;
    if (s_on_usb) return USB_PC;
    return s_host ? USB_CUBE : USB_WAIT;
}

usb_state_t storage_usb_toggle(void)
{
    if (!s_msc || !s_flash_mode) return USB_OFF;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_on_usb) {
        s_want_usb = false;
        set_owner(false);           // компьютер увидит, что флешку извлекли; кубик перечитает файлы
    } else if (s_host) {
        s_want_usb = true;          // вернём компьютеру, как только закончатся загрузки
    }
    xSemaphoreGive(s_lock);
    if (!s_on_usb) storage_update_usage();
    return storage_usb_state();
}

void storage_poll(void)
{
    usb_mtp_poll();                 // режим «Телефон»: сон USB, тихое пробуждение
    if (!s_msc || !s_flash_mode) return;
    bool host = s_host;
    bool changed = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!host) {
        s_want_usb = true;          // следующее подключение — снова как флешка
        if (s_on_usb) { set_owner(false); changed = true; }
    } else if (s_want_usb && !s_on_usb && s_busy == 0) {
        set_owner(true);
    }
    xSemaphoreGive(s_lock);
    if (changed) storage_update_usage();
}
