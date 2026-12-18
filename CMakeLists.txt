cmake_minimum_required(VERSION 3.21)
project(joc_mpv LANGUAGES C CXX)
if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Use MSVC x64 for the Windows plugin and Dekophony SDK")
endif()

file(WRITE "${CMAKE_BINARY_DIR}/compiler.txt"
    "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}, CMake ${CMAKE_VERSION}, ${CMAKE_GENERATOR}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    deps.lock.json tools/deps.py fork/tools/apply_edits.py
    fork/files/audio/decode/ad_joc.c fork/files/audio/decode/ad_joc.h
    fork/files/audio/decode/joc_eac3.c fork/files/audio/decode/joc_eac3.h
    fork/files/audio/decode/joc_bed.h)
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
set(DEKOPHONY_SOURCE "" CACHE PATH "Development checkout of Dekophony")
set(MPV_REF "" CACHE STRING "Development override for the locked mpv revision")
set(sources "${CMAKE_BINARY_DIR}/sources")
set(args "${sources}")
if(DEKOPHONY_SOURCE)
    list(APPEND args --dekophony-source "${DEKOPHONY_SOURCE}")
endif()
if(MPV_REF)
    list(APPEND args --mpv-ref "${MPV_REF}")
endif()
execute_process(COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_SOURCE_DIR}/tools/deps.py" ${args}
                COMMAND_ERROR_IS_FATAL ANY)
file(READ "${sources}/paths.json" paths)
string(JSON mpv GET "${paths}" mpv)
string(JSON deko GET "${paths}" dekophony)
file(READ "${CMAKE_SOURCE_DIR}/deps.lock.json" lock)
string(JSON modules GET "${lock}" dekophony modules)
string(JSON count LENGTH "${modules}")
math(EXPR last "${count} - 1")
set(DEKOPHONY_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(DEKOPHONY_BUILD_DEVTOOLS OFF CACHE BOOL "" FORCE)
add_subdirectory("${deko}" "${CMAKE_CURRENT_BINARY_DIR}/dekophony" EXCLUDE_FROM_ALL)
add_subdirectory(fork/native)
set_target_properties(mpv_joc_eac3 PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/sdk/$<CONFIG>/lib")
foreach(i RANGE ${last})
    string(JSON mod GET "${modules}" ${i})
    set_target_properties(dekophony_${mod} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/sdk/$<CONFIG>/lib")
endforeach()
add_custom_target(dekophony_sdk ALL
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${deko}/include" "${CMAKE_BINARY_DIR}/sdk/$<CONFIG>/include"
    DEPENDS dekophony_core mpv_joc_eac3 VERBATIM)

add_library(joc_mpv SHARED
    src/cplugin_main.cpp
    src/joc_decode.cpp
    src/eac3_input.cpp
    src/container_scan.cpp
    fork/native/joc_bed.cpp
    fork/files/audio/decode/joc_eac3.c
    src/log.cpp
    src/plugin/audio_source.cpp
    src/plugin/config.cpp
    src/plugin/http_server.cpp
    src/plugin/wav.cpp
)
add_dependencies(joc_mpv dekophony_sdk)
target_compile_features(joc_mpv PRIVATE cxx_std_20)
target_include_directories(joc_mpv PRIVATE src fork/files "${mpv}/include" "${deko}/include")
target_compile_definitions(joc_mpv PRIVATE
    JOC_BED_STATIC
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
    UNICODE
    _UNICODE
)
target_compile_options(joc_mpv PRIVATE /W4 /utf-8 $<$<COMPILE_LANGUAGE:CXX>:/permissive-;/EHsc> /fp:precise)
target_link_libraries(joc_mpv PRIVATE ws2_32 eac3_decoder)
set_target_properties(joc_mpv PROPERTIES PREFIX "" OUTPUT_NAME "joc_mpv")
set_property(TARGET joc_mpv PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
