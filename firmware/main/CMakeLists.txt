idf_component_register(
    SRCS
        "app_main.cc"
        "note4_sys_metrics.cc"
    INCLUDE_DIRS "."
    REQUIRES
        zectrix_epd
        zectrix_board
        note4_config
        note4_ui
        note4_net
        note4_audio
        note4_plugins
        note4_cli
        esp_pm
        esp_timer
        spi_flash
        app_update
        bootloader_support
        nvs_flash
        json
)

target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
