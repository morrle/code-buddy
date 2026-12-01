idf_component_register(
    SRCS "note4_chime.cc"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES zectrix_board
)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
