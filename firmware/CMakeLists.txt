cmake_minimum_required(VERSION 3.16)

# Single source of truth for firmware & CLI version: repository root VERSION file.
set(_CODE_BUDDY_VERSION_FILE "${CMAKE_CURRENT_LIST_DIR}/../VERSION")
if(EXISTS "${_CODE_BUDDY_VERSION_FILE}")
    file(STRINGS "${_CODE_BUDDY_VERSION_FILE}" _CODE_BUDDY_VERSION LIMIT_COUNT 1)
    string(STRIP "${_CODE_BUDDY_VERSION}" _CODE_BUDDY_VERSION)
    if(_CODE_BUDDY_VERSION STREQUAL "")
        message(FATAL_ERROR "Root VERSION file is empty: ${_CODE_BUDDY_VERSION_FILE}")
    endif()
    set(PROJECT_VER "${_CODE_BUDDY_VERSION}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_CODE_BUDDY_VERSION_FILE}")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(zectrix_note4_dashboard)
