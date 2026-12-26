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
        "alarm.c"
        "audio.c"
        "ble.c"
        "imu.c"
        "sensors.c"
        "media.c"
        "smb_share.c"
        "peer.c"
        "eta.c"
        ${FONT_SRCS}
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web/index.html"
    EMBED_FILES "sounds/io.ima" "sounds/rhea.ima" "sounds/tethys.ima" "sounds/timer.ima" "sounds/argon.ima"
                "img/splash.l8" "img/cubix.ico" "img/apple-touch-icon.png"
    REQUIRES
        esp_wifi esp_netif esp_event nvs_flash esp_http_server app_update
        esp_timer fatfs vfs wear_levelling sdmmc esp_driver_sdmmc esp_driver_gpio esp_driver_i2c esp_driver_tsens
        lwip espressif__cjson esp_app_format esp_partition XPowersLib espressif__esp_tinyusb bt smb_server
)

# lvgl.h подключается напрямую (нужно для файлов шрифтов)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)


# Доработки драйвера MTP (см. конец usb_mtp.c): перехват вызовов TinyUSB и доступ к внутренностям esp_tinyusb
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=mtpd_control_xfer_cb" "-Wl,--wrap=usbd_edpt_xfer" "-Wl,--wrap=mtpd_xfer_cb" "-Wl,--wrap=tud_mtp_data_send"
    "-Wl,--wrap=mtp_op_get_device_property")
idf_component_get_property(tusb_dir espressif__esp_tinyusb COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE "${tusb_dir}/include_private")
