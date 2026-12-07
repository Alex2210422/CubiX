// MTP (как телефон Android) поверх файлов кубика. Транспорт MTP — из TinyUSB (class/mtp/mtp_device.c),
// здесь — описание устройства для компьютера и ответы на команды: список папок, чтение, запись, удаление.
#include "mtp_cfg.h"      // до всех остальных: включает MTP в заголовках TinyUSB
#include "usb_mtp.h"
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <dirent.h>
#include <utime.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_app_desc.h"
#include "esp_vfs_fat.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "device/usbd_pvt.h"
#include "storage.h"
#include "clock.h"

static const char *TAG = "mtp";

#define BUFSZ        CFG_TUD_MTP_EP_BUFSIZE
#define HDR          ((uint32_t)sizeof(mtp_container_header_t))
#define STORAGE_ID   0x00010001u
#define EP_EVT       0x81
#define EP_OUT       0x02
#define EP_IN        0x82
#define PATH_LEN     520
#define IO_VBUF      (16 * 1024)

/* ------------------------------------------------------------------ USB-описание */

static const tusb_desc_device_t s_dev_desc = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = 0,
    .bDeviceSubClass = 0,
    .bDeviceProtocol = 0,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x303A,          // Espressif
    .idProduct = 0x4D54,         // свой номер для режима MTP: Windows не путает его с режимом флешки
    .bcdDevice = 0x0100,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

#define CFG_LEN (TUD_CONFIG_DESC_LEN + TUD_MTP_DESC_LEN)
static const uint8_t s_cfg_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, CFG_LEN, 0, 500),
    TUD_MTP_DESCRIPTOR(0, 4, EP_EVT, 64, 10, EP_OUT, EP_IN, 64),
};

static const char *s_strings[] = {
    "\x09\x04",   // язык: английский
    "CubiX",      // производитель
    "CubiX",      // устройство
    NULL,         // серийный номер — из MAC
    "MTP",        // интерфейс
};

// MTP-драйвер собран отдельно от остального TinyUSB — регистрируем его как драйвер приложения
static const usbd_class_driver_t s_mtp_driver = {
    .name = "MTP",
    .init = mtpd_init,
    .deinit = mtpd_deinit,
    .reset = mtpd_reset,
    .open = mtpd_open,
    .control_xfer_cb = mtpd_control_xfer_cb,
    .xfer_cb = mtpd_xfer_cb,
    .xfer_isr = NULL,
    .sof = NULL,
};

static bool s_started = false;

usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *driver_count)
{
    *driver_count = s_started ? 1 : 0;
    return s_started ? &s_mtp_driver : NULL;
}

/* ------------------------------------------------------------------ объекты (файлы и папки) */

// Номер объекта (handle) = индекс + 1. 0 — корень. Номера живут до конца сессии.
enum { OBJ_ALIVE = 1, OBJ_DIR = 2, OBJ_LISTED = 4 };
typedef struct {
    uint32_t parent;
    char *name;
    uint8_t flags;
} obj_t;

static SemaphoreHandle_t s_mx;
static obj_t *s_obj = NULL;
static uint32_t s_nobj = 0, s_cap = 0;
static bool s_root_listed = false;
static volatile bool s_session = false;

static void objs_reset(void)
{
    for (uint32_t i = 0; i < s_nobj; i++) free(s_obj[i].name);
    s_nobj = 0;
    s_root_listed = false;
}

static obj_t *obj_get(uint32_t h)
{
    if (h == 0 || h > s_nobj) return NULL;
    obj_t *o = &s_obj[h - 1];
    return (o->flags & OBJ_ALIVE) ? o : NULL;
}

static uint32_t obj_find(uint32_t parent, const char *name)
{
    for (uint32_t i = 0; i < s_nobj; i++) {
        if (s_obj[i].parent == parent && strcmp(s_obj[i].name, name) == 0) return i + 1;
    }
    return 0;
}

static uint32_t obj_add(uint32_t parent, const char *name, bool dir)
{
    uint32_t h = obj_find(parent, name);
    if (!h) {
        if (s_nobj == s_cap) {
            uint32_t nc = s_cap ? s_cap * 2 : 256;
            obj_t *n = heap_caps_realloc(s_obj, nc * sizeof(obj_t), MALLOC_CAP_SPIRAM);
            if (!n) return 0;
            s_obj = n;
            s_cap = nc;
        }
        char *copy = heap_caps_malloc(strlen(name) + 1, MALLOC_CAP_SPIRAM);
        if (!copy) return 0;
        strcpy(copy, name);
        s_obj[s_nobj] = (obj_t){ .parent = parent, .name = copy, .flags = 0 };
        h = ++s_nobj;
    }
    obj_t *o = &s_obj[h - 1];
    o->flags = (o->flags & OBJ_LISTED) | OBJ_ALIVE | (dir ? OBJ_DIR : 0);
    if (!dir) o->flags &= ~OBJ_LISTED;
    return h;
}

static void obj_kill(uint32_t h)
{
    if (h == 0 || h > s_nobj) return;
    s_obj[h - 1].flags = 0;
    for (uint32_t i = 0; i < s_nobj; i++) {          // и всё, что было внутри папки
        if (s_obj[i].parent == h && s_obj[i].flags) obj_kill(i + 1);
    }
}

// Полный путь объекта. Под s_mx.
static bool obj_path(uint32_t h, char *out, size_t size)
{
    const char *root = storage_root();
    if (!root) return false;
    uint32_t chain[32];
    int n = 0;
    while (h) {
        obj_t *o = obj_get(h);
        if (!o || n == 32) return false;
        chain[n++] = h;
        h = o->parent;
    }
    size_t len = strlcpy(out, root, size);
    for (int i = n - 1; i >= 0; i--) {
        len += snprintf(out + len, len < size ? size - len : 0, "/%s", s_obj[chain[i] - 1].name);
        if (len >= size) return false;
    }
    return true;
}

static bool hidden_name(const char *n)
{
    return n[0] == '.' || strcmp(n, "System Volume Information") == 0;
}

/* ------------------------------------------------------------------ события для компьютера */

typedef struct { uint16_t code; uint32_t handle; } evt_t;
static evt_t s_evq[16];
static volatile uint8_t s_evq_head = 0, s_evq_tail = 0;
static uint8_t s_evt_buf[16] __attribute__((aligned(4)));

static void evt_push(uint16_t code, uint32_t h)
{
    uint8_t next = (s_evq_head + 1) % 16;
    if (next == s_evq_tail) return;                   // очередь полна — компьютер всё равно перечитает папку
    s_evq[s_evq_head] = (evt_t){ code, h };
    s_evq_head = next;
}

static void evt_flush(void)
{
    if (s_evq_tail == s_evq_head || !s_session || !tud_mtp_mounted()) return;
    if (usbd_edpt_busy(0, EP_EVT) || !usbd_edpt_claim(0, EP_EVT)) return;
    evt_t e = s_evq[s_evq_tail];
    // Событие в виде контейнера: длина, тип 4, код, транзакция, параметр (номер объекта)
    uint32_t len = 16;
    uint16_t type = MTP_CONTAINER_TYPE_EVENT_BLOCK;
    uint32_t tid = 0;
    memcpy(s_evt_buf, &len, 4);
    memcpy(s_evt_buf + 4, &type, 2);
    memcpy(s_evt_buf + 6, &e.code, 2);
    memcpy(s_evt_buf + 8, &tid, 4);
    memcpy(s_evt_buf + 12, &e.handle, 4);
    if (usbd_edpt_xfer(0, EP_EVT, s_evt_buf, 16, false)) {
        s_evq_tail = (s_evq_tail + 1) % 16;
    } else {
        usbd_edpt_release(0, EP_EVT);
    }
}

void usb_mtp_poll(void)
{
    if (!s_started) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    evt_flush();
    xSemaphoreGive(s_mx);
}

void usb_mtp_notify(const char *full_path)
{
    if (!s_started || !s_session || !full_path) return;
    const char *root = storage_root();
    size_t rl = root ? strlen(root) : 0;
    if (!root || strncmp(full_path, root, rl) != 0 || full_path[rl] != '/') return;
    char rel[PATH_LEN];
    strlcpy(rel, full_path + rl + 1, sizeof(rel));
    struct stat st;
    bool exists = stat(full_path, &st) == 0;

    xSemaphoreTake(s_mx, portMAX_DELAY);
    uint32_t parent = 0;
    bool listed = s_root_listed;
    char *save = NULL;
    char *part = strtok_r(rel, "/", &save);
    while (part) {
        char *next = strtok_r(NULL, "/", &save);
        if (hidden_name(part)) { listed = false; break; }
        if (!next) {
            if (!listed) break;                       // компьютер эту папку не открывал — сообщать незачем
            uint32_t h = obj_find(parent, part);
            obj_t *o = obj_get(h);
            if (exists && !o) {
                h = obj_add(parent, part, S_ISDIR(st.st_mode));
                if (h) evt_push(MTP_EVENT_OBJECT_ADDED, h);
            } else if (exists && o) {
                evt_push(MTP_EVENT_OBJECT_INFO_CHANGED, h);
            } else if (!exists && o) {
                obj_kill(h);
                evt_push(MTP_EVENT_OBJECT_REMOVED, h);
            }
            break;
        }
        uint32_t h = obj_find(parent, part);
        obj_t *o = obj_get(h);
        if (!o || !(o->flags & OBJ_DIR)) { listed = false; break; }
        listed = (o->flags & OBJ_LISTED) != 0;
        parent = h;
        part = next;
    }
    evt_flush();
    xSemaphoreGive(s_mx);
}

/* ------------------------------------------------------------------ строки и контейнеры */

static uint8_t *wpos(mtp_container_info_t *io)
{
    return io->payload + io->header->len - HDR;
}

static bool put(mtp_container_info_t *io, const void *d, uint32_t n)
{
    if (io->header->len + n > BUFSZ) return false;
    memcpy(wpos(io), d, n);
    io->header->len += n;
    return true;
}
static void put_u8(mtp_container_info_t *io, uint8_t v)   { put(io, &v, 1); }
static void put_u16(mtp_container_info_t *io, uint16_t v) { put(io, &v, 2); }
static void put_u32(mtp_container_info_t *io, uint32_t v) { put(io, &v, 4); }
static void put_u64(mtp_container_info_t *io, uint64_t v) { put(io, &v, 8); }

// UTF-8 -> строка MTP (длина в символах UTF-16 с нулём, затем UTF-16LE)
static void put_str(mtp_container_info_t *io, const char *s)
{
    uint16_t u[255];
    int n = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (*p && n < 252) {
        uint32_t c;
        if (*p < 0x80) c = *p++;
        else if ((*p & 0xE0) == 0xC0 && p[1]) { c = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F); p += 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) { c = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); p += 3; }
        else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            c = ((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F); p += 4;
        } else { c = '?'; p++; }
        if (c >= 0x10000) {
            c -= 0x10000;
            u[n++] = 0xD800 | (c >> 10);
            u[n++] = 0xDC00 | (c & 0x3FF);
        } else {
            u[n++] = (uint16_t)c;
        }
    }
    if (n == 0) { put_u8(io, 0); return; }
    u[n++] = 0;
    put_u8(io, (uint8_t)n);
    put(io, u, n * 2);
}

// Строка MTP -> UTF-8. Возвращает сколько байт заняла строка в наборе данных.
static uint32_t get_str(const uint8_t *p, uint32_t avail, char *out, size_t size)
{
    out[0] = 0;
    if (avail < 1) return avail;
    uint32_t n = p[0];
    if (1 + n * 2 > avail) return avail;
    size_t o = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t c = p[1 + i * 2] | (p[2 + i * 2] << 8);
        if (c == 0) break;
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n) {
            uint32_t lo = p[3 + i * 2] | (p[4 + i * 2] << 8);
            c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
            i++;
        }
        char b[4];
        int k;
        if (c < 0x80) { b[0] = c; k = 1; }
        else if (c < 0x800) { b[0] = 0xC0 | (c >> 6); b[1] = 0x80 | (c & 0x3F); k = 2; }
        else if (c < 0x10000) { b[0] = 0xE0 | (c >> 12); b[1] = 0x80 | ((c >> 6) & 0x3F); b[2] = 0x80 | (c & 0x3F); k = 3; }
        else { b[0] = 0xF0 | (c >> 18); b[1] = 0x80 | ((c >> 12) & 0x3F); b[2] = 0x80 | ((c >> 6) & 0x3F); b[3] = 0x80 | (c & 0x3F); k = 4; }
        if (o + k >= size) break;
        memcpy(out + o, b, k);
        o += k;
    }
    out[o] = 0;
    return 1 + n * 2;
}

static uint16_t format_of(const char *name, bool dir)
{
    if (dir) return MTP_OBJ_FORMAT_ASSOCIATION;
    const char *e = strrchr(name, '.');
    if (!e) return MTP_OBJ_FORMAT_UNDEFINED;
    e++;
    static const struct { const char *ext; uint16_t f; } map[] = {
        { "txt", MTP_OBJ_FORMAT_TEXT }, { "htm", MTP_OBJ_FORMAT_HTML }, { "html", MTP_OBJ_FORMAT_HTML },
        { "wav", MTP_OBJ_FORMAT_WAV }, { "mp3", MTP_OBJ_FORMAT_MP3 }, { "avi", MTP_OBJ_FORMAT_AVI },
        { "mpg", MTP_OBJ_FORMAT_MPEG }, { "mpeg", MTP_OBJ_FORMAT_MPEG }, { "jpg", MTP_OBJ_FORMAT_EXIF_JPEG },
        { "jpeg", MTP_OBJ_FORMAT_EXIF_JPEG }, { "bmp", MTP_OBJ_FORMAT_BMP }, { "gif", MTP_OBJ_FORMAT_GIF },
        { "png", MTP_OBJ_FORMAT_PNG }, { "tif", MTP_OBJ_FORMAT_TIFF }, { "tiff", MTP_OBJ_FORMAT_TIFF },
        { "wma", MTP_OBJ_FORMAT_WMA }, { "aac", MTP_OBJ_FORMAT_AAC }, { "m4a", MTP_OBJ_FORMAT_AAC },
        { "mp4", MTP_OBJ_FORMAT_MP4 },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcasecmp(e, map[i].ext) == 0) return map[i].f;
    }
    return MTP_OBJ_FORMAT_UNDEFINED;
}

// Время файлов на кубике хранится в UTC; компьютеру отдаём местное
static void put_date(mtp_container_info_t *io, time_t t)
{
    char s[24];
    t += (time_t)clock_tz_min() * 60;
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(s, sizeof(s), "%Y%m%dT%H%M%S", &tm);
    put_str(io, s);
}

static time_t parse_date(const char *s)
{
    struct tm tm = { 0 };
    if (strlen(s) < 15 || sscanf(s, "%4d%2d%2dT%2d%2d%2d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                                  &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6) return 0;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    time_t t = mktime(&tm);                           // часовой пояс системы — UTC
    return t > 0 ? t - (time_t)clock_tz_min() * 60 : 0;
}

/* ------------------------------------------------------------------ передача файлов */

static char s_path[PATH_LEN];                         // все команды MTP идут из одной задачи USB

// Отдача данных компьютеру (из памяти или из файла)
static struct {
    FILE *f;
    uint8_t *mem;
    char *vbuf;
    uint32_t total, off;
    bool held;
} s_tx;

// Приём файла от компьютера
static struct {
    bool pending;                                     // SendObjectInfo принят, ждём SendObject
    uint32_t handle, size;
    time_t mtime;
    FILE *f;
    char *vbuf;
    uint32_t expect, written;
    uint16_t err;
    bool held;
} s_rx;

static uint8_t s_info[1024];                          // набор данных SendObjectInfo
static uint32_t s_info_len;
static uint32_t s_send_parent_param;

static void tx_end(void)
{
    if (s_tx.f) fclose(s_tx.f);
    free(s_tx.vbuf);
    free(s_tx.mem);
    if (s_tx.held) storage_release();
    memset(&s_tx, 0, sizeof(s_tx));
}

static void rx_abort(void)
{
    if (s_rx.f) {
        fclose(s_rx.f);
        xSemaphoreTake(s_mx, portMAX_DELAY);
        if (obj_path(s_rx.handle, s_path, sizeof(s_path))) unlink(s_path);
        obj_kill(s_rx.handle);
        xSemaphoreGive(s_mx);
    }
    free(s_rx.vbuf);
    if (s_rx.held) storage_release();
    memset(&s_rx, 0, sizeof(s_rx));
}

static void tx_fill(uint8_t *dst, uint32_t n)
{
    if (s_tx.mem) {
        memcpy(dst, s_tx.mem + s_tx.off, n);
    } else if (s_tx.f) {
        size_t got = fread(dst, 1, n, s_tx.f);
        if (got < n) memset(dst + got, 0, n - got);
    } else {
        memset(dst, 0, n);
    }
    s_tx.off += n;
}

// Первая порция: заголовок + начало данных
static int32_t tx_start(tud_mtp_cb_data_t *cb)
{
    mtp_container_info_t *io = &cb->io_container;
    uint32_t room = BUFSZ - io->header->len;
    uint32_t n = s_tx.total < room ? s_tx.total : room;
    tx_fill(wpos(io), n);
    io->header->len += s_tx.total;
    tud_mtp_data_send(io);
    return 0;
}

static int32_t respond(tud_mtp_cb_data_t *cb, uint16_t code)
{
    mtp_container_info_t *io = &cb->io_container;
    io->header->len = HDR;
    io->header->code = code;
    tud_mtp_response_send(io);
    return 0;
}

static int32_t respond3(tud_mtp_cb_data_t *cb, uint16_t code, int np, uint32_t a, uint32_t b, uint32_t c)
{
    mtp_container_info_t *io = &cb->io_container;
    io->header->len = HDR;
    io->header->code = code;
    uint32_t p[3] = { a, b, c };
    for (int i = 0; i < np; i++) put_u32(io, p[i]);
    tud_mtp_response_send(io);
    return 0;
}

static int rm_tree(char *path, size_t size)
{
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) return unlink(path);
    DIR *d = opendir(path);
    if (!d) return -1;
    size_t len = strlen(path);
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (len + 1 + strlen(e->d_name) < size) {
            path[len] = '/';
            strcpy(path + len + 1, e->d_name);
            rm_tree(path, size);
            path[len] = 0;
        }
    }
    closedir(d);
    return rmdir(path);
}

/* ------------------------------------------------------------------ команды */

static int32_t op_device_info(tud_mtp_cb_data_t *cb)
{
    mtp_container_info_t *io = &cb->io_container;
    const esp_app_desc_t *app = esp_app_get_description();
    uint8_t mac[6] = { 0 };
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char serial[16];
    snprintf(serial, sizeof(serial), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    put_str(io, "CubiX");
    put_str(io, "CubiX");
    put_str(io, app->version);
    put_str(io, serial);
    tud_mtp_data_send(io);
    return 0;
}

static int32_t op_storage_info(tud_mtp_cb_data_t *cb)
{
    if (cb->command_container->params[0] != STORAGE_ID) return respond(cb, MTP_RESP_INVALID_STORAGE_ID);
    const char *root = storage_root();
    uint64_t total = 0, freeb = 0;
    if (root) esp_vfs_fat_info(root, &total, &freeb);
    bool sd = root && strcmp(root, "/sdcard") == 0;
    mtp_container_info_t *io = &cb->io_container;
    put_u16(io, sd ? MTP_STORAGE_TYPE_REMOVABLE_RAM : MTP_STORAGE_TYPE_FIXED_RAM);
    put_u16(io, MTP_FILESYSTEM_TYPE_GENERIC_HIERARCHICAL);
    put_u16(io, MTP_ACCESS_CAPABILITY_READ_WRITE);
    put_u64(io, total);
    put_u64(io, freeb);
    put_u32(io, 0xFFFFFFFFu);
    put_str(io, sd ? "microSD" : "Internal memory");
    put_str(io, "CubiX");
    tud_mtp_data_send(io);
    return 0;
}

static int32_t op_device_prop(tud_mtp_cb_data_t *cb)
{
    const mtp_container_command_t *cmd = cb->command_container;
    if ((uint16_t)cmd->params[0] != MTP_DEV_PROP_DEVICE_FRIENDLY_NAME) return respond(cb, MTP_RESP_DEVICE_PROP_NOT_SUPPORTED);
    mtp_container_info_t *io = &cb->io_container;
    if (cmd->header.code == MTP_OP_GET_DEVICE_PROP_DESC) {
        put_u16(io, MTP_DEV_PROP_DEVICE_FRIENDLY_NAME);
        put_u16(io, MTP_DATA_TYPE_STR);
        put_u8(io, MTP_MODE_GET);
        put_str(io, "CubiX");
        put_str(io, "CubiX");
        put_u8(io, 0);
    } else {
        put_str(io, "CubiX");
    }
    tud_mtp_data_send(io);
    return 0;
}

static int32_t op_object_handles(tud_mtp_cb_data_t *cb)
{
    const mtp_container_command_t *cmd = cb->command_container;
    uint32_t sid = cmd->params[0], parent = cmd->params[2];
    if (sid != 0xFFFFFFFFu && sid != STORAGE_ID) return respond(cb, MTP_RESP_INVALID_STORAGE_ID);
    if (parent == 0xFFFFFFFFu) parent = 0;
    if (!storage_acquire()) return respond(cb, MTP_RESP_STORE_NOT_AVAILABLE);

    xSemaphoreTake(s_mx, portMAX_DELAY);
    uint16_t err = 0;
    if (parent && (!obj_get(parent) || !(obj_get(parent)->flags & OBJ_DIR))) err = MTP_RESP_INVALID_PARENT_OBJECT;
    else if (!obj_path(parent, s_path, sizeof(s_path))) err = MTP_RESP_GENERAL_ERROR;
    DIR *d = err ? NULL : opendir(s_path);
    if (!err && !d) err = MTP_RESP_GENERAL_ERROR;
    uint32_t cap = 64, count = 0;
    uint32_t *list = err ? NULL : heap_caps_malloc((cap + 1) * 4, MALLOC_CAP_SPIRAM);
    if (!err && !list) err = MTP_RESP_GENERAL_ERROR;
    if (!err) {
        // Всё, что было в папке раньше, считаем удалённым, пока не найдём заново
        for (uint32_t i = 0; i < s_nobj; i++) {
            if (s_obj[i].parent == parent && s_obj[i].flags) s_obj[i].flags &= ~OBJ_ALIVE;
        }
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || hidden_name(e->d_name)) continue;
            uint32_t h = obj_add(parent, e->d_name, e->d_type == DT_DIR);
            if (!h) continue;
            if (count == cap) {
                uint32_t *n = heap_caps_realloc(list, (cap * 2 + 1) * 4, MALLOC_CAP_SPIRAM);
                if (!n) break;
                list = n;
                cap *= 2;
            }
            list[1 + count++] = h;
        }
        if (parent) obj_get(parent)->flags |= OBJ_LISTED;
        else s_root_listed = true;
    }
    if (d) closedir(d);
    xSemaphoreGive(s_mx);
    storage_release();
    if (err) { free(list); return respond(cb, err); }

    tx_end();
    list[0] = count;
    s_tx.mem = (uint8_t *)list;
    s_tx.total = 4 + count * 4;
    return tx_start(cb);
}

static int32_t op_object_info(tud_mtp_cb_data_t *cb)
{
    uint32_t h = cb->command_container->params[0];
    xSemaphoreTake(s_mx, portMAX_DELAY);
    obj_t *o = obj_get(h);
    bool ok = o && obj_path(h, s_path, sizeof(s_path));
    uint32_t parent = o ? o->parent : 0;
    bool dir = o && (o->flags & OBJ_DIR);
    char name[256];
    if (o) strlcpy(name, o->name, sizeof(name));
    xSemaphoreGive(s_mx);
    if (!ok) return respond(cb, MTP_RESP_INVALID_OBJECT_HANDLE);

    struct stat st = { 0 };
    if (stat(s_path, &st) != 0) {
        if (s_rx.pending && s_rx.handle == h) st.st_size = s_rx.size;   // файл ещё не прислали
        else return respond(cb, MTP_RESP_INVALID_OBJECT_HANDLE);
    }
    mtp_container_info_t *io = &cb->io_container;
    uint64_t size = dir ? 0 : (uint64_t)st.st_size;
    put_u32(io, STORAGE_ID);
    put_u16(io, format_of(name, dir));
    put_u16(io, MTP_PROTECTION_STATUS_NO_PROTECTION);
    put_u32(io, size > 0xFFFFFFFEu ? 0xFFFFFFFFu : (uint32_t)size);
    put_u16(io, MTP_OBJ_FORMAT_UNDEFINED);   // эскиз
    put_u32(io, 0);
    put_u32(io, 0);
    put_u32(io, 0);
    put_u32(io, 0);                          // размеры картинки
    put_u32(io, 0);
    put_u32(io, 0);
    put_u32(io, parent);
    put_u16(io, dir ? MTP_ASSOCIATION_GENERIC_FOLDER : MTP_ASSOCIATION_UNDEFINED);
    put_u32(io, 0);
    put_u32(io, 0);
    put_str(io, name);
    put_date(io, st.st_mtime);
    put_date(io, st.st_mtime);
    put_u8(io, 0);                           // ключевые слова
    tud_mtp_data_send(io);
    return 0;
}

static int32_t op_get_object(tud_mtp_cb_data_t *cb, bool partial)
{
    const mtp_container_command_t *cmd = cb->command_container;
    uint32_t h = cmd->params[0];
    xSemaphoreTake(s_mx, portMAX_DELAY);
    obj_t *o = obj_get(h);
    bool ok = o && !(o->flags & OBJ_DIR) && obj_path(h, s_path, sizeof(s_path));
    xSemaphoreGive(s_mx);
    if (!ok) return respond(cb, MTP_RESP_INVALID_OBJECT_HANDLE);
    if (!storage_acquire()) return respond(cb, MTP_RESP_STORE_NOT_AVAILABLE);
    tx_end();
    s_tx.held = true;
    struct stat st;
    s_tx.f = stat(s_path, &st) == 0 ? fopen(s_path, "rb") : NULL;
    if (!s_tx.f) { tx_end(); return respond(cb, MTP_RESP_INVALID_OBJECT_HANDLE); }
    s_tx.vbuf = heap_caps_malloc(IO_VBUF, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (s_tx.vbuf) setvbuf(s_tx.f, s_tx.vbuf, _IOFBF, IO_VBUF);
    uint32_t size = st.st_size;
    if (partial) {
        uint32_t off = cmd->params[1], max = cmd->params[2];
        if (off > size) off = size;
        fseek(s_tx.f, off, SEEK_SET);
        size -= off;
        if (size > max) size = max;
    }
    s_tx.total = size;
    return tx_start(cb);
}

static int32_t op_delete(tud_mtp_cb_data_t *cb)
{
    uint32_t h = cb->command_container->params[0];
    if (h == 0xFFFFFFFFu) return respond(cb, MTP_RESP_OPERATION_NOT_SUPPORTED);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool ok = obj_get(h) && obj_path(h, s_path, sizeof(s_path));
    xSemaphoreGive(s_mx);
    if (!ok) return respond(cb, MTP_RESP_INVALID_OBJECT_HANDLE);
    if (!storage_acquire()) return respond(cb, MTP_RESP_STORE_NOT_AVAILABLE);
    int r = rm_tree(s_path, sizeof(s_path));
    storage_release();
    if (r != 0) return respond(cb, MTP_RESP_ACCESS_DENIED);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    obj_kill(h);
    xSemaphoreGive(s_mx);
    storage_update_usage();
    ESP_LOGI(TAG, "Deleted over USB: %s", s_path);
    return respond(cb, MTP_RESP_OK);
}

static int32_t op_send_info_cmd(tud_mtp_cb_data_t *cb)
{
    const mtp_container_command_t *cmd = cb->command_container;
    if (cmd->params[0] != 0 && cmd->params[0] != 0xFFFFFFFFu && cmd->params[0] != STORAGE_ID)
        return respond(cb, MTP_RESP_INVALID_STORAGE_ID);
    if (s_rx.f) rx_abort();
    s_rx.pending = false;
    s_info_len = 0;
    s_send_parent_param = cmd->params[1];
    tud_mtp_data_receive(&cb->io_container);
    return 0;
}

static int32_t op_send_info_done(tud_mtp_cb_data_t *cb)
{
    if (s_info_len < sizeof(mtp_object_info_header_t) + 1) return respond(cb, MTP_RESP_INVALID_DATASET);
    mtp_object_info_header_t hdr;
    memcpy(&hdr, s_info, sizeof(hdr));
    const uint8_t *p = s_info + sizeof(hdr);
    uint32_t left = s_info_len - sizeof(hdr);
    char name[256], dc[32], dm[32];
    uint32_t used = get_str(p, left, name, sizeof(name));
    p += used; left -= used;
    used = get_str(p, left, dc, sizeof(dc));
    p += used; left -= used;
    get_str(p, left, dm, sizeof(dm));
    if (!name[0] || strchr(name, '/') || strchr(name, '\\') || !strcmp(name, ".") || !strcmp(name, ".."))
        return respond(cb, MTP_RESP_INVALID_DATASET);
    bool dir = hdr.object_format == MTP_OBJ_FORMAT_ASSOCIATION;

    uint32_t parent = s_send_parent_param;
    if (parent == 0xFFFFFFFFu) parent = 0;
    if (!storage_acquire()) return respond(cb, MTP_RESP_STORE_NOT_AVAILABLE);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    uint16_t err = 0;
    obj_t *po = parent ? obj_get(parent) : NULL;
    if (parent && (!po || !(po->flags & OBJ_DIR))) err = MTP_RESP_INVALID_PARENT_OBJECT;
    else if (!obj_path(parent, s_path, sizeof(s_path))) err = MTP_RESP_GENERAL_ERROR;
    size_t len = strlen(s_path);
    if (!err && len + 1 + strlen(name) >= sizeof(s_path)) err = MTP_RESP_INVALID_DATASET;
    uint32_t h = 0;
    if (!err) {
        s_path[len] = '/';
        strcpy(s_path + len + 1, name);
        struct stat st;
        bool exists = stat(s_path, &st) == 0;
        if (dir) {
            if (exists && !S_ISDIR(st.st_mode)) err = MTP_RESP_ACCESS_DENIED;
            else if (!exists && mkdir(s_path, 0775) != 0) err = MTP_RESP_ACCESS_DENIED;
        } else {
            if (exists && S_ISDIR(st.st_mode)) err = MTP_RESP_ACCESS_DENIED;
            uint64_t total = 0, freeb = 0;
            esp_vfs_fat_info(storage_root(), &total, &freeb);
            if (!err && (uint64_t)hdr.object_compressed_size + 64 * 1024 > freeb) err = MTP_RESP_STORE_FULL;
        }
        if (!err) {
            h = obj_add(parent, name, dir);
            if (!h) err = MTP_RESP_GENERAL_ERROR;
        }
    }
    xSemaphoreGive(s_mx);
    storage_release();
    if (err) return respond(cb, err);
    if (!dir) {
        s_rx.pending = true;
        s_rx.handle = h;
        s_rx.size = hdr.object_compressed_size;
        s_rx.mtime = parse_date(dm[0] ? dm : dc);
    } else {
        ESP_LOGI(TAG, "Folder created over USB: %s", name);
    }
    return respond3(cb, MTP_RESP_OK, 3, STORAGE_ID, s_send_parent_param ? s_send_parent_param : 0xFFFFFFFFu, h);
}

static int32_t op_send_object_cmd(tud_mtp_cb_data_t *cb)
{
    if (!s_rx.pending) return respond(cb, MTP_RESP_NO_VALID_OBJECTINFO);
    s_rx.pending = false;
    s_rx.held = storage_acquire();
    s_rx.err = s_rx.held ? 0 : MTP_RESP_STORE_NOT_AVAILABLE;
    if (!s_rx.err) {
        xSemaphoreTake(s_mx, portMAX_DELAY);
        bool ok = obj_path(s_rx.handle, s_path, sizeof(s_path));
        xSemaphoreGive(s_mx);
        s_rx.f = ok ? fopen(s_path, "wb") : NULL;
        if (!s_rx.f) s_rx.err = MTP_RESP_ACCESS_DENIED;
        else {
            s_rx.vbuf = heap_caps_malloc(IO_VBUF, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
            if (s_rx.vbuf) setvbuf(s_rx.f, s_rx.vbuf, _IOFBF, IO_VBUF);
        }
    }
    s_rx.written = 0;
    s_rx.expect = HDR + s_rx.size;
    mtp_container_info_t *io = &cb->io_container;
    io->header->len = s_rx.expect;
    tud_mtp_data_receive(io);                         // данные принимаем даже при ошибке, ответим в конце
    return 0;
}

static void rx_write(const uint8_t *d, uint32_t n)
{
    if (!n) return;
    if (s_rx.f && !s_rx.err && fwrite(d, 1, n, s_rx.f) != n) s_rx.err = MTP_RESP_STORE_FULL;
    s_rx.written += n;
}

static int32_t op_send_object_data(tud_mtp_cb_data_t *cb)
{
    mtp_container_info_t *io = &cb->io_container;
    uint32_t n = io->payload_bytes;
    uint32_t need = s_rx.expect - HDR;
    if (n == 0 && s_rx.written < need && need - s_rx.written <= BUFSZ) {
        // Последняя порция ровно на весь буфер: драйвер ждал пустой пакет и не отдал её — данные ещё в буфере
        uint32_t miss = need - s_rx.written;
        rx_write(io->payload + (BUFSZ - miss), miss);
    } else {
        if (s_rx.written + n > need) n = need - s_rx.written;
        rx_write(io->payload, n);
    }
    if (cb->total_xferred_bytes < s_rx.expect) tud_mtp_data_receive(io);
    return 0;
}

static int32_t op_send_object_done(tud_mtp_cb_data_t *cb)
{
    uint16_t err = s_rx.err;
    if (!err && s_rx.written < s_rx.expect - HDR) err = MTP_RESP_INCOMPLETE_TRANSFER;
    if (s_rx.f && fclose(s_rx.f) != 0 && !err) err = MTP_RESP_STORE_FULL;
    s_rx.f = NULL;
    free(s_rx.vbuf);
    s_rx.vbuf = NULL;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool ok = obj_path(s_rx.handle, s_path, sizeof(s_path));
    if (err) {
        if (ok) unlink(s_path);
        obj_kill(s_rx.handle);
    }
    xSemaphoreGive(s_mx);
    if (!err && ok && s_rx.mtime) {
        struct utimbuf ut = { .actime = s_rx.mtime, .modtime = s_rx.mtime };
        utime(s_path, &ut);
    }
    if (s_rx.held) storage_release();
    if (!err) ESP_LOGI(TAG, "Received over USB: %s (%u bytes)", s_path, (unsigned)s_rx.written);
    else ESP_LOGW(TAG, "USB file not saved (0x%04x): %s", err, s_path);
    memset(&s_rx, 0, sizeof(s_rx));
    storage_update_usage();
    return respond(cb, err ? err : MTP_RESP_OK);
}

/* ------------------------------------------------------------------ обратные вызовы TinyUSB */

int32_t tud_mtp_command_received_cb(tud_mtp_cb_data_t *cb)
{
    const mtp_container_command_t *cmd = cb->command_container;
    uint16_t code = cmd->header.code;
    if (s_tx.f || s_tx.mem) tx_end();                 // прошлую передачу прервали
    if (s_rx.f) rx_abort();

    switch (code) {
    case MTP_OP_GET_DEVICE_INFO:
        return op_device_info(cb);
    case MTP_OP_OPEN_SESSION:
        xSemaphoreTake(s_mx, portMAX_DELAY);
        objs_reset();
        s_session = true;
        xSemaphoreGive(s_mx);
        s_rx.pending = false;
        ESP_LOGI(TAG, "Computer opened CubiX (MTP)");
        return respond(cb, MTP_RESP_OK);
    case MTP_OP_CLOSE_SESSION:
        s_session = false;
        return respond(cb, MTP_RESP_OK);
    default:
        break;
    }
    if (!s_session) return respond(cb, MTP_RESP_SESSION_NOT_OPEN);

    switch (code) {
    case MTP_OP_GET_STORAGE_IDS: {
        mtp_container_info_t *io = &cb->io_container;
        put_u32(io, 1);
        put_u32(io, STORAGE_ID);
        tud_mtp_data_send(io);
        return 0;
    }
    case MTP_OP_GET_STORAGE_INFO:      return op_storage_info(cb);
    case MTP_OP_GET_DEVICE_PROP_DESC:
    case MTP_OP_GET_DEVICE_PROP_VALUE: return op_device_prop(cb);
    case MTP_OP_GET_OBJECT_HANDLES:    return op_object_handles(cb);
    case MTP_OP_GET_OBJECT_INFO:       return op_object_info(cb);
    case MTP_OP_GET_OBJECT:            return op_get_object(cb, false);
    case MTP_OP_GET_PARTIAL_OBJECT:    return op_get_object(cb, true);
    case MTP_OP_DELETE_OBJECT:         return op_delete(cb);
    case MTP_OP_SEND_OBJECT_INFO:      return op_send_info_cmd(cb);
    case MTP_OP_SEND_OBJECT:           return op_send_object_cmd(cb);
    default:
        ESP_LOGW(TAG, "Unsupported MTP operation 0x%04x", code);
        return respond(cb, MTP_RESP_OPERATION_NOT_SUPPORTED);
    }
}

int32_t tud_mtp_data_xfer_cb(tud_mtp_cb_data_t *cb)
{
    mtp_container_info_t *io = &cb->io_container;
    switch (cb->command_container->header.code) {
    case MTP_OP_SEND_OBJECT_INFO: {
        uint32_t n = io->payload_bytes;
        if (s_info_len + n > sizeof(s_info)) n = sizeof(s_info) - s_info_len;
        memcpy(s_info + s_info_len, io->payload, n);
        s_info_len += n;
        if (cb->total_xferred_bytes < io->header->len && io->header->len <= HDR + sizeof(s_info)) tud_mtp_data_receive(io);
        return 0;
    }
    case MTP_OP_SEND_OBJECT:
        return op_send_object_data(cb);
    default: {
        // Продолжение отдачи (список, файл): следующая порция
        uint32_t left = s_tx.total - s_tx.off;
        uint32_t n = left < io->payload_bytes ? left : io->payload_bytes;
        if (n) {
            tx_fill(io->payload, n);
            tud_mtp_data_send(io);
        }
        return 0;
    }
    }
}

int32_t tud_mtp_data_complete_cb(tud_mtp_cb_data_t *cb)
{
    const mtp_container_command_t *cmd = cb->command_container;
    switch (cmd->header.code) {
    case MTP_OP_SEND_OBJECT_INFO:
        return op_send_info_done(cb);
    case MTP_OP_SEND_OBJECT:
        return op_send_object_done(cb);
    case MTP_OP_GET_PARTIAL_OBJECT: {
        uint32_t sent = s_tx.total;
        tx_end();
        return respond3(cb, cb->xfer_result == XFER_RESULT_SUCCESS ? MTP_RESP_OK : MTP_RESP_INCOMPLETE_TRANSFER, 1, sent, 0, 0);
    }
    default:
        tx_end();
        return respond(cb, cb->xfer_result == XFER_RESULT_SUCCESS ? MTP_RESP_OK : MTP_RESP_GENERAL_ERROR);
    }
}

int32_t tud_mtp_response_complete_cb(tud_mtp_cb_data_t *cb)
{
    (void)cb;
    return 0;
}

bool tud_mtp_request_cancel_cb(tud_mtp_request_cb_data_t *cb)
{
    (void)cb;
    ESP_LOGW(TAG, "Computer cancelled the transfer");
    tx_end();
    if (s_rx.f) rx_abort();
    return true;
}

bool tud_mtp_request_device_reset_cb(tud_mtp_request_cb_data_t *cb)
{
    (void)cb;
    tx_end();
    if (s_rx.f) rx_abort();
    return true;
}

int32_t tud_mtp_request_get_device_status_cb(tud_mtp_request_cb_data_t *cb)
{
    uint16_t st[2] = { 4, MTP_RESP_OK };
    memcpy(cb->buf, st, 4);
    return 4;
}

/* ------------------------------------------------------------------ запуск */

bool usb_mtp_connected(void)
{
    return s_started && s_session && tud_mtp_mounted();
}

void usb_mtp_on_detach(void)
{
    s_session = false;
    tx_end();
    if (s_rx.f) rx_abort();
}

esp_err_t usb_mtp_start(tinyusb_event_cb_t event_cb)
{
    s_mx = xSemaphoreCreateMutex();
    s_started = true;
    tinyusb_config_t tcfg = TINYUSB_DEFAULT_CONFIG(event_cb);
    tcfg.task.size = 8192;
    tcfg.descriptor.device = &s_dev_desc;
    tcfg.descriptor.string = s_strings;
    tcfg.descriptor.string_count = sizeof(s_strings) / sizeof(s_strings[0]);
    tcfg.descriptor.full_speed_config = s_cfg_desc;
    esp_err_t err = tinyusb_driver_install(&tcfg);
    if (err != ESP_OK) {
        s_started = false;
        ESP_LOGE(TAG, "USB (MTP) failed to start: %s", esp_err_to_name(err));
    }
    return err;
}
