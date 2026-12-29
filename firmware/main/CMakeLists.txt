file(GLOB APP_SRCS "ui/*.c" "ui/assets/*.c" "ui/fonts/*.c" "model/*.c" "hub/*.c")
idf_component_register(SRCS "app_main.c" "board/bsp_display.c"
                            "services/settings.c" "services/net.c" "services/console.c" "services/ota.c" "services/diag.c"
                            "services/web.c" "services/web_api.c" "services/web_assets.c" "services/portal.c" ${APP_SRCS}
                       INCLUDE_DIRS "." "board" "model" "hub" "services" "ui"
                       PRIV_REQUIRES driver esp_lcd esp_lcd_axs15231b esp_lcd_touch esp_lvgl_port lvgl
                                     nvs_flash esp_wifi esp_netif esp_event esp_websocket_client
                                     json mbedtls esp_timer esp_http_client esp-tls esp_driver_usb_serial_jtag esp_vfs_console
                                     esp_http_server app_update esp_app_format mdns)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)
# services/diag.c keeps where the panel crashed for /status after the restart
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler")
