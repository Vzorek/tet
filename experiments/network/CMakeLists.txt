cmake_minimum_required(VERSION 3.20)
project(tet_network_evaluation LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
get_filename_component(TET_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
include("${TET_DIR}/cmake/bricks.cmake")

set(SCHWI_WITH_NS3 ON CACHE BOOL "ns-3 is required for every network experiment" FORCE)
find_package(ns3 3.44 EXACT REQUIRED COMPONENTS core network mobility propagation wifi)
add_subdirectory("${bricks_SOURCE_DIR}/schwi" schwi)
add_subdirectory("${bricks_SOURCE_DIR}/mjaculus" mjaculus)
add_library(tet_runtime STATIC "${bricks_SOURCE_DIR}/chronicler/chronicler.cpp")
target_include_directories(tet_runtime PUBLIC
    "${TET_DIR}/include" "${bricks_SOURCE_DIR}/chronicler/include"
    "${bricks_SOURCE_DIR}/chronicler/host_flash" "${bricks_SOURCE_DIR}/events/include"
    "${bricks_SOURCE_DIR}/utility/include")
target_link_libraries(tet_runtime PUBLIC mjaculus::mjaculus)

# Allows cold builds to compile/link the simulator dependencies independently.
option(TET_EVAL_DEPS_ONLY "Build native libraries only" OFF)
if(TET_EVAL_DEPS_ONLY)
    return()
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(overlay "${CMAKE_BINARY_DIR}/overlay")
set(mesh_header "bricks/disnet/mesh.hpp")
set(airtime_header "bricks/tet/airtime.hpp")
add_custom_command(OUTPUT "${overlay}/overlay.stamp"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/src/traffic_overlay.py"
        "${TET_DIR}" "${bricks_SOURCE_DIR}" "${overlay}"
    COMMAND "${CMAKE_COMMAND}" -E touch "${overlay}/overlay.stamp"
    DEPENDS src/traffic_overlay.py
        "${bricks_SOURCE_DIR}/disnet/include/${mesh_header}"
        "${TET_DIR}/include/${airtime_header}"
        "${TET_DIR}/include/bricks/tet/replicator.hpp"
        "${bricks_SOURCE_DIR}/disnet/include/bricks/disnet/radio_link.hpp"
    VERBATIM)
add_custom_target(traffic_overlay DEPENDS "${overlay}/overlay.stamp")
add_executable(tet_network_eval src/main.cpp src/radio_observer.cpp)
add_dependencies(tet_network_eval traffic_overlay)
target_include_directories(tet_network_eval BEFORE PRIVATE "${overlay}"
    "${TET_DIR}/test" "${bricks_SOURCE_DIR}/disnet/include" "${bricks_SOURCE_DIR}/disnet/test")
target_compile_definitions(tet_network_eval PRIVATE TET_SCHWI_NS3)
target_link_libraries(tet_network_eval PRIVATE tet_runtime schwi_ns3 ns3::core ns3::wifi ns3::network)
