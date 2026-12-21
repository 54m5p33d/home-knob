file(GLOB ASSETS "assets/*.c")
idf_component_register(SRCS "main.c" "display.c" "input.c" "console.c" "usb.c" "net.c" "cloud.c" "ha.c" ${ASSETS} INCLUDE_DIRS "." "assets" EMBED_TXTFILES "web.html"
    PRIV_REQUIRES esp_lcd esp_driver_gpio esp_driver_i2c esp_driver_pcnt esp_driver_ledc esp_driver_usb_serial_jtag esp_wifi esp_netif esp_event esp_http_server esp_http_client mbedtls json esp_app_format esp_timer nvs_flash esp_psram app_update)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wno-misleading-indentation)
