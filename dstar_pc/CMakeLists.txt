# dstar_pc: a software-only D-STAR station for reflectors (DExtra / DCS), see README.md.
# The codec is the firmware's (main/ambe_codec.c + unmodified mbelib-neo, as in pc_server); D-STAR framing, audio output and WAV come from vradio/. Build with dstar_pc\build.bat.
cmake_minimum_required(VERSION 3.16)
project(dstar_pc C RC)

set(ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
include("${ROOT}/pc_server/mbelib_neo.cmake")

add_library(dstar_core STATIC
    engine.c refl.c vocoder.c mic_win.c itap_host.c
    "${ROOT}/vradio/dstar.c" "${ROOT}/vradio/audio_win.c" "${ROOT}/vradio/wav.c"
    "${ROOT}/vradio/itap_radio.c" "${ROOT}/vradio/serial_win.c"
    "${ROOT}/main/ambe_codec.c" "${ROOT}/main/audio_pre.c" "${ROOT}/main/noise_reduce.c")
target_include_directories(dstar_core PUBLIC "${CMAKE_CURRENT_LIST_DIR}" "${ROOT}/vradio"
                                      PRIVATE "${ROOT}/main")
target_compile_definitions(dstar_core PRIVATE _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
target_link_libraries(dstar_core PUBLIC mbelib_neo ws2_32 winmm)

# Listening tests only: va3bpf/dmr-vocoder's fixed-point C (D-STAR mode) as a second built-in codec, when its
# checkout is given (-DDMR_VOCODER_DIR=..., build.bat: the folder dmr-vocoder next to this repository). It is not
# vendored: its licence forbids commercial use and does not mix with mbelib-neo's GPL for distribution, so a
# binary built with it is for your own use only (README).
set(DMR_VOCODER_DIR "" CACHE PATH "checkout of https://github.com/va3bpf/dmr-vocoder (optional)")
if(DMR_VOCODER_DIR)
    if(NOT EXISTS "${DMR_VOCODER_DIR}/c/ambe/ambe.h")
        message(FATAL_ERROR "DMR_VOCODER_DIR: no c/ambe/ambe.h in ${DMR_VOCODER_DIR}")
    endif()
    set(_dv "${DMR_VOCODER_DIR}/c/ambe")
    target_sources(dstar_core PRIVATE "${_dv}/ambe_frame.c" "${_dv}/ambe_parms.c" "${_dv}/ambe_dec.c"
                                      "${_dv}/ambe_enc.c" "${_dv}/ambe_tables.c")
    set_source_files_properties("${_dv}/ambe_frame.c" "${_dv}/ambe_parms.c" "${_dv}/ambe_dec.c" "${_dv}/ambe_enc.c"
                                "${_dv}/ambe_tables.c" PROPERTIES COMPILE_OPTIONS "-w")
    target_include_directories(dstar_core PRIVATE "${_dv}")
    target_compile_definitions(dstar_core PUBLIC HAVE_DMR_VOCODER)
    message(STATUS "dstar_pc: dmr-vocoder built in from ${DMR_VOCODER_DIR} (for your own listening tests only)")
endif()

add_executable(dstar_cli cli_main.c dstar_cli.rc)   # version information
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
