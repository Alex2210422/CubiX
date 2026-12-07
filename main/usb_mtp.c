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

// ГЛАВНОЕ ИСПРАВЛЕНИЕ: в esp_tinyusb 3.0.1 обработчики команд MTP (tud_mtp_command_received_cb и др.)
// лежат в отдельном файле библиотеки, на который никто не ссылается. Компоновщик его не подключал,
// и работали пустые «слабые» заглушки TinyUSB: на любую команду — ошибка и stall, ответа нет.
// Ссылка на mtp_dispatch из этого файла заставляет подключить его целиком.
extern int32_t mtp_dispatch(tud_mtp_cb_data_t *cb_data);

static esp_err_t start(tinyusb_event_cb_t event_cb, const tusb_desc_device_t *dev, const uint8_t *cfg)
{
    tinyusb_config_t tcfg = TINYUSB_DEFAULT_CONFIG(event_cb);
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
    ESP_LOGI(TAG, "MTP backend linked at %p", (void *)&mtp_dispatch);   // ссылка обязательна, см. выше
    err = start(event_cb, &s_dev_mtp, s_cfg_mtp);
    s_mtp = err == ESP_OK;
    return err;
}

bool usb_mtp_connected(void)
{
    return s_mtp && tud_mounted() && tud_mtp_mounted();
}

// ---------------------------------------------------------------------------
// Отладка MTP: перехватываем вызовы драйвера TinyUSB (ключ компоновщика --wrap, см. CMakeLists.txt)
// и пишем в журнал (строки W), что делал компьютер. Первые 60 строк — в журнал, дальше — только в лог.
#include "class/mtp/mtp_device.h"
#include "device/usbd_pvt.h"

#define MTP_EP_OUT 0x02     // как в s_cfg_mtp

static int s_dbg_lines = 0;
static void ep_state(const char *where);
#define MTP_DBG(fmt, ...) do {                                  \
        if (s_dbg_lines < 120) { s_dbg_lines++; ESP_LOGW(TAG, fmt, ##__VA_ARGS__); } \
        else ESP_LOGI(TAG, fmt, ##__VA_ARGS__);                  \
    } while (0)

uint16_t __real_mtpd_open(uint8_t rhport, tusb_desc_interface_t const *itf_desc, uint16_t max_len);
uint16_t __wrap_mtpd_open(uint8_t rhport, tusb_desc_interface_t const *itf_desc, uint16_t max_len)
{
    uint16_t r = __real_mtpd_open(rhport, itf_desc, max_len);
    if (itf_desc && itf_desc->bInterfaceClass == TUSB_CLASS_IMAGE) {
        MTP_DBG("MTP open: itf %u, len %u -> %u%s", itf_desc->bInterfaceNumber, max_len, r, r ? "" : " (FAILED)");
    }
    return r;
}

// Исправление ошибок драйвера MTP в TinyUSB из esp_tinyusb 3.0.1 (в новой TinyUSB они уже исправлены):
//  1) запрос «Get Device Status» (0x67) отвергался (stall), а Windows задаёт его первым делом
//     и без ответа «OK» не начинает работу с устройством;
//  2) «Device Reset» (0x66) не завершался: драйвер не отправлял подтверждение, Windows ждала ~30 с.
#define MTP_CTRL_RESET       0x66
#define MTP_CTRL_DEV_STATUS  0x67
static uint16_t s_dev_status[2] __attribute__((aligned(4)));

bool __real_mtpd_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *req);
bool __wrap_mtpd_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *req)
{
    if (req->bmRequestType_bit.type == TUSB_REQ_TYPE_CLASS) {
        if (req->bRequest == MTP_CTRL_DEV_STATUS) {
            if (stage != CONTROL_STAGE_SETUP) return true;
            s_dev_status[0] = 4;        // длина ответа
            s_dev_status[1] = 0x2001;   // MTP «OK»
            bool r = tud_control_xfer(rhport, req, s_dev_status, 4);
            MTP_DBG("MTP ctrl: device status -> %s", r ? "OK sent" : "FAILED");
            return r;
        }
        if (req->bRequest == MTP_CTRL_RESET) {
            if (stage == CONTROL_STAGE_SETUP) {
                __real_mtpd_control_xfer_cb(rhport, stage, req);   // снимает stall с bulk-точек
                bool r = tud_control_status(rhport, req);
                MTP_DBG("MTP ctrl: device reset -> %s", r ? "ok" : "FAILED");
                return r;
            }
            if (stage == CONTROL_STAGE_ACK) {
                // Драйвер заново ставит приём команды; если приём ещё ждёт — только сбрасываем сессию
                if (!usbd_edpt_busy(rhport, MTP_EP_OUT)) return __real_mtpd_control_xfer_cb(rhport, stage, req);
                return tud_mtp_request_device_reset_cb(NULL);
            }
            return true;
        }
    }
    bool r = __real_mtpd_control_xfer_cb(rhport, stage, req);
    if (stage == CONTROL_STAGE_ACK && req->bRequest == 0x64) ep_state("cancel done");
    if (stage == CONTROL_STAGE_SETUP) {
        MTP_DBG("MTP ctrl: type 0x%02x req 0x%02x val 0x%04x idx 0x%04x len %u -> %s",
                req->bmRequestType, req->bRequest, req->wValue, req->wIndex, req->wLength, r ? "ok" : "stall");
    }
    return r;
}

int32_t __real_tud_mtp_command_received_cb(tud_mtp_cb_data_t *cb);
int32_t __wrap_tud_mtp_command_received_cb(tud_mtp_cb_data_t *cb)
{
    uint16_t op = cb->command_container ? cb->command_container->header.code : 0;
    MTP_DBG("MTP cmd 0x%04x ...", op);
    int32_t r = __real_tud_mtp_command_received_cb(cb);
    MTP_DBG("MTP cmd 0x%04x -> 0x%04lx", op, (unsigned long)(r > 0 ? r : 0));
    return r;
}

// Обмен по bulk-точкам MTP: что пришло от компьютера и что кубик ставит на передачу/приём
static void ep_state(const char *where)
{
    MTP_DBG("MTP eps @%s: out02 busy %d stall %d, in82 busy %d stall %d", where,
            usbd_edpt_busy(0, 0x02), usbd_edpt_stalled(0, 0x02), usbd_edpt_busy(0, 0x82), usbd_edpt_stalled(0, 0x82));
}

void usb_mtp_debug_state(const char *where)
{
    if (s_mtp) ep_state(where);
}

static const uint8_t *s_out_buf = NULL;     // буфер приёма команд (запоминаем при постановке приёма на 0x02)

bool __real_mtpd_xfer_cb(uint8_t rhport, uint8_t ep_addr, xfer_result_t event, uint32_t xferred_bytes);
bool __wrap_mtpd_xfer_cb(uint8_t rhport, uint8_t ep_addr, xfer_result_t event, uint32_t xferred_bytes)
{
    if (ep_addr == 0x02 && s_out_buf && xferred_bytes >= 12) {
        const uint8_t *b = s_out_buf;
        MTP_DBG("MTP got ep 0x02: result %d, %lu bytes, type %u code 0x%04x tid %lu", (int)event, (unsigned long)xferred_bytes,
                b[4] | (b[5] << 8), b[6] | (b[7] << 8), (unsigned long)(b[8] | (b[9] << 8) | (b[10] << 16) | ((uint32_t)b[11] << 24)));
    } else {
        MTP_DBG("MTP bulk done: ep 0x%02x result %d bytes %lu", ep_addr, (int)event, (unsigned long)xferred_bytes);
    }
    bool r = __real_mtpd_xfer_cb(rhport, ep_addr, event, xferred_bytes);
    if (!r) MTP_DBG("MTP bulk handler FAILED (ep 0x%02x)", ep_addr);
    return r;
}

bool __real_usbd_edpt_xfer(uint8_t rhport, uint8_t ep_addr, uint8_t *buffer, uint16_t total_bytes, bool is_isr);
bool __wrap_usbd_edpt_xfer(uint8_t rhport, uint8_t ep_addr, uint8_t *buffer, uint16_t total_bytes, bool is_isr)
{
    if (ep_addr == 0x02) s_out_buf = buffer;
    bool r = __real_usbd_edpt_xfer(rhport, ep_addr, buffer, total_bytes, is_isr);
    if (s_mtp && ep_addr != 0x00 && ep_addr != 0x80) {
        if (ep_addr == 0x82 && buffer && total_bytes >= 12) {
            const uint8_t *b = buffer;
            MTP_DBG("MTP send ep 0x82: %u bytes, type %u code 0x%04x -> %s", total_bytes,
                    b[4] | (b[5] << 8), b[6] | (b[7] << 8), r ? "queued" : "FAILED");
        } else {
            MTP_DBG("MTP xfer ep 0x%02x: %u bytes -> %s", ep_addr, total_bytes, r ? "queued" : "FAILED");
        }
    }
    return r;
}
