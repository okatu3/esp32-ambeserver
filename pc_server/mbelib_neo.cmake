# mbelib-neo for the PC programs (pc_server, dstar_pc, ysf_pc, vradio): the unmodified release in
# components/mbelib_neo/vendor/mbelib-neo, built by its own CMake project as jcmerg/tcd-mbelib-neo-plugin's
# build-mbelib-neo.sh builds it (static, portable binaries, SIMD routines chosen at run time).
# Defines the target `mbelib_neo`. Include it once per CMake project.
set(MBELIB_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(MBELIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(MBELIB_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(MBELIB_ENABLE_NATIVE OFF CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../components/mbelib_neo/vendor/mbelib-neo"
                 "${CMAKE_CURRENT_BINARY_DIR}/mbelib-neo" EXCLUDE_FROM_ALL)
add_library(mbelib_neo INTERFACE)
target_link_libraries(mbelib_neo INTERFACE mbe-static)
