# Звуки — те же файлы, что у кубика; значок свой (чёрный кубик на белом)
set(CUBE "../../main")

idf_component_register(
    SRCS "app_main.c" "app_state.c" "audio.c" "bat.c" "board.c" "buttons.c" "cfg.c" "clock.c" "dns_captive.c" "epd.c" "eta.c"
         "health.c" "logbuf.c" "nap.c" "screen.c" "shtc3.c" "storage.c" "sync.c" "ui.c" "usb_mtp.c" "views.c"
         "web_server.c" "wifi_mgr.c" "fonts/font_time.c"
         "fonts/font_big_b.c" "fonts/font_big_l.c" "fonts/font_date.c" "fonts/font_row.c" "fonts/font_day.c"
         "fonts/font_big96_b.c" "fonts/font_big96_l.c" "fonts/font_eta50.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web/index.html"
    EMBED_FILES "img/cubix_paper.ico" "img/apple-touch-icon.png"
                "${CUBE}/sounds/io.ima" "${CUBE}/sounds/rhea.ima" "${CUBE}/sounds/tethys.ima"
    REQUIRES esp_adc esp_wifi esp_netif esp_event nvs_flash esp_http_server esp_http_client app_update esp_app_format
             esp_timer esp_partition fatfs vfs wear_levelling sdmmc esp_driver_sdmmc esp_driver_gpio esp_driver_i2c
             esp_driver_i2s esp_driver_spi lwip lvgl__lvgl espressif__mdns
             espressif__cjson espressif__esp_tinyusb espressif__esp_codec_dev
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)

# Доработки драйвера MTP (см. usb_mtp.c): перехват вызовов TinyUSB и доступ к внутренностям esp_tinyusb
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=mtpd_control_xfer_cb" "-Wl,--wrap=usbd_edpt_xfer" "-Wl,--wrap=mtpd_xfer_cb" "-Wl,--wrap=tud_mtp_data_send"
    "-Wl,--wrap=mtp_op_get_device_property")
idf_component_get_property(tusb_dir espressif__esp_tinyusb COMPONENT_DIR)
target_include_directories(${COMPONENT_LIB} PRIVATE "${tusb_dir}/include_private")
