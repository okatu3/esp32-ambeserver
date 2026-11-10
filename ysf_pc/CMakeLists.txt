# ysf_pc: a software-only Yaesu System Fusion (C4FM, DN mode) station for YSF reflectors, see README.md.
# The codec is the firmware's (main/ambe_codec.c, dv3000_protocol.c, noise_reduce.c + mbelib-neo) in AMBE+2
# 3600x2450 mode; microphone and speaker code from dstar_pc/ and vradio/. Build with ysf_pc\build.bat.
cmake_minimum_required(VERSION 3.16)
project(ysf_pc C RC)

set(ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
include("${ROOT}/pc_server/mbelib_neo.cmake")

add_library(ysf_core STATIC
    ysf.c ysf_engine.c
    "${ROOT}/dstar_pc/vocoder.c" "${ROOT}/dstar_pc/mic_win.c"
    "${ROOT}/vradio/audio_win.c" "${ROOT}/vradio/wav.c" "${ROOT}/vradio/serial_win.c"
    "${ROOT}/main/ambe_codec.c" "${ROOT}/main/dv3000_protocol.c" "${ROOT}/main/noise_reduce.c")
target_include_directories(ysf_core PUBLIC "${CMAKE_CURRENT_LIST_DIR}" "${ROOT}/dstar_pc" "${ROOT}/vradio" "${ROOT}/main"
                                    PRIVATE "${ROOT}/pc_server/shim")
# ESP_PLATFORM: the firmware's tuned encoder path, ESP-IDF headers from pc_server/shim (as in pc_server).
target_compile_definitions(ysf_core PRIVATE ESP_PLATFORM=1 _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
target_link_libraries(ysf_core PUBLIC mbelib_neo ws2_32 winmm)

add_executable(ysf_cli ysf_cli.c)
target_link_libraries(ysf_cli PRIVATE ysf_core)

add_executable(ysf_test ysf_test.c)
target_include_directories(ysf_test PRIVATE "${ROOT}/pc_server/shim")
target_link_libraries(ysf_test PRIVATE ysf_core)

if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/ysf_gui.c")
    add_executable(ysf_pc WIN32 ysf_gui.c ysf_pc.rc)
    target_link_libraries(ysf_pc PRIVATE ysf_core comctl32 winhttp)
    add_custom_command(TARGET ysf_pc POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_directory
                       "${CMAKE_CURRENT_LIST_DIR}/hosts" "$<TARGET_FILE_DIR:ysf_pc>/hosts")
    if(NOT MSVC)
        target_link_options(ysf_pc PRIVATE -municode)
    endif()
endif()

foreach(t ysf_core ysf_cli ysf_test ysf_pc)
    if(TARGET ${t})
        if(MSVC)
            set_property(TARGET ${t} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        else()
            target_compile_options(${t} PRIVATE -Wall -Wextra -Wno-unused-parameter)
            if(NOT t STREQUAL "ysf_core")
                target_link_options(${t} PRIVATE -static)
            endif()
        endif()
    endif()
endforeach()
