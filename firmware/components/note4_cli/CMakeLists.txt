idf_component_register(
    SRCS
        "note4_cli_log_hub.cc"
        "note4_cli_mdns.cc"
        "note4_cli_rpc.cc"
        "note4_cli_usb.cc"
        "note4_cli_http.cc"
        "note4_cli_ble.cc"
        "note4_cli_server.cc"
    INCLUDE_DIRS "include"
    REQUIRES
        note4_config
        note4_net
        note4_plugins
        note4_ui
        zectrix_board
        esp_http_server
        esp_driver_usb_serial_jtag
        bt
        json
        mbedtls
        spi_flash
        esp_partition
        app_update
        esp_system
        esp_pm
        esp_timer
        esp_wifi
        esp_netif
        lwip
        nvs_flash
        spiffs
)

target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
