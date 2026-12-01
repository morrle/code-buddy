idf_component_register(
    SRCS
        "note4_canvas.cc"
        "note4_fonts.cc"
        "note4_lunar.cc"
        "note4_status_bar.cc"
        "note4_page_manager.cc"
        "note4_minus_one_page.cc"
        "note4_text_stream.cc"
        "note4_settings_ui.cc"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "." "font"
    REQUIRES
        zectrix_epd
        zectrix_board
        note4_config
)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
