idf_component_register(
    SRCS "app_main.c" "net_state.c" "wifi_mgr.c" "dns_captive.c" "logbuf.c" "epd.c" "screen.c" "views.c" "web_server.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web/index.html"
    REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_http_server app_update esp_timer
             esp_driver_gpio esp_driver_spi lwip esp_app_format esp_partition
)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)
