cmake_minimum_required(VERSION 3.20)
project(tet_lvar_tests LANGUAGES CXX)

enable_testing()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(finite_set_tests finite_set_tests.cpp)
target_include_directories(finite_set_tests PRIVATE ../include)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(finite_set_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME finite_set_tests COMMAND finite_set_tests)

add_executable(scalar_lvar_tests scalar_lvar_tests.cpp)
target_include_directories(scalar_lvar_tests PRIVATE ../include)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(scalar_lvar_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME scalar_lvar_tests COMMAND scalar_lvar_tests)

add_executable(network_levels_lvar_tests network_levels_lvar_tests.cpp)
target_include_directories(network_levels_lvar_tests PRIVATE ../include)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(network_levels_lvar_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME network_levels_lvar_tests COMMAND network_levels_lvar_tests)

if (NOT TARGET schwi)
    add_subdirectory(../../schwi schwi_build)
endif()
add_executable(lvar_schwi_tests lvar_schwi_tests.cpp)
target_include_directories(lvar_schwi_tests PRIVATE
    ../include ../../disnet/include ../../disnet/test ../../utility/include)
target_link_libraries(lvar_schwi_tests PRIVATE schwi)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(lvar_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME lvar_schwi_tests COMMAND lvar_schwi_tests)
set_tests_properties(lvar_schwi_tests PROPERTIES TIMEOUT 30)

add_executable(mechanics_schwi_tests mechanics_schwi_tests.cpp)
target_include_directories(mechanics_schwi_tests PRIVATE
    ../include ../../disnet/include ../../disnet/test ../../utility/include)
target_link_libraries(mechanics_schwi_tests PRIVATE schwi)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(mechanics_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME mechanics_schwi_tests COMMAND mechanics_schwi_tests)
set_tests_properties(mechanics_schwi_tests PROPERTIES TIMEOUT 30)

option(TET_BUILD_RUNTIME_TESTS "Build real mJaculus/Chronicler/Schwi integration" ON)
if (TET_BUILD_RUNTIME_TESTS)
    enable_language(C)
    add_subdirectory(../../mjaculus mjaculus_build)
    find_program(NODE_EXECUTABLE node REQUIRED)
    set(TET_NODE_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/../ts/node_modules" CACHE PATH "Installed esbuild and TypeScript modules")
    include(../cmake/runtime_source.cmake)
    set(GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
    tet_generate_runtime_source(${GENERATED_DIR})

    # One game package per example game: <game>/package.hpp in namespace <game>_package.
    set(GAME_PACKAGES)
    foreach(game beacon button-door expedition flood-watch pump-house radio-line river-crossing)
        string(REPLACE "-" "_" game_namespace "${game}_package")
        file(GLOB_RECURSE game_sources CONFIGURE_DEPENDS ../design/lvars/${game}/*.ts)
        add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/${game}/package.hpp
            COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/build.mjs
                ${CMAKE_CURRENT_SOURCE_DIR}/../design/lvars/${game}/manifest.json
                ${CMAKE_CURRENT_BINARY_DIR}/${game} ${TET_NODE_MODULES} ${game_namespace}
            DEPENDS ${game_sources} ../ts/build.mjs ../ts/runtime.js ../ts/mquickjs.mjs
                ../design/lvars/interface.d.ts ../design/lvars/${game}/manifest.json
            VERBATIM)
        list(APPEND GAME_PACKAGES ${CMAKE_CURRENT_BINARY_DIR}/${game}/package.hpp)
    endforeach()
    add_custom_target(game_packages DEPENDS ${GAME_PACKAGES})

    add_executable(package_tests package_tests.cpp)
    add_dependencies(package_tests game_packages)
    target_include_directories(package_tests PRIVATE ../include ${CMAKE_CURRENT_BINARY_DIR})
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(package_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME package_tests COMMAND package_tests)
    add_test(NAME package_checks COMMAND ${NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/package_checks.mjs
        ${CMAKE_CURRENT_BINARY_DIR}/beacon
        ${CMAKE_CURRENT_BINARY_DIR}/button-door ${CMAKE_CURRENT_BINARY_DIR}/expedition
        ${CMAKE_CURRENT_BINARY_DIR}/radio-line ${CMAKE_CURRENT_BINARY_DIR}/river-crossing
        ${CMAKE_CURRENT_BINARY_DIR}/flood-watch ${CMAKE_CURRENT_BINARY_DIR}/pump-house)

    # Tet itself is header-only; only Chronicler needs compiling for the host.
    add_library(tet_runtime STATIC ../../chronicler/chronicler.cpp)
    add_dependencies(tet_runtime tet_runtime_source)
    target_include_directories(tet_runtime PUBLIC ../include ${GENERATED_DIR} ../../chronicler/include host_flash)
    target_link_libraries(tet_runtime PUBLIC mjaculus::mjaculus)
    add_executable(runtime_schwi_tests runtime_schwi_tests.cpp)
    add_dependencies(runtime_schwi_tests game_packages)
    target_include_directories(runtime_schwi_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(runtime_schwi_tests PRIVATE tet_runtime schwi)
    add_test(NAME runtime_schwi_tests COMMAND runtime_schwi_tests)
    set_tests_properties(runtime_schwi_tests PROPERTIES TIMEOUT 60)

    add_executable(library_tests library_tests.cpp)
    add_dependencies(library_tests game_packages)
    target_include_directories(library_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
    target_link_libraries(library_tests PRIVATE tet_runtime)
    add_test(NAME library_tests COMMAND library_tests)
    set_tests_properties(library_tests PROPERTIES TIMEOUT 60)

    add_executable(node_schwi_tests node_schwi_tests.cpp)
    add_dependencies(node_schwi_tests game_packages)
    target_include_directories(node_schwi_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(node_schwi_tests PRIVATE tet_runtime schwi)
    add_test(NAME node_schwi_tests COMMAND node_schwi_tests)
    set_tests_properties(node_schwi_tests PROPERTIES TIMEOUT 120)

    add_executable(gossip_schwi_tests gossip_schwi_tests.cpp)
    add_dependencies(gossip_schwi_tests game_packages)
    target_include_directories(gossip_schwi_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(gossip_schwi_tests PRIVATE tet_runtime schwi)
    target_compile_options(gossip_schwi_tests PRIVATE -O2)
    add_test(NAME gossip_schwi_tests COMMAND gossip_schwi_tests)
    set_tests_properties(gossip_schwi_tests PROPERTIES TIMEOUT 120)

    add_executable(time_schwi_tests time_schwi_tests.cpp)
    add_dependencies(time_schwi_tests game_packages)
    target_include_directories(time_schwi_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(time_schwi_tests PRIVATE tet_runtime schwi)
    target_compile_options(time_schwi_tests PRIVATE -O2)
    add_test(NAME time_schwi_tests COMMAND time_schwi_tests)
    set_tests_properties(time_schwi_tests PROPERTIES TIMEOUT 120)

    add_executable(field_schwi_tests field_schwi_tests.cpp)
    add_dependencies(field_schwi_tests game_packages)
    target_include_directories(field_schwi_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(field_schwi_tests PRIVATE tet_runtime schwi)
    target_compile_options(field_schwi_tests PRIVATE -O2) # Long games; minutes without optimization.
    add_test(NAME field_schwi_tests COMMAND field_schwi_tests)
    set_tests_properties(field_schwi_tests PROPERTIES TIMEOUT 300)

    add_executable(run_control_schwi_tests run_control_schwi_tests.cpp)
    add_dependencies(run_control_schwi_tests game_packages)
    target_include_directories(run_control_schwi_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(run_control_schwi_tests PRIVATE tet_runtime schwi)
    add_test(NAME run_control_schwi_tests COMMAND run_control_schwi_tests)
    set_tests_properties(run_control_schwi_tests PROPERTIES TIMEOUT 60)

    add_executable(river_crossing_schwi_tests river_crossing_schwi_tests.cpp)
    add_dependencies(river_crossing_schwi_tests game_packages)
    target_include_directories(river_crossing_schwi_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(river_crossing_schwi_tests PRIVATE tet_runtime schwi)
    add_test(NAME river_crossing_schwi_tests COMMAND river_crossing_schwi_tests)
    set_tests_properties(river_crossing_schwi_tests PROPERTIES TIMEOUT 60)
endif()
