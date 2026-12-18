cmake_minimum_required(VERSION 3.21)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(mpv_joc_native LANGUAGES C CXX)
    add_subdirectory("${DEKOPHONY_SOURCE}" dekophony EXCLUDE_FROM_ALL)
endif()

# mpv consumes a small C interface. Leave Dekophony's own module ABI intact.
add_library(mpv_joc_eac3 SHARED joc_bed.cpp)
target_link_libraries(mpv_joc_eac3 PRIVATE eac3_decoder)
target_include_directories(mpv_joc_eac3 PRIVATE ../files)
target_compile_definitions(mpv_joc_eac3 PRIVATE JOC_BED_BUILD)
set_target_properties(mpv_joc_eac3 PROPERTIES
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
