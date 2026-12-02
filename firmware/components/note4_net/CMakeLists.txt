idf_component_register(
    SRCS
        "note4_ed25519.cc"
        "note4_http.cc"
        "note4_wifi.cc"
        "note4_time_sync.cc"
        "note4_weather_client.cc"
        "note4_quote_client.cc"
        "note4_sync_manager.cc"
    INCLUDE_DIRS "include"
    REQUIRES
        esp_wifi
        esp_netif
        esp_event
        esp_http_client
        esp_timer
        mbedtls
        json
        nvs_flash
        zectrix_board
        note4_config
        note4_ui
)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
