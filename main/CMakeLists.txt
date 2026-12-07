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
        "mtp_driver.c"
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

