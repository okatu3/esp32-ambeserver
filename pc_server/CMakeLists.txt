# PC (Windows) build of the DV3000 compatible server: the ESP32 firmware's codec and protocol code
# (main/ambe_codec.c, main/dv3000_protocol.c, main/noise_reduce.c) and the same mbelib-neo, unchanged,
# behind a UDP socket.  Build with pc_server\build.bat (w64devkit's gcc, or MSVC).
cmake_minimum_required(VERSION 3.16)
project(ambe_pc_server C)

set(ROOT "${CMAKE_CURRENT_LIST_DIR}/..")
set(MBELIB_ROOT "${ROOT}/components/mbelib_neo/vendor/mbelib-neo")

# ---- mbelib-neo: same source selection and options as components/mbelib_neo/CMakeLists.txt ----------
file(GLOB_RECURSE MBELIB_ALL_C "${MBELIB_ROOT}/src/*.c")
set(MBELIB_SOURCES "")
foreach(f ${MBELIB_ALL_C})
    if(f MATCHES "/(tests?|bench|benchmarks?|examples?|fuzz)/"
       OR f MATCHES "_(double|test|bench|sse2?|avx2?|neon)\\.c$")
        continue()
    endif()
    list(APPEND MBELIB_SOURCES "${f}")
endforeach()

set(MBELIB_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(READ "${MBELIB_ROOT}/CMakeLists.txt" _top)
set(PROJECT_VERSION "2.2.0")
if(_top MATCHES "project\\(mbelib-neo[^)]*VERSION[ \t\r\n]+([0-9]+\\.[0-9]+\\.[0-9]+)")
    set(PROJECT_VERSION "${CMAKE_MATCH_1}")
endif()
set(MBELIB_VERSION "${PROJECT_VERSION}")
configure_file("${MBELIB_ROOT}/include/mbelib-neo/version.h.in" "${MBELIB_GEN_DIR}/mbelib-neo/version.h")

add_library(mbelib_neo STATIC ${MBELIB_SOURCES})
target_include_directories(mbelib_neo
    PUBLIC  "${MBELIB_ROOT}/include" "${MBELIB_GEN_DIR}"
    PRIVATE "${MBELIB_ROOT}" "${MBELIB_ROOT}/src" "${MBELIB_ROOT}/src/internal" "${MBELIB_ROOT}/src/external/pffft")
# Scalar PFFFT and plain statics, exactly like the firmware (the codec is used from one thread).
target_compile_definitions(mbelib_neo PRIVATE PFFFT_SIMD_DISABLE=1 MBE_BUILDING=1 "MBE_THREAD_LOCAL="
                                              _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES)
# Static library: no __declspec(dllexport/dllimport) on Windows (for the library and for its users).
target_compile_definitions(mbelib_neo PUBLIC MBE_STATIC=1)
if(MSVC)
    target_compile_options(mbelib_neo PRIVATE /W0)
else()
    target_compile_options(mbelib_neo PRIVATE -w)
endif()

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
    set_property(TARGET ambe_pc_server mbelib_neo PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
    target_link_options(ambe_pc_server PRIVATE -static)   # MinGW: no libgcc/libwinpthread DLLs next to the .exe
endif()
