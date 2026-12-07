#include "usb_mtp.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_mtp.h"

static const char *TAG = "usb";

#define VID_ESPRESSIF 0x303A
#define PID_FLASH     0x4002   // тот же номер, что был у режима флешки раньше
#define PID_MTP       0x4040   // свой номер: Windows не путает режимы между собой

static const char *s_strings[] = {
    "\x09\x04",   // язык: английский
    "CubiX",      // производитель
    "CubiX",      // устройство
    NULL,         // серийный номер — из MAC
    "CubiX",      // интерфейс
};

#define DEVICE_DESC(pid) {                          \
    .bLength = sizeof(tusb_desc_device_t),          \
    .bDescriptorType = TUSB_DESC_DEVICE,            \
    .bcdUSB = 0x0200,                               \
    .bDeviceClass = 0,                              \
    .bDeviceSubClass = 0,                           \
    .bDeviceProtocol = 0,                           \
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,      \
    .idVendor = VID_ESPRESSIF,                      \
    .idProduct = (pid),                             \
    .bcdDevice = 0x0100,                            \
    .iManufacturer = 1,                             \
    .iProduct = 2,                                  \
    .iSerialNumber = 3,                             \
    .bNumConfigurations = 1,                        \
}

static const tusb_desc_device_t s_dev_flash = DEVICE_DESC(PID_FLASH);
static const tusb_desc_device_t s_dev_mtp = DEVICE_DESC(PID_MTP);

static const uint8_t s_cfg_flash[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, TUD_CONFIG_DESC_LEN + TUD_MSC_DESC_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_MSC_DESCRIPTOR(0, 4, 0x01, 0x81, 64),
};

static const uint8_t s_cfg_mtp[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, TUD_CONFIG_DESC_LEN + TUD_MTP_DESC_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_MTP_DESCRIPTOR(0, 4, 0x81, 64, 1, 0x02, 0x82, 64),
};

static bool s_mtp = false;

static esp_err_t start(tinyusb_event_cb_t event_cb, const tusb_desc_device_t *dev, const uint8_t *cfg)
{
    tinyusb_config_t tcfg = TINYUSB_DEFAULT_CONFIG(event_cb);
    tcfg.task.size = 8192;
    tcfg.descriptor.device = dev;
    tcfg.descriptor.string = s_strings;
    tcfg.descriptor.string_count = sizeof(s_strings) / sizeof(s_strings[0]);
    tcfg.descriptor.full_speed_config = cfg;
    esp_err_t err = tinyusb_driver_install(&tcfg);
    if (err != ESP_OK) ESP_LOGE(TAG, "USB failed to start: %s", esp_err_to_name(err));
    return err;
}

esp_err_t usb_flash_start(tinyusb_event_cb_t event_cb)
{
    return start(event_cb, &s_dev_flash, s_cfg_flash);
}

esp_err_t usb_mtp_start(tinyusb_event_cb_t event_cb, const char *root, bool sd)
{
    if (!root) return ESP_ERR_INVALID_STATE;
    const esp_app_desc_t *app = esp_app_get_description();
    const tinyusb_mtp_driver_config_t dcfg = {
        .manufacturer = "CubiX",
        .model = "CubiX",
        .version = app->version,
        .serial = NULL,
        .friendly_name = "CubiX",
    };
    esp_err_t err = tinyusb_mtp_install_driver(&dcfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MTP driver failed: %s", esp_err_to_name(err));
        return err;
    }
    const tinyusb_mtp_storage_config_t scfg = {
        .base_path = root,
        .display_name = sd ? "microSD" : "Internal memory",
        .removable = sd,
    };
    err = tinyusb_mtp_register_storage(&scfg, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MTP storage %s failed: %s", root, esp_err_to_name(err));
        return err;
    }
    err = start(event_cb, &s_dev_mtp, s_cfg_mtp);
    s_mtp = err == ESP_OK;
    return err;
}

bool usb_mtp_connected(void)
{
    return s_mtp && tud_mounted() && tud_mtp_mounted();
}
