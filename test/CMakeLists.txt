cmake_minimum_required(VERSION 3.20)
project(tet_lvar_tests LANGUAGES CXX)

enable_testing()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Storage tests use real Chronicler and the host NOR shim, without a JS VM.
add_library(tet_chronicler_host STATIC ../../chronicler/chronicler.cpp)
target_include_directories(tet_chronicler_host PUBLIC ../include ../../chronicler/include host_flash)
foreach(storage_test chronicler_preserving_tests bayou_journal_tests bayou_native_journal_tests bayou_setup_journal_tests bayou_root_archive_tests bayou_compact_journal_tests bayou_large_storage_tests)
    add_executable(${storage_test} ${storage_test}.cpp)
    target_link_libraries(${storage_test} PRIVATE tet_chronicler_host)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${storage_test} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME ${storage_test} COMMAND ${storage_test})
endforeach()

foreach(native_test bayou_replica_tests bayou_game_tests bayou_transport_tests bayou_random_tests bayou_setup_tests bayou_operand_tests bayou_owner_link_tests bayou_evidence_tests bayou_compaction_tests bayou_large_review_tests)
    add_executable(${native_test} ${native_test}.cpp)
    target_include_directories(${native_test} PRIVATE ../include)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${native_test} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME ${native_test} COMMAND ${native_test})
endforeach()

# The deployed Bayou game is generated C++ data, not a TypeScript runtime.
find_program(TET_NPM_EXECUTABLE npm REQUIRED)
find_program(NODE_EXECUTABLE node REQUIRED)
file(GLOB_RECURSE bayou_build_sources CONFIGURE_DEPENDS
    ../ts/analysis/*.ts ../ts/verification/*.ts ../ts/native/*.ts)
set(BAYOU_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/bayou_game)
add_custom_command(OUTPUT ${BAYOU_GENERATED_DIR}/game.hpp ${BAYOU_GENERATED_DIR}/game.js
    COMMAND ${TET_NPM_EXECUTABLE} run compile --prefix ${CMAKE_CURRENT_SOURCE_DIR}/../ts
    COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
        --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/tsconfig.json
        --out-dir ${BAYOU_GENERATED_DIR}
    DEPENDS ${bayou_build_sources} ../ts/tsconfig.json ../ts/native/tsconfig.json
    VERBATIM)
add_custom_target(bayou_game_package DEPENDS ${BAYOU_GENERATED_DIR}/game.hpp ${BAYOU_GENERATED_DIR}/game.js)

# Keep the combat game in its own generated package and epoch. Its real public
# TypeScript definition is rebuilt whenever the authoring/compiler API changes.
set(BAYOU_COMBAT_DIR ${CMAKE_CURRENT_BINARY_DIR}/bayou_combat)
add_custom_command(OUTPUT ${BAYOU_COMBAT_DIR}/game.hpp ${BAYOU_COMBAT_DIR}/game.js
    COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
        --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/partitioned-combat/tsconfig.json
        --out-dir ${BAYOU_COMBAT_DIR}
    DEPENDS bayou_game_package ${bayou_build_sources}
        ../ts/native/partitioned-combat/tsconfig.json
    VERBATIM)
add_custom_target(bayou_combat_package DEPENDS ${BAYOU_COMBAT_DIR}/game.hpp ${BAYOU_COMBAT_DIR}/game.js)

set(BAYOU_SCAVENGER_DIR ${CMAKE_CURRENT_BINARY_DIR}/bayou_scavenger)
add_custom_command(OUTPUT ${BAYOU_SCAVENGER_DIR}/game.hpp ${BAYOU_SCAVENGER_DIR}/game.js
    COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
        --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/scavenger/tsconfig.json
        --out-dir ${BAYOU_SCAVENGER_DIR}
    DEPENDS bayou_game_package ${bayou_build_sources} ../ts/native/scavenger/tsconfig.json
    VERBATIM)
add_custom_target(bayou_scavenger_package DEPENDS ${BAYOU_SCAVENGER_DIR}/game.hpp ${BAYOU_SCAVENGER_DIR}/game.js)
# Larger authored games are compiled through the same deployment pipeline.
foreach(stress_game survival territory quest)
    set(stress_dir ${CMAKE_CURRENT_BINARY_DIR}/native-stress-${stress_game})
    add_custom_command(OUTPUT ${stress_dir}/game.hpp ${stress_dir}/game.js
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/stress-games/${stress_game}/tsconfig.json
            --out-dir ${stress_dir}
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/stress-games/${stress_game}/tsconfig.json
        VERBATIM)
    add_custom_target(bayou_stress_${stress_game}_package DEPENDS ${stress_dir}/game.hpp ${stress_dir}/game.js)
    add_executable(bayou_benchmark_${stress_game} bayou_benchmark.cpp)
    add_dependencies(bayou_benchmark_${stress_game} bayou_stress_${stress_game}_package)
    target_include_directories(bayou_benchmark_${stress_game} PRIVATE ${stress_dir})
    target_link_libraries(bayou_benchmark_${stress_game} PRIVATE tet_chronicler_host)
    string(TOUPPER ${stress_game} stress_define)
    target_compile_definitions(bayou_benchmark_${stress_game} PRIVATE BAYOU_BENCH_${stress_define})
    add_test(NAME bayou_benchmark_${stress_game}_smoke COMMAND bayou_benchmark_${stress_game} --smoke)
endforeach()
add_executable(bayou_benchmark_storage bayou_benchmark.cpp)
target_compile_definitions(bayou_benchmark_storage PRIVATE BAYOU_STORAGE_BENCHMARK)
target_link_libraries(bayou_benchmark_storage PRIVATE tet_chronicler_host)
add_test(NAME bayou_benchmark_storage_smoke COMMAND bayou_benchmark_storage --smoke)

add_executable(bayou_capture_game_tests bayou_capture_game_tests.cpp)
add_dependencies(bayou_capture_game_tests bayou_scavenger_package)
target_include_directories(bayou_capture_game_tests PRIVATE ${BAYOU_SCAVENGER_DIR})
target_link_libraries(bayou_capture_game_tests PRIVATE tet_chronicler_host)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(bayou_capture_game_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME bayou_capture_game_tests COMMAND bayou_capture_game_tests)

set(BAYOU_SCOPED_DIR ${CMAKE_CURRENT_BINARY_DIR}/bayou_scoped)
add_custom_command(OUTPUT ${BAYOU_SCOPED_DIR}/game.hpp ${BAYOU_SCOPED_DIR}/game.js
    COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
        --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/scoped-setup/tsconfig.json
        --out-dir ${BAYOU_SCOPED_DIR}
    DEPENDS bayou_game_package ${bayou_build_sources} ../ts/native/scoped-setup/tsconfig.json
    VERBATIM)
add_custom_target(bayou_scoped_package DEPENDS ${BAYOU_SCOPED_DIR}/game.hpp ${BAYOU_SCOPED_DIR}/game.js)
add_executable(bayou_scoped_setup_tests bayou_scoped_setup_tests.cpp)
add_dependencies(bayou_scoped_setup_tests bayou_scoped_package)
target_include_directories(bayou_scoped_setup_tests PRIVATE ${BAYOU_SCOPED_DIR} ../include)
target_link_libraries(bayou_scoped_setup_tests PRIVATE tet_chronicler_host)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(bayou_scoped_setup_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME bayou_scoped_setup_tests COMMAND bayou_scoped_setup_tests)

add_executable(bayou_publication_tests bayou_publication_tests.cpp)
add_dependencies(bayou_publication_tests bayou_scoped_package)
target_include_directories(bayou_publication_tests PRIVATE ${BAYOU_SCOPED_DIR} ../include)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(bayou_publication_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME bayou_publication_tests COMMAND bayou_publication_tests)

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
add_executable(bayou_stress_schwi_tests bayou_stress_schwi_tests.cpp)
add_dependencies(bayou_stress_schwi_tests bayou_stress_survival_package)
target_include_directories(bayou_stress_schwi_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/native-stress-survival
    ../../disnet/include ../../disnet/test ../../utility/include)
target_link_libraries(bayou_stress_schwi_tests PRIVATE tet_chronicler_host schwi)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(bayou_stress_schwi_tests PRIVATE -Wall -Wextra -Wpedantic -O2)
endif()
add_test(NAME bayou_stress_schwi_tests COMMAND bayou_stress_schwi_tests)
set_tests_properties(bayou_stress_schwi_tests PROPERTIES TIMEOUT 120)
add_executable(bayou_compaction_schwi_tests bayou_compaction_schwi_tests.cpp)
add_dependencies(bayou_compaction_schwi_tests bayou_scoped_package)
target_include_directories(bayou_compaction_schwi_tests PRIVATE ${BAYOU_SCOPED_DIR}
    ../../disnet/include ../../disnet/test ../../utility/include)
target_link_libraries(bayou_compaction_schwi_tests PRIVATE tet_chronicler_host schwi)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(bayou_compaction_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME bayou_compaction_schwi_tests COMMAND bayou_compaction_schwi_tests)
set_tests_properties(bayou_compaction_schwi_tests PROPERTIES TIMEOUT 60)
set(BAYOU_OWNER_DIR ${CMAKE_CURRENT_BINARY_DIR}/bayou_owner)
add_custom_command(OUTPUT ${BAYOU_OWNER_DIR}/game.hpp ${BAYOU_OWNER_DIR}/game.js
    COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
        --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/owner-combat/tsconfig.json
        --out-dir ${BAYOU_OWNER_DIR}
    DEPENDS bayou_game_package ${bayou_build_sources} ../ts/native/owner-combat/tsconfig.json
    VERBATIM)
add_custom_target(bayou_owner_package DEPENDS ${BAYOU_OWNER_DIR}/game.hpp ${BAYOU_OWNER_DIR}/game.js)
add_executable(bayou_owner_schwi_tests bayou_owner_schwi_tests.cpp)
add_dependencies(bayou_owner_schwi_tests bayou_owner_package)
target_include_directories(bayou_owner_schwi_tests PRIVATE ${BAYOU_OWNER_DIR}
    ../../disnet/include ../../disnet/test ../../utility/include)
target_link_libraries(bayou_owner_schwi_tests PRIVATE tet_chronicler_host schwi)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(bayou_owner_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME bayou_owner_schwi_tests COMMAND bayou_owner_schwi_tests)
set_tests_properties(bayou_owner_schwi_tests PROPERTIES TIMEOUT 60)
add_executable(bayou_journal_schwi_tests bayou_journal_schwi_tests.cpp)
target_include_directories(bayou_journal_schwi_tests PRIVATE
    ../../disnet/include ../../disnet/test ../../utility/include)
target_link_libraries(bayou_journal_schwi_tests PRIVATE tet_chronicler_host schwi)
add_test(NAME bayou_journal_schwi_tests COMMAND bayou_journal_schwi_tests)
set_tests_properties(bayou_journal_schwi_tests PROPERTIES TIMEOUT 60)
add_executable(bayou_native_schwi_tests bayou_native_schwi_tests.cpp)
add_dependencies(bayou_native_schwi_tests bayou_game_package)
target_include_directories(bayou_native_schwi_tests PRIVATE ${BAYOU_GENERATED_DIR}
    ../../disnet/include ../../disnet/test ../../utility/include)
target_link_libraries(bayou_native_schwi_tests PRIVATE tet_chronicler_host schwi)
add_test(NAME bayou_native_schwi_tests COMMAND bayou_native_schwi_tests)
set_tests_properties(bayou_native_schwi_tests PROPERTIES TIMEOUT 60)
add_executable(bayou_combat_schwi_tests bayou_combat_schwi_tests.cpp)
add_dependencies(bayou_combat_schwi_tests bayou_combat_package)
target_include_directories(bayou_combat_schwi_tests PRIVATE ${BAYOU_COMBAT_DIR}
    ../../disnet/include ../../disnet/test ../../utility/include)
target_link_libraries(bayou_combat_schwi_tests PRIVATE tet_chronicler_host schwi)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(bayou_combat_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME bayou_combat_schwi_tests COMMAND bayou_combat_schwi_tests)
set_tests_properties(bayou_combat_schwi_tests PROPERTIES TIMEOUT 60)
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
