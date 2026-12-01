idf_component_register(
    SRCS "note4_config.cc"
    INCLUDE_DIRS "include"
    REQUIRES nvs_flash
)

idf_build_get_property(_note4_project_ver PROJECT_VER)
if(_note4_project_ver)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC
        NOTE4_APP_VERSION="${_note4_project_ver}"
        NOTE4_APP_VERSION_TAG="v${_note4_project_ver}"
    )
endif()

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
