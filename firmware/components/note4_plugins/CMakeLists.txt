idf_component_register(
    SRCS
        "note4_plugin_runtime.cc"
        "note4_plugin_manager.cc"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES
        json
        spiffs
        esp_http_client
        mbedtls
        note4_config
        note4_ui
        note4_net
)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
