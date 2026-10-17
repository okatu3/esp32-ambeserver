# Virtual ICOM radio for RS-MS3W (see DESIGN.md). Build with vradio\build.bat.
cmake_minimum_required(VERSION 3.16)
project(vradio C)

add_library(vradio_core STATIC dstar.c itap_radio.c)
target_include_directories(vradio_core PUBLIC "${CMAKE_CURRENT_LIST_DIR}")

# Stage 0: the radio on a TCP socket, driven by tools/vradio_test/itap_host.py.
add_executable(itap_sim sim_main.c)
target_link_libraries(itap_sim PRIVATE vradio_core ws2_32 winmm)

if(MSVC)
    target_compile_options(vradio_core PRIVATE /W4)
    set_property(TARGET itap_sim vradio_core PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
    target_compile_options(vradio_core PRIVATE -Wall -Wextra)
    target_compile_options(itap_sim PRIVATE -Wall -Wextra)
    target_link_options(itap_sim PRIVATE -static)
endif()

# Stage 2/3: the virtual radio on a COM port (com0com pair) for RS-MS3W. Receive only; decodes with the
# firmware's codec (main/ambe_codec.c + mbelib-neo, as in pc_server) and plays the calls.
set(ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
include("${ROOT}/pc_server/mbelib_neo.cmake")
add_executable(vradio vradio_main.c serial_win.c audio_win.c wav.c "${ROOT}/main/ambe_codec.c")
target_include_directories(vradio PRIVATE "${ROOT}/pc_server/shim" "${ROOT}/main")
target_compile_definitions(vradio PRIVATE _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
target_link_libraries(vradio PRIVATE vradio_core mbelib_neo winmm)
if(MSVC)
    set_property(TARGET vradio PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
    target_compile_options(vradio PRIVATE -Wall -Wextra)
    target_link_options(vradio PRIVATE -static)
endif()
