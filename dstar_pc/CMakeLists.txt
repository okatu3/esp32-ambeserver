# dstar_pc: a software-only D-STAR station for reflectors (DExtra / DCS), see README.md.
# The codec is the firmware's (main/ambe_codec.c, dv3000_protocol.c, noise_reduce.c + mbelib-neo, as in
# pc_server); D-STAR framing, audio output and WAV come from vradio/. Build with dstar_pc\build.bat.
cmake_minimum_required(VERSION 3.16)
project(dstar_pc C RC)

set(ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
include("${ROOT}/pc_server/mbelib_neo.cmake")

# libopus 1.4 (xiph.org, BSD) for Telegram voice messages (Ogg Opus), vendor/opus, static, decoder only used
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_STACK_PROTECTOR OFF CACHE BOOL "" FORCE)
set(OPUS_FORTIFY_SOURCE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory(vendor/opus EXCLUDE_FROM_ALL)

add_library(dstar_core STATIC
    engine.c refl.c vocoder.c mic_win.c itap_host.c telegram.c tg_remote.c json.c audio_file.c
    "${ROOT}/vradio/dstar.c" "${ROOT}/vradio/audio_win.c" "${ROOT}/vradio/wav.c"
    "${ROOT}/vradio/itap_radio.c" "${ROOT}/vradio/serial_win.c"
    "${ROOT}/main/ambe_codec.c" "${ROOT}/main/dv3000_protocol.c" "${ROOT}/main/noise_reduce.c")
target_include_directories(dstar_core PUBLIC "${CMAKE_CURRENT_LIST_DIR}" "${ROOT}/vradio"
                                      PRIVATE "${ROOT}/pc_server/shim" "${ROOT}/main")
# ESP_PLATFORM: the firmware's tuned encoder path, ESP-IDF headers from pc_server/shim (as in pc_server).
target_compile_definitions(dstar_core PRIVATE ESP_PLATFORM=1 _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
target_link_libraries(dstar_core PUBLIC mbelib_neo opus ws2_32 winmm winhttp)

add_executable(dstar_cli cli_main.c)
target_link_libraries(dstar_cli PRIVATE dstar_core)

if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/gui_main.c")
    add_executable(dstar_pc WIN32 gui_main.c dstar_pc.rc)   # icon + manifest (common controls v6)
    target_link_libraries(dstar_pc PRIVATE dstar_core comctl32 setupapi winhttp)
    # the reflector list (Pi-Star host files) next to the program, hosts\
    add_custom_command(TARGET dstar_pc POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_directory
                       "${CMAKE_CURRENT_LIST_DIR}/hosts" "$<TARGET_FILE_DIR:dstar_pc>/hosts")
    if(NOT MSVC)
        target_link_options(dstar_pc PRIVATE -municode)   # wWinMain (Unicode window)
    endif()
endif()

foreach(t dstar_core dstar_cli dstar_pc)
    if(TARGET ${t})
        if(MSVC)
            set_property(TARGET ${t} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        else()
            target_compile_options(${t} PRIVATE -Wall -Wextra -Wno-unused-parameter)
            if(NOT t STREQUAL "dstar_core")
                target_link_options(${t} PRIVATE -static)
            endif()
        endif()
    endif()
endforeach()
