#include "usb_mtp.h"
#include "esp_log.h"
#include "nvs.h"
#include "esp_app_desc.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_mtp.h"
#include <string.h>

static const char *TAG = "usb";

#define VID_ESPRESSIF 0x303A
#define PID_FLASH     0x4002   // тот же номер, что был у режима флешки раньше
#define PID_MTP       0x4042   // свой номер: Windows не путает режимы между собой (0x4040 — без HID, до 1.0.149;
                               // 0x4041 — без значка, 1.0.151; новый номер — чтобы Windows заново прочла описание)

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

// Пустое HID-устройство рядом с MTP (опыт против сна USB). Windows усыпляет составное устройство, только
// когда простаивают все его части, а драйвер HID всё время держит открытым чтение с кубика и без
// «умею будить компьютер» его не усыпляет. Кубик ничего не отправляет: ни клавиш, ни мыши.
static const uint8_t s_hid_report[] = {
    0x06, 0x00, 0xFF,       // Usage Page (свой, 0xFF00) — не клавиатура и не мышь
    0x09, 0x01,             // Usage (1)
    0xA1, 0x01,             // Collection (Application)
    0x15, 0x00,             //   Logical Minimum (0)
    0x26, 0xFF, 0x00,       //   Logical Maximum (255)
    0x75, 0x08,             //   Report Size (8)
    0x95, 0x08,             //   Report Count (8)
    0x09, 0x01,             //   Usage (1)
    0x81, 0x02,             //   Input (Data, Var, Abs)
    0xC0,                   // End Collection
};
#define HID_EP_IN 0x83

static const uint8_t s_cfg_mtp[] = {
    // Без «умею будить компьютер»: Windows эту возможность всё равно не включала.
    TUD_CONFIG_DESCRIPTOR(1, 2, 0, TUD_CONFIG_DESC_LEN + TUD_MTP_DESC_LEN + TUD_HID_DESC_LEN, 0, 100),
    TUD_MTP_DESCRIPTOR(0, 4, 0x81, 64, 1, 0x02, 0x82, 64),
    TUD_HID_DESCRIPTOR(1, 0, HID_ITF_PROTOCOL_NONE, sizeof(s_hid_report), HID_EP_IN, 8, 100),
};

static volatile bool s_hid_seen;
uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    if (!s_hid_seen) {
        s_hid_seen = true;
        ESP_LOGW(TAG, "The computer set up the keep-awake part (HID)");
    }
    return s_hid_report;
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen)
{
    uint16_t n = reqlen < 8 ? reqlen : 8;               // всегда нули
    memset(buffer, 0, n);
    return n;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize)
{
}

static bool s_mtp = false;
static bool s_arec = false;                // галочка: пропустил пробуждение — переподключиться самому (Windows покажет окно)
static bool s_wsync = false;               // галочка: файл с Wi-Fi, пока USB спит, → переподключиться
static volatile bool s_reconnect_req;      // кнопка «Reconnect to computer» (шторка кубика или веб)
static volatile uint32_t s_resync_ms;      // когда переподключиться (0 — не нужно)

// ГЛАВНОЕ ИСПРАВЛЕНИЕ: в esp_tinyusb 3.0.1 обработчики команд MTP (tud_mtp_command_received_cb и др.)
// лежат в отдельном файле библиотеки, на который никто не ссылается. Компоновщик его не подключал,
// и работали пустые «слабые» заглушки TinyUSB: на любую команду — ошибка и stall, ответа нет.
// Ссылка на mtp_dispatch из этого файла заставляет подключить его целиком.
extern int32_t mtp_dispatch(tud_mtp_cb_data_t *cb_data);

static void clean_connect(void);

static esp_err_t start(tinyusb_event_cb_t event_cb, const tusb_desc_device_t *dev, const uint8_t *cfg)
{
    tinyusb_config_t tcfg = TINYUSB_DEFAULT_CONFIG(event_cb);
    tcfg.descriptor.device = dev;
    tcfg.descriptor.string = s_strings;
    tcfg.descriptor.string_count = sizeof(s_strings) / sizeof(s_strings[0]);
    tcfg.descriptor.full_speed_config = cfg;
    esp_err_t err = tinyusb_driver_install(&tcfg);
    if (err != ESP_OK) ESP_LOGE(TAG, "USB failed to start: %s", esp_err_to_name(err));
    else clean_connect();
    return err;
}

esp_err_t usb_flash_start(tinyusb_event_cb_t event_cb)
{
    return start(event_cb, &s_dev_flash, s_cfg_flash);
}

esp_err_t usb_mtp_start(tinyusb_event_cb_t event_cb, const char *root, bool sd)
{
    if (!root) return ESP_ERR_INVALID_STATE;
    nvs_handle_t h;
    if (nvs_open("usb", NVS_READONLY, &h) == ESP_OK) {
        uint8_t v = 0;
        if (nvs_get_u8(h, "wsync", &v) == ESP_OK) s_wsync = v != 0;
        if (nvs_get_u8(h, "arec", &v) == ESP_OK) s_arec = v != 0;
        nvs_close(h);
    }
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
// Доработки драйвера MTP из esp_tinyusb 3.0.1 / TinyUSB 0.21. Вызовы драйвера перехватываются
// ключом компоновщика --wrap (см. CMakeLists.txt).
#include "class/mtp/mtp_device.h"
#include "device/usbd_pvt.h"
#include "device/dcd.h"
#include "esp_timer.h"
#include "nvs.h"
#include <sys/stat.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mtp/tinyusb_mtp_internal.h"
#include "mtp/tinyusb_mtp_context.h"
#include "mtp/tinyusb_mtp_object_store.h"
#include "storage.h"
#include "app_state.h"
#include "ui.h"
#include "web_server.h"

#define MTP_EP_EVT  0x81    // как в s_cfg_mtp
#define MTP_EP_OUT  0x02
#define MTP_EP_IN   0x82
#define MTP_STORAGE 0x00010001u     // id единственного хранилища (первое зарегистрированное)

// 1) «Get Device Status» (0x67): драйвер отвечал stall, а Windows задаёт его первым делом.
// 2) «Device Reset» (0x66): драйвер не отправлял подтверждение, Windows ждала ~30 с.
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
            return tud_control_xfer(rhport, req, s_dev_status, 4);
        }
        if (req->bRequest == MTP_CTRL_RESET) {
            if (stage == CONTROL_STAGE_SETUP) {
                __real_mtpd_control_xfer_cb(rhport, stage, req);   // снимает stall с bulk-точек
                return tud_control_status(rhport, req);
            }
            if (stage == CONTROL_STAGE_ACK) {
                // Драйвер заново ставит приём команды; если приём ещё ждёт — только сбрасываем сессию
                if (!usbd_edpt_busy(rhport, MTP_EP_OUT)) return __real_mtpd_control_xfer_cb(rhport, stage, req);
                return tud_mtp_request_device_reset_cb(NULL);
            }
            return true;
        }
    }
    return __real_mtpd_control_xfer_cb(rhport, stage, req);
}

// 3) В описании устройства (GetDeviceInfo) список поддерживаемых событий пуст. Дописываем туда
// «объект добавлен» и «объект удалён», чтобы Windows принимала наши уведомления.
static uint16_t rd16(const uint8_t *b) { return b[0] | (b[1] << 8); }
static uint32_t rd32(const uint8_t *b) { return b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t)b[3] << 24); }
static void wr16(uint8_t *b, uint16_t v) { b[0] = v; b[1] = v >> 8; }
static void wr32(uint8_t *b, uint32_t v) { b[0] = v; b[1] = v >> 8; b[2] = v >> 16; b[3] = v >> 24; }

// Пустой список в конфиге esp_tinyusb превращается в «1 событие с кодом 0» (особенность макроса
// TU_ARGS_NUM), поэтому обрабатываем оба случая: 0 событий и одно нулевое.
// Заодно дописываем в список свойств устройства значок (0xD405) и тип устройства (0xD407) — см. ниже.
static bool patch_device_info(uint8_t *b)
{
    // заголовок контейнера: len(4) type(2) code(2) tid(4); код 0x1001 = GetDeviceInfo
    uint32_t total = rd32(b);
    if (total < 12 || rd16(b + 6) != 0x1001) return false;
    if (total + 8 > CFG_TUD_MTP_EP_BUFSIZE) return false;
    uint32_t off = 12 + 2 + 4 + 2;                  // StandardVersion, VendorExtensionID, MTPVersion
    if (off >= total) return false;
    off += 1 + 2u * b[off];                         // MTPExtensions (строка)
    off += 2;                                       // FunctionalMode
    if (off + 4 > total) return false;
    off += 4 + 2u * rd32(b + off);                  // OperationsSupported
    if (off + 4 > total) return false;
    uint32_t n = rd32(b + off);
    if (n == 0) {
        memmove(b + off + 8, b + off + 4, total - (off + 4));
        total += 4;
    } else if (n == 1 && off + 6 <= total && rd16(b + off + 4) == 0) {
        memmove(b + off + 8, b + off + 6, total - (off + 6));
        total += 2;
    } else {
        return false;                               // список уже настоящий — не трогаем
    }
    wr32(b + off, 2);
    wr16(b + off + 4, 0x4002);                      // ObjectAdded
    wr16(b + off + 6, 0x4003);                      // ObjectRemoved
    off += 8;                                       // DevicePropertiesSupported
    if (off + 4 <= total) {
        uint32_t pn = rd32(b + off);
        uint32_t end = off + 4 + 2u * pn;
        if (pn < 16 && end <= total) {
            memmove(b + end + 4, b + end, total - end);
            wr16(b + end, 0xD405);                  // DeviceIcon
            wr16(b + end + 2, 0xD407);              // PerceivedDeviceType
            wr32(b + off, pn + 2);
            total += 4;
        }
    }
    wr32(b, total);
    return true;
}

// Правим описание до начала передачи, чтобы драйвер сразу знал новую длину.
bool __real_tud_mtp_data_send(mtp_container_info_t *c);
bool __wrap_tud_mtp_data_send(mtp_container_info_t *c)
{
    if (s_mtp && c && c->header && c->header->code == 0x1001) {
        bool ok = patch_device_info((uint8_t *)c->header);
        ESP_LOGD(TAG, "MTP DeviceInfo: events %s", ok ? "added" : "NOT added");
    }
    return __real_tud_mtp_data_send(c);
}

// 4) Свой значок CubiX в Проводнике Windows. Драйвер esp_tinyusb знает только свойство «имя» (0xD402),
// остальные отвечает «не поддерживается». Добавляем «значок устройства» (0xD405, файл ICO — массив байтов)
// и «тип устройства» (0xD407 = 3, телефон) — тип берётся, если Windows не покажет значок.
extern const uint8_t s_ico_start[] asm("_binary_cubix_ico_start");
extern const uint8_t s_ico_end[] asm("_binary_cubix_ico_end");
int32_t __real_mtp_op_get_device_property(tud_mtp_cb_data_t *cb);
int32_t __wrap_mtp_op_get_device_property(tud_mtp_cb_data_t *cb)
{
    const mtp_container_command_t *cmd = cb->command_container;
    uint16_t code = (uint16_t)cmd->params[0];
    if (code != 0xD405 && code != 0xD407) return __real_mtp_op_get_device_property(cb);
    mtp_container_info_t *c = &cb->io_container;
    bool desc = cmd->header.code == MTP_OP_GET_DEVICE_PROP_DESC;
    if (code == 0xD405) {
        uint32_t n = (uint32_t)(s_ico_end - s_ico_start);
        if (desc) {
            const uint8_t h[5] = { 0x05, 0xD4, 0x02, 0x40, 0x00 };   // код, тип AUINT8 (0x4002), только чтение
            mtp_container_add_raw(c, h, sizeof(h));
            mtp_container_add_uint32(c, 0);                          // значение по умолчанию — пустой массив
        }
        mtp_container_add_uint32(c, n);                              // текущее значение: длина + файл ICO
        mtp_container_add_raw(c, s_ico_start, n);
    } else {
        if (desc) {
            const uint8_t h[5] = { 0x07, 0xD4, 0x06, 0x00, 0x00 };   // код, тип UINT32, только чтение
            mtp_container_add_raw(c, h, sizeof(h));
            mtp_container_add_uint32(c, 3);
        }
        mtp_container_add_uint32(c, 3);                              // 3 = телефон
    }
    if (desc) mtp_container_add_uint8(c, 0);                         // без списка/диапазона значений
    ESP_LOGI(TAG, "MTP: the computer asked for device property %04X", code);
    return tud_mtp_data_send(c) ? 0 : MTP_RESP_DEVICE_BUSY;
}

static uint8_t *s_out_buf;                          // буфер, в который придёт следующая команда
static volatile uint32_t s_last_tid;               // номер последней команды компьютера

bool __real_usbd_edpt_xfer(uint8_t rhport, uint8_t ep_addr, uint8_t *buffer, uint16_t total_bytes, bool is_isr);
bool __wrap_usbd_edpt_xfer(uint8_t rhport, uint8_t ep_addr, uint8_t *buffer, uint16_t total_bytes, bool is_isr)
{
    if (s_mtp && ep_addr == MTP_EP_OUT) s_out_buf = buffer;
    return __real_usbd_edpt_xfer(rhport, ep_addr, buffer, total_bytes, is_isr);
}

// Имя файла, который компьютер копирует на кубик: из описания объекта (SendObjectInfo, 0x100C).
// Показываем «Файл получен», когда после самого файла (SendObject, 0x100D) пришла следующая команда.
static char s_mtp_name[64];
static bool s_mtp_name_ok;
static uint16_t s_prev_code;
static uint32_t s_mtp_parent = MTP_ROOT_PARENT;   // папка нового файла (параметр SendObjectInfo)
static uint32_t s_mtp_size;                        // размер из описания файла
static volatile uint32_t s_cmd_ms;                 // когда компьютер прислал последнюю команду
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

// Чистое подключение после включения. Пока кубик загружается, тот же разъём USB занят встроенным
// отладочным устройством ESP32 («USB JTAG/serial»), и Windows успевает его подключить. Потом разъём
// переходит к нашему USB — и если Windows не заметила, что прежнее устройство ушло, она шлёт запросы
// по старому адресу, получает тишину и пишет «USB-устройство не опознано» (зависит от долей
// миллисекунды при загрузке, поэтому одна сборка работала, другая нет). Отключаемся на полсекунды —
// Windows точно видит отключение и подключает CubiX заново, с чистого листа.
static uint32_t s_start_ms;
static void clean_connect(void)
{
    for (int i = 0; i < 50 && !tud_inited(); i++) vTaskDelay(pdMS_TO_TICKS(10));
    tud_disconnect();
    vTaskDelay(pdMS_TO_TICKS(500));
    tud_connect();
    s_start_ms = now_ms();
}

// Файл с компьютера целиком записан: в блок «Just received» на веб-странице.
static void mtp_recent(const char *name)
{
    char rel[200] = "";
    if (!mtp_lifecycle_enter()) return;
    mtp_lock();
    tinyusb_mtp_storage_t *storage = mtp_storage_from_id_locked(MTP_STORAGE);
    const char *dir = NULL;
    if (storage && mtp_parent_handle_to_dir_locked(storage, mtp_normalize_parent_handle(s_mtp_parent), &dir) == 0 && dir) {
        size_t bl = strlen(storage->base_path);
        const char *r = strncmp(dir, storage->base_path, bl) == 0 ? dir + bl : dir;
        while (*r == '/') r++;
        snprintf(rel, sizeof(rel), "%s%s%s", r, *r ? "/" : "", name);
    }
    mtp_unlock();
    mtp_lifecycle_exit();
    if (rel[0]) web_recent_add(rel, s_mtp_size);
}

static void mtp_name_from_info(const uint8_t *d, uint32_t n)
{
    // контейнер данных: заголовок 12 байт, ObjectFormat +16, имя (строка PTP: длина + UTF-16LE) +64
    s_mtp_name_ok = false;
    if (n < 67 || rd16(d + 16) == 0x3001) return;            // 0x3001 — папка
    s_mtp_size = rd32(d + 20);                               // ObjectCompressedSize
    int cnt = d[64], o = 0;
    for (int i = 0; i < cnt && 65u + i * 2u + 1u < n; i++) {
        uint16_t c = rd16(d + 65 + i * 2);
        if (!c) break;
        if (c >= 0xD800 && c < 0xE000) c = '?';             // символы вне BMP (эмодзи)
        int need = c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
        if (o + need >= (int)sizeof(s_mtp_name)) break;
        if (need == 1) s_mtp_name[o++] = (char)c;
        else if (need == 2) { s_mtp_name[o++] = 0xC0 | (c >> 6); s_mtp_name[o++] = 0x80 | (c & 0x3F); }
        else { s_mtp_name[o++] = 0xE0 | (c >> 12); s_mtp_name[o++] = 0x80 | ((c >> 6) & 0x3F); s_mtp_name[o++] = 0x80 | (c & 0x3F); }
    }
    s_mtp_name[o] = 0;
    s_mtp_name_ok = o > 0;
}

// 4) Завершение передач: запоминаем номер команды (Android ставит его в события)
// и пишем в лог, забрал ли компьютер уведомление.
bool __real_mtpd_xfer_cb(uint8_t rhport, uint8_t ep_addr, xfer_result_t result, uint32_t xferred_bytes);
bool __wrap_mtpd_xfer_cb(uint8_t rhport, uint8_t ep_addr, xfer_result_t result, uint32_t xferred_bytes)
{
    if (ep_addr == MTP_EP_EVT) {
        ESP_LOGD(TAG, "MTP event delivered to PC: result %d, %lu bytes", result, (unsigned long)xferred_bytes);
    } else if (ep_addr == MTP_EP_OUT && s_out_buf && xferred_bytes >= 12 && xferred_bytes < CFG_TUD_MTP_EP_BUFSIZE &&
               rd16(s_out_buf + 4) == 2 && rd16(s_out_buf + 6) == 0x100C && s_prev_code == 0x100C &&
               rd32(s_out_buf + 8) == s_last_tid) {
        mtp_name_from_info(s_out_buf, xferred_bytes);       // описание нового файла
    } else if (ep_addr == MTP_EP_OUT && s_out_buf && xferred_bytes >= 12 && xferred_bytes <= 32 &&
               rd32(s_out_buf) == xferred_bytes && rd16(s_out_buf + 4) == 1) {
        s_last_tid = rd32(s_out_buf + 8);
        s_cmd_ms = now_ms();                                // компьютер прислал команду
        uint16_t c0 = rd16(s_out_buf + 6);
        // GetNumObjects / GetObjectHandles: по стандарту родитель 0xFFFFFFFF = только корень, 0 = все файлы.
        // Драйвер esp_tinyusb понимает наоборот (0xFFFFFFFF = всё дерево), и Windows видела файлы
        // из всех папок ещё и в корне. Меняем местами до того, как команду разберёт драйвер.
        if ((c0 == 0x1006 || c0 == 0x1007) && xferred_bytes >= 24) {
            uint32_t par = rd32(s_out_buf + 20);
            uint32_t sw = par == 0xFFFFFFFFu ? 0 : par == 0 ? 0xFFFFFFFFu : par;
            if (sw != par) memcpy(s_out_buf + 20, &sw, 4);
        }
        if (s_prev_code == 0x100D && s_mtp_name_ok) {       // файл целиком записан
            s_mtp_name_ok = false;
            ui_file_received(s_mtp_name, false);
            mtp_recent(s_mtp_name);
        }
        if (c0 == 0x100C && xferred_bytes >= 20) s_mtp_parent = rd32(s_out_buf + 16);   // StorageID, Parent
        s_prev_code = c0;
        // Компьютер меняет файлы: веб-страница сама перечитает список.
        // Счётчик растёт на команде и ещё раз на следующей (к ней файл уже записан).
        static bool s_dirty;
        uint16_t code = rd16(s_out_buf + 6);
        bool mod = code == 0x100B || code == 0x100C || code == 0x100D || code == 0x1019 ||
                   code == 0x101A || code == 0x9804 || code == 0x9806;
        if (mod || s_dirty) storage_fs_changed();
        s_dirty = mod;
    }
    return __real_mtpd_xfer_cb(rhport, ep_addr, result, xferred_bytes);
}

// ---------------------------------------------------------------------------
// Уведомления компьютеру: файлы изменились через Wi-Fi. Без них Windows показывает старый список,
// пока кабель не переподключить (так же делают телефоны Android).
static uint8_t s_evt[16] __attribute__((aligned(4)));

static void send_event(uint16_t code, uint32_t handle)
{
    // Если компьютер усыпил кубик, разбудить его кубик не может (Windows этого не разрешала):
    // событие уйдёт, когда компьютер проснётся сам (или после переподключения, см. галочку wsync).
    for (int i = 0; i < 50; i++) {                  // до 0,5 с ждём, пока уйдёт прошлое событие
        if (!tud_mtp_mounted()) return;
        if (usbd_edpt_claim(0, MTP_EP_EVT)) {
            wr32(s_evt, sizeof(s_evt));
            wr16(s_evt + 4, 4);                     // тип контейнера: событие
            wr16(s_evt + 6, code);
            wr32(s_evt + 8, s_last_tid);            // номер последней команды, как у Android
            wr32(s_evt + 12, handle);
            bool ok = usbd_edpt_xfer(0, MTP_EP_EVT, s_evt, sizeof(s_evt), false);
            if (!ok) usbd_edpt_release(0, MTP_EP_EVT);
            ESP_LOGD(TAG, "MTP event 0x%04x handle %lu tid %lu -> %s", code, (unsigned long)handle, (unsigned long)s_last_tid, ok ? "queued" : "FAILED");
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGW(TAG, "MTP event 0x%04x not sent (endpoint busy)", code);
}

static bool session_ready(void)
{
    if (!s_mtp) return false;
    bool ok = tud_mounted() && tud_mtp_mounted() && mtp_session_is_open();
    if (!ok) ESP_LOGD(TAG, "MTP notify skipped: mounted %d, session %d", tud_mounted(), tud_mtp_mounted() && mtp_session_is_open());
    return ok;
}

void usb_mtp_file_added(const char *path)
{
    if (!path) return;
    if (s_mtp && s_wsync && tud_mounted() && tud_suspended()) {
        // компьютер усыпил USB и будить себя не даёт: по галочке переподключаемся,
        // тогда Windows заново прочитает кубик и увидит файл (2 с ждём следующих файлов пачки)
        s_resync_ms = now_ms() + 2000;
        if (!s_resync_ms) s_resync_ms = 1;
        return;
    }
    if (!session_ready()) return;
    struct stat st;
    if (stat(path, &st) != 0) return;
    char dir[256];
    strlcpy(dir, path, sizeof(dir));
    char *slash = strrchr(dir, '/');
    if (!slash) return;
    *slash = 0;
    uint32_t handle = MTP_OBJECT_HANDLE_INVALID;
    if (!mtp_lifecycle_enter()) return;
    mtp_lock();
    tinyusb_mtp_storage_t *storage = mtp_storage_from_id_locked(MTP_STORAGE);
    if (storage) {
        uint32_t parent = MTP_ROOT_PARENT;
        bool known = strcmp(dir, storage->base_path) == 0;      // файл в корне хранилища
        if (!known) {
            // папку компьютер ещё не открывал — уведомлять не нужно, он прочитает её при открытии
            mtp_object_t *p = mtp_find_object_by_path_locked(storage, dir);
            if (p) { parent = p->handle; known = true; }
        }
        if (known) {
            mtp_object_t *o = mtp_get_or_create_object_locked(storage, parent, path, &st);
            if (o) handle = o->handle;
        }
    }
    mtp_unlock();
    mtp_lifecycle_exit();
    if (handle != MTP_OBJECT_HANDLE_INVALID) send_event(0x4002, handle);   // ObjectAdded
    else ESP_LOGD(TAG, "MTP notify: %s not known to the computer, no event", path);
}

void usb_mtp_file_removed(const char *path)
{
    if (!path || !session_ready()) return;
    uint32_t handle = MTP_OBJECT_HANDLE_INVALID;
    if (!mtp_lifecycle_enter()) return;
    mtp_lock();
    tinyusb_mtp_storage_t *storage = mtp_storage_from_id_locked(MTP_STORAGE);
    mtp_object_t *o = storage ? mtp_find_object_by_path_locked(storage, path) : NULL;
    if (o) {
        handle = o->handle;
        mtp_drop_objects_under_path_locked(storage, path);  // сам объект и всё, что было в папке
    }
    mtp_unlock();
    mtp_lifecycle_exit();
    if (handle != MTP_OBJECT_HANDLE_INVALID) send_event(0x4003, handle);   // ObjectRemoved
}

void usb_mtp_file_changed(const char *path)
{
    usb_mtp_file_removed(path);
    usb_mtp_file_added(path);
}

// ---------------------------------------------------------------------------
// Сон USB. Windows усыпляет порт, когда к кубику долго не обращаются. Раньше после этого
// кубик не просыпался и помогало только перетыкание кабеля. Здесь:
// 1) раз в 0,5 с смотрим регистры USB: если компьютер снова шлёт кадры, а стек TinyUSB
//    этого не заметил, тихо будим стек (без переподключения, без звука в Windows);
// 2) если после тихого пробуждения за 5 с от компьютера не пришло ни одной команды —
//    отключаемся и подключаемся заново, как при перетыкании кабеля (только в этом случае);
// 3) по галочке «файлы с Wi-Fi сразу на компьютере» — то же переподключение после файла с Wi-Fi.
#define DWC2_REG(o) (*(volatile uint32_t *)(0x60080000u + (o)))   // USB OTG ESP32-S3
#define R_GINTSTS 0x014u
#define R_DSTS    0x808u
#define R_PCGCCTL 0xE00u

static uint32_t s_sleep_ms, s_sleep_fn, s_quiet_ms;
static bool s_cmd_after_wake;

static void usb_reconnect(const char *why);
// Тихое пробуждение не помогло: переподключиться, только если включено в настройках
static void quiet_failed(void)
{
    if (s_arec) { usb_reconnect("quiet wake-up did not help"); return; }
    ESP_LOGW(TAG, "USB: quiet wake-up did not help; not reconnecting (turned off in Settings)");
    s_quiet_ms = 0;
    s_sleep_ms = 0;
}

static void usb_reconnect(const char *why)
{
    ESP_LOGW(TAG, "USB: reconnecting to the computer (%s)", why);
    s_quiet_ms = 0;
    s_resync_ms = 0;
    s_sleep_ms = 0;
    tud_disconnect();
    vTaskDelay(pdMS_TO_TICKS(400));
    tud_connect();
}

// 6) Питание от компьютера есть, а он так и не подключил кубик (ошибка USB в Windows) — сами
// «перетыкаем» кабель: через 8, 25 и 60 с после старта, не больше трёх раз. Подключился — в журнал.
static int s_boot_tries;
static bool s_was_mounted;
static void start_check(uint32_t now)
{
    if (tud_mounted()) {
        if (!s_was_mounted) {
            s_was_mounted = true;
            ESP_LOGW(TAG, "USB: the computer connected CubiX (%lu s after start%s)",
                     (unsigned long)((now - s_start_ms) / 1000), s_boot_tries ? ", after a reconnect" : "");
        }
        return;
    }
    if (s_was_mounted || s_boot_tries >= 3) return;          // уже были подключены (потом выдернули) — не трогаем
    static const uint32_t AT[3] = { 8000, 25000, 60000 };
    if (now - s_start_ms < AT[s_boot_tries]) return;
    app_state_t st;
    app_state_get(&st);
    if (st.pmu_ok && !st.usb_power) return;                  // от USB не питаемся — компьютера нет
    s_boot_tries++;
    ESP_LOGW(TAG, "USB: powered over USB, but the computer has not connected CubiX (dsts %08lx, try %d of 3)",
             (unsigned long)DWC2_REG(R_DSTS), s_boot_tries);
    usb_reconnect("not connected after start");
}

void usb_mtp_poll(void)
{
    if (s_mtp && s_reconnect_req) {                    // кнопка: «переткнуть кабель» программно
        s_reconnect_req = false;
        s_boot_tries = 3;                              // проверку после старта больше не делаем
        usb_reconnect("asked on CubiX");
        return;
    }
    if (s_mtp && s_start_ms) start_check(now_ms());
    if (!s_mtp || !tud_mounted()) { s_sleep_ms = 0; s_quiet_ms = 0; s_resync_ms = 0; return; }
    uint32_t now = now_ms();
    uint32_t dsts = DWC2_REG(R_DSTS), gint = DWC2_REG(R_GINTSTS), pcg = DWC2_REG(R_PCGCCTL);
    uint32_t fn = (dsts >> 8) & 0x3FFF;               // номер кадра: растёт, пока компьютер шлёт кадры
    if (!tud_suspended()) {
        if (s_sleep_ms) {
            ESP_LOGI(TAG, "USB: awake again after %lu s of sleep", (unsigned long)((now - s_sleep_ms) / 1000));
            s_sleep_ms = 0;
            s_cmd_after_wake = false;
        }
        s_resync_ms = 0;                               // шина работает: события дойдут сами
        if (!s_cmd_after_wake && (int32_t)(s_cmd_ms - now + 5000) > 0) {
            s_cmd_after_wake = true;                   // команда пришла не раньше 5 с назад
            if (s_quiet_ms) ESP_LOGI(TAG, "USB: quiet wake-up worked, the computer sends commands again");
            s_quiet_ms = 0;
        }
        if (s_quiet_ms && now - s_quiet_ms > 5000) { quiet_failed(); return; }
        return;
    }
    if (!s_sleep_ms) {                                 // только что уснули
        s_sleep_ms = now ? now : 1;
        s_sleep_fn = fn;
        s_cmd_after_wake = false;
        DWC2_REG(R_GINTSTS) = 1u << 3;                 // сбросить флаг кадра (SOF): по нему увидим, что шина ожила
        ESP_LOGI(TAG, "USB: the computer put the cube to sleep (dsts %08lx, clock %08lx)", (unsigned long)dsts, (unsigned long)pcg);
        return;
    }
    if (s_quiet_ms && now - s_quiet_ms > 5000) { quiet_failed(); return; }
    bool bus = !(dsts & 1u) || fn != s_sleep_fn || (gint & (1u << 3)) || (gint & (1u << 31));
    if (bus && !s_quiet_ms) {
        ESP_LOGW(TAG, "USB: the computer is talking again, but the cube missed the wake-up "
                      "(dsts %08lx, gintsts %08lx, clock %08lx): waking quietly",
                 (unsigned long)dsts, (unsigned long)gint, (unsigned long)pcg);
        if (pcg & 3u) DWC2_REG(R_PCGCCTL) = pcg & ~3u;  // если тактирование PHY остановлено — включить
        s_quiet_ms = now ? now : 1;
        dcd_event_bus_signal(0, DCD_EVENT_RESUME, false);
        return;
    }
    if (s_resync_ms && (int32_t)(now - s_resync_ms) >= 0) usb_reconnect("new file from Wi-Fi, the computer is asleep");
}

bool usb_mtp_active(void) { return s_mtp; }

void usb_mtp_reconnect(void)
{
    if (s_mtp) s_reconnect_req = true;
}

bool usb_arec_get(void) { return s_arec; }

void usb_arec_set(bool on)
{
    s_arec = on;
    nvs_handle_t h;
    if (nvs_open("usb", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "arec", on);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool usb_wsync_get(void) { return s_wsync; }

void usb_wsync_set(bool on)
{
    s_wsync = on;
    nvs_handle_t h;
    if (nvs_open("usb", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "wsync", on);
        nvs_commit(h);
        nvs_close(h);
    }
}
