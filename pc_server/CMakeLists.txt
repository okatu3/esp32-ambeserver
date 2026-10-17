# PC (Windows) build of the DV3000 compatible server: the ESP32 firmware's codec and protocol code
# (main/ambe_codec.c, main/dv3000_protocol.c, main/noise_reduce.c) and the same mbelib-neo, unchanged,
# behind a UDP socket.  Build with pc_server\build.bat (w64devkit's gcc, or MSVC).
cmake_minimum_required(VERSION 3.16)
project(ambe_pc_server C)

set(ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
include("${CMAKE_CURRENT_LIST_DIR}/mbelib_neo.cmake")

# ---- server ---------------------------------------------------------------------------------------
# ESP_PLATFORM selects the firmware's code paths (tuned encoder hooks, 0xF0-0xF3 tuning commands); the
# few ESP-IDF headers they include come from shim/.
add_executable(ambe_pc_server
    pc_main.c
    "${ROOT}/main/ambe_codec.c"
    "${ROOT}/main/dv3000_protocol.c"
    "${ROOT}/main/noise_reduce.c")
target_include_directories(ambe_pc_server PRIVATE "${CMAKE_CURRENT_LIST_DIR}/shim" "${ROOT}/main")
target_compile_definitions(ambe_pc_server PRIVATE ESP_PLATFORM=1 _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
target_link_libraries(ambe_pc_server PRIVATE mbelib_neo ws2_32)
if(MSVC)
    # Static C runtime: the .exe runs on a PC without the Visual C++ redistributable.
    set_property(TARGET ambe_pc_server PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
    target_link_options(ambe_pc_server PRIVATE -static)   # MinGW: no libgcc/libwinpthread DLLs next to the .exe
endif()
