# mbelib-neo as a static library for the PC programs (pc_server, vradio): same source selection and options
# as components/mbelib_neo/CMakeLists.txt, so the PC builds decode and encode exactly like the firmware.
# Defines the target `mbelib_neo`. Include it once per CMake project.
set(MBELIB_ROOT "${CMAKE_CURRENT_LIST_DIR}/../components/mbelib_neo/vendor/mbelib-neo")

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
    set_property(TARGET mbelib_neo PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
    target_compile_options(mbelib_neo PRIVATE -w)
endif()
