// MTP-драйвер из TinyUSB (есть внутри esp_tinyusb, но там не собирается) — собираем его здесь
// с включённым MTP и нашими настройками.
#include "mtp_cfg.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include "class/mtp/mtp_device.c"
#pragma GCC diagnostic pop
