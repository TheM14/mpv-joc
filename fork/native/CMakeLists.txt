cmake_minimum_required(VERSION 3.21)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(mpv_joc_native LANGUAGES C CXX)
    add_subdirectory("${DEKOPHONY_SOURCE}" dekophony EXCLUDE_FROM_ALL)
    if(ANDROID)
        if(NOT EXISTS "${AC4IMS_SOURCE}/include/ac4ims/decoder.h")
            message(FATAL_ERROR "Android builds require the locked AC-4-IMS-Deko source")
        endif()
        add_subdirectory("${AC4IMS_SOURCE}" ac4ims EXCLUDE_FROM_ALL)
        set_target_properties(ac4ims PROPERTIES POSITION_INDEPENDENT_CODE ON
            CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
    endif()
endif()

# Reuse the host's renderer and decoder targets. Only the upstream ABI tests
# need the separate A-JOC shared library.
if(JOC_BUILD_AJOC_TESTS)
    set(DEKOPHONY_BUILD_TESTS ON)
    add_subdirectory("${AC4AJOC_SOURCE}/module/ac4_ajoc_decoder" ac4ajoc)
else()
    add_subdirectory("${AC4AJOC_SOURCE}/module/ac4_ajoc_decoder" ac4ajoc EXCLUDE_FROM_ALL)
endif()

function(joc_link_ac4 target)
    target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/joc_ac4.cpp")
    target_link_libraries(${target} PRIVATE ac4_ajoc_decoder dolby_equal_power_speaker_renderer
        rosella_binaural_renderer)
    if(TARGET ac4ims)
        target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/joc_ims.cpp")
        target_link_libraries(${target} PRIVATE ac4ims)
        target_compile_definitions(${target} PRIVATE JOC_HAS_IMS=1)
    endif()
endfunction()

# mpv consumes a small C interface. Leave Dekophony's own module ABI intact.
add_library(mpv_joc_eac3 SHARED joc_bed.cpp joc_layout.cpp)
target_link_libraries(mpv_joc_eac3 PRIVATE eac3_decoder dekophony_equal_power)
joc_link_ac4(mpv_joc_eac3)
target_include_directories(mpv_joc_eac3 PRIVATE ../files)
target_compile_definitions(mpv_joc_eac3 PRIVATE JOC_BED_BUILD)
if(MSVC)
    target_compile_options(mpv_joc_eac3 PRIVATE /utf-8)
endif()
set_target_properties(mpv_joc_eac3 PROPERTIES
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
