# dstar_pc: a software-only D-STAR station for reflectors (DExtra / DCS), see README.md.
# The codec is the firmware's (main/ambe_codec.c + unmodified mbelib-neo, as in pc_server); D-STAR framing, audio output and WAV come from vradio/. Build with dstar_pc\build.bat.
cmake_minimum_required(VERSION 3.16)
project(dstar_pc C RC)

set(ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
include("${ROOT}/pc_server/mbelib_neo.cmake")

add_library(dstar_core STATIC
    engine.c refl.c vocoder.c post_filter.c hf_restore.c mic_win.c itap_host.c
    "${ROOT}/vradio/dstar.c" "${ROOT}/vradio/audio_win.c" "${ROOT}/vradio/wav.c"
    "${ROOT}/vradio/itap_radio.c" "${ROOT}/vradio/serial_win.c"
    "${ROOT}/main/ambe_codec.c" "${ROOT}/main/audio_pre.c" "${ROOT}/main/noise_reduce.c")
target_include_directories(dstar_core PUBLIC "${CMAKE_CURRENT_LIST_DIR}" "${ROOT}/vradio"
                                      PRIVATE "${ROOT}/main")
target_compile_definitions(dstar_core PRIVATE _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
target_link_libraries(dstar_core PUBLIC mbelib_neo ws2_32 winmm)

# The mbe-rs decoder and encoder (Rust, mbe_rs/): built with Cargo and linked in when cargo is found, so that they can be
# chosen in the settings (decoder= in dstar_pc.ini, dstar_cli --decoder). Without Rust, dstar_pc is built as before
# with mbelib-neo only. -DDSTAR_PC_MBE_RS=OFF leaves it out on purpose.
option(DSTAR_PC_MBE_RS "Link the mbe-rs D-STAR decoder (needs Rust: cargo and the target below)" ON)
if(DSTAR_PC_MBE_RS)
    find_program(CARGO cargo HINTS "$ENV{USERPROFILE}/.cargo/bin" "$ENV{HOME}/.cargo/bin")
endif()
if(DSTAR_PC_MBE_RS AND CARGO)
    if(MSVC)
        set(MBERS_TRIPLE x86_64-pc-windows-msvc)
        set(MBERS_FILE dstar_mbe_rs.lib)
    else()
        set(MBERS_TRIPLE x86_64-pc-windows-gnu)       # w64devkit (rustup target add x86_64-pc-windows-gnu)
        set(MBERS_FILE libdstar_mbe_rs.a)
    endif()
    set(MBERS_SRC "${CMAKE_CURRENT_LIST_DIR}/mbe_rs")
    set(MBERS_OUT "${CMAKE_CURRENT_BINARY_DIR}/mbe_rs")
    set(MBERS_LIB "${MBERS_OUT}/${MBERS_TRIPLE}/release/${MBERS_FILE}")
    add_custom_command(OUTPUT "${MBERS_LIB}"
        COMMAND "${CARGO}" build --release --locked --target ${MBERS_TRIPLE}
                --manifest-path "${MBERS_SRC}/Cargo.toml" --target-dir "${MBERS_OUT}"
        DEPENDS "${MBERS_SRC}/Cargo.toml" "${MBERS_SRC}/Cargo.lock" "${MBERS_SRC}/src/lib.rs"
        COMMENT "Building mbe-rs (decoder, encoder) with Cargo (${MBERS_TRIPLE})" USES_TERMINAL VERBATIM)
    add_custom_target(mbe_rs_build DEPENDS "${MBERS_LIB}")
    add_library(mbe_rs STATIC IMPORTED)
    set_target_properties(mbe_rs PROPERTIES IMPORTED_LOCATION "${MBERS_LIB}"
        INTERFACE_LINK_LIBRARIES "kernel32;ntdll;userenv;ws2_32;dbghelp;advapi32;bcrypt;synchronization")   # Rust std's needs (synchronization: WaitOnAddress, newer Rust)
    add_dependencies(dstar_core mbe_rs_build)
    target_include_directories(dstar_core PUBLIC "${MBERS_SRC}")
    target_compile_definitions(dstar_core PUBLIC DSTAR_PC_HAVE_MBE_RS)
    target_link_libraries(dstar_core PUBLIC mbe_rs)
    message(STATUS "dstar_pc: with mbe-rs, decoder and encoder (${CARGO}, ${MBERS_TRIPLE})")
else()
    message(STATUS "dstar_pc: without mbe-rs (no cargo found, or DSTAR_PC_MBE_RS=OFF) - mbelib-neo only")
endif()

# Listening tests only: va3bpf/dmr-vocoder's fixed-point C (D-STAR mode) as a third built-in encoder and decoder,
# when its checkout is given (-DDMR_VOCODER_DIR=..., build.bat: the folder dmr-vocoder next to this repository).
# Not vendored: its licence forbids commercial use and does not mix with mbelib-neo's GPL for distribution, so a
# binary built with it is for your own use only (README).
set(DMR_VOCODER_DIR "" CACHE PATH "checkout of https://github.com/va3bpf/dmr-vocoder (optional)")
if(DMR_VOCODER_DIR)
    if(NOT EXISTS "${DMR_VOCODER_DIR}/c/ambe/ambe.h")
        message(FATAL_ERROR "DMR_VOCODER_DIR: no c/ambe/ambe.h in ${DMR_VOCODER_DIR}")
    endif()
    set(_dv "${DMR_VOCODER_DIR}/c/ambe")
    set(_dv_src "${_dv}/ambe_frame.c" "${_dv}/ambe_parms.c" "${_dv}/ambe_dec.c" "${_dv}/ambe_enc.c" "${_dv}/ambe_tables.c")
    target_sources(dstar_core PRIVATE ${_dv_src})
    set_source_files_properties(${_dv_src} PROPERTIES COMPILE_OPTIONS "-w")
    target_include_directories(dstar_core PRIVATE "${_dv}")
    target_compile_definitions(dstar_core PUBLIC DSTAR_PC_HAVE_DMRVOC)
    message(STATUS "dstar_pc: with dmr-vocoder from ${DMR_VOCODER_DIR} (for your own listening tests only)")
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

set_source_files_properties(dstar_cli.rc dstar_pc.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/post_filter.bin")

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
