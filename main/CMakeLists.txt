file(GLOB FONT_SRCS "fonts/*.c")

idf_component_register(
    SRCS
        "app_main.c"
        "app_state.c"
        "clock.c"
        "health.c"
        "pmu.cpp"
        "buttons.c"
        "wifi_mgr.c"
        "dns_captive.c"
        "storage.c"
        "web_server.c"
        "ui.c"
        "display.c"
        "logbuf.c"
        "usb_mtp.c"
        ${FONT_SRCS}
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web/index.html"
    REQUIRES
        esp_wifi esp_netif esp_event nvs_flash esp_http_server app_update
        esp_timer fatfs vfs wear_levelling sdmmc esp_driver_sdmmc esp_driver_gpio esp_driver_i2c
        lwip json esp_app_format esp_partition XPowersLib espressif__esp_tinyusb
)

# lvgl.h подключается напрямую (нужно для файлов шрифтов)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)

# Режим «как телефон» (MTP): драйвер MTP есть в TinyUSB внутри esp_tinyusb, но там не собирается.
# Собираем его здесь вместе с usb_mtp.c, с включённым MTP и своими настройками (mtp_cfg.h).
idf_component_get_property(tusb_dir espressif__esp_tinyusb COMPONENT_DIR)
set(MTP_DRIVER_SRC "${tusb_dir}/tinyusb/src/class/mtp/mtp_device.c")
target_sources(${COMPONENT_LIB} PRIVATE "${MTP_DRIVER_SRC}")
set_source_files_properties("${MTP_DRIVER_SRC}" "${CMAKE_CURRENT_LIST_DIR}/usb_mtp.c"
    PROPERTIES
        COMPILE_DEFINITIONS "CFG_TUD_MTP=1"
        COMPILE_OPTIONS "-include;${CMAKE_CURRENT_LIST_DIR}/mtp_cfg.h;-Wno-error")
