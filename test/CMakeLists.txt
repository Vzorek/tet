cmake_minimum_required(VERSION 3.20)
project(tet_lvar_tests LANGUAGES CXX)

enable_testing()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Storage tests use real Chronicler and the host NOR shim, without a JS VM.
add_library(tet_chronicler_host STATIC ../../chronicler/chronicler.cpp)
target_include_directories(tet_chronicler_host PUBLIC ../include ../../chronicler/include ../../events/include
    ../../utility/include host_flash)
foreach(storage_test chronicler_preserving_tests device_journal_tests failure_log_tests bayou_journal_tests bayou_native_journal_tests bayou_setup_journal_tests bayou_root_archive_tests bayou_compact_journal_tests bayou_large_storage_tests)
    add_executable(${storage_test} ${storage_test}.cpp)
    target_link_libraries(${storage_test} PRIVATE tet_chronicler_host)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${storage_test} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME ${storage_test} COMMAND ${storage_test})
endforeach()

# Packages, setups and sessions; the golden package is shared with the TypeScript build.
add_executable(package_tests package_tests.cpp)
target_link_libraries(package_tests PRIVATE tet_chronicler_host)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(package_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME package_tests COMMAND package_tests ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/package-golden.hex
    ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/package-guest-golden.hex)

foreach(native_test airtime_tests uplink_tests partial_carrier_tests bayou_replica_tests bayou_game_tests bayou_transport_tests bayou_random_tests bayou_setup_tests bayou_operand_tests bayou_owner_link_tests bayou_evidence_tests bayou_compaction_tests bayou_large_review_tests)
    add_executable(${native_test} ${native_test}.cpp)
    target_include_directories(${native_test} PRIVATE ../include ../../events/include ../../utility/include)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${native_test} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME ${native_test} COMMAND ${native_test})
endforeach()

# Native tables are a reference-test backend; deployed game logic is runtime JS.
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
add_executable(run_control_schwi_tests run_control_schwi_tests.cpp)
target_include_directories(run_control_schwi_tests PRIVATE
    ../../disnet/include ../../disnet/test ../../utility/include)
target_link_libraries(run_control_schwi_tests PRIVATE tet_chronicler_host schwi)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(run_control_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME run_control_schwi_tests COMMAND run_control_schwi_tests)
set_tests_properties(run_control_schwi_tests PROPERTIES TIMEOUT 120)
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
    # Tet itself is header-only; only Chronicler needs compiling for the host.
    add_library(tet_runtime STATIC ../../chronicler/chronicler.cpp)
    target_include_directories(tet_runtime PUBLIC ../include ../../chronicler/include ../../events/include
        ../../utility/include host_flash)
    target_link_libraries(tet_runtime PUBLIC mjaculus::mjaculus)
    set(BAYOU_JS_DIR ${CMAKE_CURRENT_BINARY_DIR}/bayou_js)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/combat/game.js ${BAYOU_JS_DIR}/economy/game.js
            ${BAYOU_JS_DIR}/combat/package.bin ${BAYOU_JS_DIR}/economy/package.bin ${BAYOU_JS_DIR}/scoped/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --adapter game:generic=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/bayou-render.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/partitioned-combat/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/combat
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/economy
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/scoped-setup/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/scoped
        DEPENDS bayou_game_package ${bayou_build_sources} fixtures/bayou-render.js
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/partial/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/partial-counter/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/partial
        DEPENDS bayou_game_package ${bayou_build_sources}
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/timers/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/timers/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/timers
        DEPENDS bayou_game_package ${bayou_build_sources}
        VERBATIM)
    # The same scheduling game twice: not pausable, as its source declares, and pausable, discarding events made
    # during an unheard pause.
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/schedule/package.bin ${BAYOU_JS_DIR}/schedule-pausable/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/schedule/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/schedule
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --allow-pause --paused-events discard
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/schedule/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/schedule-pausable
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/schedule/game.ts ../ts/native/schedule/player-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/routing/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/routing-game/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/routing
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/routing-game/game.ts ../ts/native/routing-game/router-generic.ts
            ../ts/native/routing-game/truck-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/trucks/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/card-trucks/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/trucks
        DEPENDS bayou_game_package ${bayou_build_sources} ../ts/native/card-trucks/game.ts
            ../ts/native/card-trucks/box-reader.ts ../ts/native/card-trucks/truck-reader.ts
            ../ts/native/card-trucks/office-laptop.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/trucks-partial/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/card-trucks-partial/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/trucks-partial
        DEPENDS bayou_game_package ${bayou_build_sources} ../ts/native/card-trucks-partial/game.ts
            ../ts/native/card-trucks/box-reader.ts ../ts/native/card-trucks/truck-reader.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/trucks-always/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/card-trucks-always/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/trucks-always
        DEPENDS bayou_game_package ${bayou_build_sources} ../ts/native/card-trucks-always/game.ts
            ../ts/native/card-trucks/box-reader.ts ../ts/native/card-trucks-always/truck-reader.ts
            ../ts/native/card-trucks/office-laptop.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/publications/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/publications/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/publications
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/publications/game.ts ../ts/native/publications/player-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/claims/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/full-claims/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/claims
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/full-claims/game.ts ../ts/native/full-claims/player-generic.ts
            ../ts/native/full-claims/referee-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/partial-publications/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/partial-publications/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/partial-publications
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/partial-publications/game.ts ../ts/native/partial-publications/player-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/charging/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/charging/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/charging
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/charging/game.ts ../ts/native/charging/player-generic.ts
            ../ts/native/charging/charger-generic.ts
        VERBATIM)
    # GhostBuster, ported (tet/docs/ghostbuster-game.md).
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/ghostbuster/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/ghostbuster/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/ghostbuster
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/ghostbuster/game.ts ../ts/native/ghostbuster/artefact-generic.ts
            ../ts/native/ghostbuster/charger-generic.ts ../ts/native/ghostbuster/ghost-generic.ts
            ../ts/native/ghostbuster/organizer-generic.ts
            ../ts/native/ghostbuster/pack-generic.ts ../ts/native/ghostbuster/portal-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/partial-packs/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/partial-packs/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/partial-packs
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/partial-packs/game.ts ../ts/native/partial-packs/pack-generic.ts
            ../ts/native/partial-packs/charger-generic.ts ../ts/native/partial-packs/ghost-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/barter/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/barter/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/barter
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/barter/game.ts ../ts/native/barter/stall-generic.ts ../ts/native/barter/trader-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/flag-race/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/flag-race/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/flag-race
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/flag-race/game.ts ../ts/native/flag-race/player-generic.ts
            ../ts/native/flag-race/referee-generic.ts ../ts/native/flag-race/player-console.ts
            ../ts/native/flag-race/referee-console.ts
        VERBATIM)
    # A full root whose local effects are final (remoteReconciliation "never"), and the same game pausable.
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/lights-score/package.bin ${BAYOU_JS_DIR}/lights-score-paused/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/lights-score/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/lights-score
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/lights-score-paused/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/lights-score-paused
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/lights-score/game.ts ../ts/native/lights-score/house-generic.ts
            ../ts/native/lights-score/player-generic.ts ../ts/native/lights-score-paused/game.ts
        VERBATIM)
    # Game invariants under a full root, checked by the root over every device's state.
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/full-invariants/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/full-invariants/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/full-invariants
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/full-invariants/game.ts ../ts/native/full-invariants/player-generic.ts
        VERBATIM)
    # Neighborhood interactions under a full root: the charging and partial-packs walks played by owner histories.
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/full-charging/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/full-charging/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/full-charging
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/full-charging/game.ts ../ts/native/full-charging/base-generic.ts
            ../ts/native/full-charging/base-s3-root.ts
            ../ts/native/full-charging/pack-generic.ts ../ts/native/charging/charger-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/full-ticks/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/full-ticks/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/full-ticks
        DEPENDS bayou_game_package ${bayou_build_sources}
            ../ts/native/full-ticks/game.ts ../ts/native/full-ticks/base-generic.ts
            ../ts/native/full-ticks/pack-generic.ts
        VERBATIM)
    add_custom_target(bayou_js_packages DEPENDS ${BAYOU_JS_DIR}/combat/game.js ${BAYOU_JS_DIR}/economy/game.js
        ${BAYOU_JS_DIR}/full-charging/package.bin ${BAYOU_JS_DIR}/full-ticks/package.bin
        ${BAYOU_JS_DIR}/lights-score/package.bin ${BAYOU_JS_DIR}/lights-score-paused/package.bin
        ${BAYOU_JS_DIR}/full-invariants/package.bin
        ${BAYOU_JS_DIR}/partial/package.bin ${BAYOU_JS_DIR}/timers/package.bin
        ${BAYOU_JS_DIR}/schedule/package.bin ${BAYOU_JS_DIR}/schedule-pausable/package.bin
        ${BAYOU_JS_DIR}/routing/package.bin ${BAYOU_JS_DIR}/trucks/package.bin
        ${BAYOU_JS_DIR}/trucks-partial/package.bin ${BAYOU_JS_DIR}/trucks-always/package.bin
        ${BAYOU_JS_DIR}/publications/package.bin ${BAYOU_JS_DIR}/claims/package.bin
        ${BAYOU_JS_DIR}/flag-race/package.bin ${BAYOU_JS_DIR}/partial-publications/package.bin
        ${BAYOU_JS_DIR}/charging/package.bin ${BAYOU_JS_DIR}/partial-packs/package.bin
        ${BAYOU_JS_DIR}/ghostbuster/package.bin
        ${BAYOU_JS_DIR}/barter/package.bin)
    # The widths example by both backends: native tables and runtime JS must leave the same state bytes.
    set(BAYOU_WIDTHS_DIR ${CMAKE_CURRENT_BINARY_DIR}/bayou_widths)
    add_custom_command(OUTPUT ${BAYOU_WIDTHS_DIR}/native/game.hpp ${BAYOU_WIDTHS_DIR}/widths/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/widths/tsconfig.json
            --out-dir ${BAYOU_WIDTHS_DIR}/native
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/native-build-cli.js
            --backend runtime --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/native/widths/tsconfig.json
            --out-dir ${BAYOU_WIDTHS_DIR}/widths
        DEPENDS bayou_game_package ${bayou_build_sources} ../ts/native/widths/tsconfig.json
        VERBATIM)
    add_custom_target(bayou_widths_packages
        DEPENDS ${BAYOU_WIDTHS_DIR}/native/game.hpp ${BAYOU_WIDTHS_DIR}/widths/package.bin)
    add_executable(bayou_widths_tests bayou_widths_tests.cpp)
    add_dependencies(bayou_widths_tests bayou_widths_packages)
    target_include_directories(bayou_widths_tests PRIVATE ${BAYOU_WIDTHS_DIR}/native)
    target_link_libraries(bayou_widths_tests PRIVATE tet_runtime)
    add_test(NAME bayou_widths_tests COMMAND bayou_widths_tests ${BAYOU_WIDTHS_DIR})

    add_executable(bayou_js_tests bayou_js_tests.cpp)
    add_dependencies(bayou_js_tests bayou_js_packages)
    target_link_libraries(bayou_js_tests PRIVATE tet_runtime)
    add_test(NAME bayou_js_tests COMMAND bayou_js_tests ${BAYOU_JS_DIR})

    # The partial-root runtime's JsGame (package ABI 2) on the golden package shared with the TypeScript build.
    add_executable(partial_js_tests partial_js_tests.cpp)
    target_link_libraries(partial_js_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_js_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_js_tests COMMAND partial_js_tests ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/package-partial-golden.hex)

    # A device's own play in games with a partial root (Outbox, its records, LocalPlay on the device journal) on the same golden package.
    add_executable(partial_local_tests partial_local_tests.cpp)
    target_link_libraries(partial_local_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_local_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_local_tests COMMAND partial_local_tests ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/package-partial-golden.hex)

    # Neighbor bindings, stale reads, and onEnter and onLeave on a device's own play, on the charging example.
    add_executable(partial_neighbor_tests partial_neighbor_tests.cpp)
    add_dependencies(partial_neighbor_tests bayou_js_packages)
    target_link_libraries(partial_neighbor_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_neighbor_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_neighbor_tests COMMAND partial_neighbor_tests ${BAYOU_JS_DIR}/charging/package.bin)

    # Ticks, physical state and the version counters on a device's own play, on the partial-packs example.
    add_executable(partial_tick_tests partial_tick_tests.cpp)
    add_dependencies(partial_tick_tests bayou_js_packages)
    target_link_libraries(partial_tick_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_tick_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_tick_tests COMMAND partial_tick_tests ${BAYOU_JS_DIR}/partial-packs/package.bin)

    # Transactions between neighbors (sale, loss; trap, doubling) on the partial-packs example: every scenario of the
    # protocol by conservation counts, restarts, torn records, the escrow ring and responder table, and a property test;
    # reservations against the holders' own rules on the barter test game (swap, doubling; sell, loss).
    add_executable(partial_transaction_tests partial_transaction_tests.cpp)
    add_dependencies(partial_transaction_tests bayou_js_packages)
    target_link_libraries(partial_transaction_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_transaction_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_transaction_tests COMMAND partial_transaction_tests ${BAYOU_JS_DIR}/partial-packs/package.bin
        ${BAYOU_JS_DIR}/barter/package.bin)

    # The root's side of games with a partial root (its records, RootPlay on the device journal, AckBatch, the timeline's events).
    add_executable(partial_root_tests partial_root_tests.cpp)
    target_link_libraries(partial_root_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_root_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_root_tests COMMAND partial_root_tests ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/package-partial-golden.hex)

    # Calls into game logic per submission and per commit; prints counts, not times.
    add_executable(bayou_replay_benchmark bayou_replay_benchmark.cpp)
    add_dependencies(bayou_replay_benchmark bayou_js_packages)
    target_link_libraries(bayou_replay_benchmark PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(bayou_replay_benchmark PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME bayou_replay_benchmark COMMAND bayou_replay_benchmark ${BAYOU_JS_DIR})

    add_executable(bayou_host_tests bayou_host_tests.cpp)
    add_dependencies(bayou_host_tests bayou_js_packages)
    target_link_libraries(bayou_host_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(bayou_host_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME bayou_host_tests COMMAND bayou_host_tests ${BAYOU_JS_DIR})

    add_executable(bayou_window_tests bayou_window_tests.cpp)
    target_link_libraries(bayou_window_tests PRIVATE tet_runtime)
    add_test(NAME bayou_window_tests COMMAND bayou_window_tests)

    add_executable(bayou_node_tests bayou_node_tests.cpp)
    add_dependencies(bayou_node_tests bayou_js_packages)
    target_link_libraries(bayou_node_tests PRIVATE tet_runtime)
    add_test(NAME bayou_node_tests COMMAND bayou_node_tests ${BAYOU_JS_DIR})

    add_executable(bayou_relay_tests bayou_relay_tests.cpp)
    target_link_libraries(bayou_relay_tests PRIVATE tet_runtime)
    add_test(NAME bayou_relay_tests COMMAND bayou_relay_tests)

    add_executable(bayou_publication_traffic_tests bayou_publication_traffic_tests.cpp)
    target_link_libraries(bayou_publication_traffic_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(bayou_publication_traffic_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME bayou_publication_traffic_tests COMMAND bayou_publication_traffic_tests)

    add_executable(node_relay_schwi_tests node_relay_schwi_tests.cpp)
    add_dependencies(node_relay_schwi_tests bayou_js_packages)
    target_include_directories(node_relay_schwi_tests PRIVATE
        ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(node_relay_schwi_tests PRIVATE tet_runtime schwi)
    add_test(NAME node_relay_schwi_tests COMMAND node_relay_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(node_relay_schwi_tests PROPERTIES TIMEOUT 300)

    add_executable(node_publication_schwi_tests node_publication_schwi_tests.cpp)
    add_dependencies(node_publication_schwi_tests bayou_js_packages)
    target_include_directories(node_publication_schwi_tests PRIVATE
        ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(node_publication_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(node_publication_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME node_publication_schwi_tests COMMAND node_publication_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(node_publication_schwi_tests PROPERTIES TIMEOUT 300)

    # Games with a partial root through Node (PartialRun) on the golden package shared with the TypeScript build.
    add_executable(partial_run_schwi_tests partial_run_schwi_tests.cpp)
    target_include_directories(partial_run_schwi_tests PRIVATE
        ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(partial_run_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_run_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_run_schwi_tests COMMAND partial_run_schwi_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/package-partial-golden.hex)
    set_tests_properties(partial_run_schwi_tests PROPERTIES TIMEOUT 300)

    # The charging example through Node over Schwi: players walk up to chargers and away, entering and leaving.
    add_executable(charging_schwi_tests charging_schwi_tests.cpp)
    add_dependencies(charging_schwi_tests bayou_js_packages)
    target_include_directories(charging_schwi_tests PRIVATE
        ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(charging_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(charging_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME charging_schwi_tests COMMAND charging_schwi_tests ${BAYOU_JS_DIR}/charging/package.bin)
    set_tests_properties(charging_schwi_tests PROPERTIES TIMEOUT 300)

    # GhostBuster through Node over the Schwi radio, in the default mode.
    add_executable(ghostbuster_schwi_tests ghostbuster_schwi_tests.cpp)
    add_dependencies(ghostbuster_schwi_tests bayou_js_packages)
    target_include_directories(ghostbuster_schwi_tests PRIVATE
        ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(ghostbuster_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(ghostbuster_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME ghostbuster_schwi_tests COMMAND ghostbuster_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(ghostbuster_schwi_tests PROPERTIES TIMEOUT 600)

    # Ticks and physical state through Node over the Schwi radio, on the partial-packs example.
    add_executable(partial_packs_schwi_tests partial_packs_schwi_tests.cpp)
    add_dependencies(partial_packs_schwi_tests bayou_js_packages)
    target_include_directories(partial_packs_schwi_tests PRIVATE
        ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(partial_packs_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_packs_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_packs_schwi_tests COMMAND partial_packs_schwi_tests ${BAYOU_JS_DIR}/partial-packs/package.bin)
    set_tests_properties(partial_packs_schwi_tests PROPERTIES TIMEOUT 300)

    # A game with a full root and a root class through Node: root events read LVars, timeline events become history operations (full-claims).
    add_executable(full_root_schwi_tests full_root_schwi_tests.cpp)
    add_dependencies(full_root_schwi_tests bayou_js_packages)
    target_include_directories(full_root_schwi_tests PRIVATE
        ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(full_root_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(full_root_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME full_root_schwi_tests COMMAND full_root_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(full_root_schwi_tests PROPERTIES TIMEOUT 600)

    # Local effects are final under a full root: a bust keeps its ectoplasm while the root drops its score at commit;
    # no root operations, paused or not (lights-score, lights-score-paused); game invariants (full-invariants).
    add_executable(full_final_schwi_tests full_final_schwi_tests.cpp)
    add_dependencies(full_final_schwi_tests bayou_js_packages)
    target_include_directories(full_final_schwi_tests PRIVATE
        ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(full_final_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(full_final_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME full_final_schwi_tests COMMAND full_final_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(full_final_schwi_tests PROPERTIES TIMEOUT 600)

    # Neighbor bindings, entering and leaving, ticks and physical state under a full root (full-charging); ticks under
    # remoteReconciliation "always" (full-ticks).
    add_executable(full_neighbor_schwi_tests full_neighbor_schwi_tests.cpp)
    add_dependencies(full_neighbor_schwi_tests bayou_js_packages)
    target_include_directories(full_neighbor_schwi_tests PRIVATE
        ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(full_neighbor_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(full_neighbor_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME full_neighbor_schwi_tests COMMAND full_neighbor_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(full_neighbor_schwi_tests PROPERTIES TIMEOUT 600)

    # The flag-race example (ts/native/flag-race) with six residents and a partial root; its congestion run with twenty
    # residents is a ctest entry of its own, as it takes longer.
    add_executable(flag_race_schwi_tests flag_race_schwi_tests.cpp)
    add_dependencies(flag_race_schwi_tests bayou_js_packages)
    target_include_directories(flag_race_schwi_tests PRIVATE
        ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(flag_race_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(flag_race_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME flag_race_schwi_tests COMMAND flag_race_schwi_tests ${BAYOU_JS_DIR} scenarios)
    set_tests_properties(flag_race_schwi_tests PROPERTIES TIMEOUT 600)
    add_test(NAME flag_race_congestion_tests COMMAND flag_race_schwi_tests ${BAYOU_JS_DIR} congestion)
    set_tests_properties(flag_race_congestion_tests PROPERTIES TIMEOUT 1200)
    # Fifty devices over 11 hops: with the fixed Flood TTL of 2, with the TTL each resident adapts from 10, and from 2.
    add_test(NAME flag_race_area_tests COMMAND flag_race_schwi_tests ${BAYOU_JS_DIR} area 2 adapted adapted/2)
    set_tests_properties(flag_race_area_tests PROPERTIES TIMEOUT 1200)
    # The same on ns-3's ESP-NOW MAC and PHY, with collisions: configure with -DSCHWI_WITH_NS3=ON and ns-3 3.44 on
    # CMAKE_PREFIX_PATH (schwi/README.md).
    if (TARGET schwi_ns3)
        target_link_libraries(flag_race_schwi_tests PRIVATE schwi_ns3)
        target_compile_definitions(flag_race_schwi_tests PRIVATE TET_SCHWI_NS3)
        add_test(NAME flag_race_area_ns3_tests COMMAND flag_race_schwi_tests ${BAYOU_JS_DIR} area --ns3 2 adapted)
        set_tests_properties(flag_race_area_ns3_tests PROPERTIES TIMEOUT 3600)
    endif()

    # The same, on a second chronicler::Journal: the device journal and the partial-root runtime need only the concept.
    add_executable(partial_run_journal_tests partial_run_schwi_tests.cpp)
    target_compile_definitions(partial_run_journal_tests PRIVATE TET_FORWARDING_JOURNAL)
    target_include_directories(partial_run_journal_tests PRIVATE
        ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(partial_run_journal_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_run_journal_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_run_journal_tests COMMAND partial_run_journal_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/package-partial-golden.hex)
    set_tests_properties(partial_run_journal_tests PROPERTIES TIMEOUT 300)

    add_executable(node_clock_schwi_tests node_clock_schwi_tests.cpp)
    add_dependencies(node_clock_schwi_tests bayou_js_packages)
    target_include_directories(node_clock_schwi_tests PRIVATE
        ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(node_clock_schwi_tests PRIVATE tet_runtime schwi)
    add_test(NAME node_clock_schwi_tests COMMAND node_clock_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(node_clock_schwi_tests PROPERTIES TIMEOUT 300)

    add_executable(node_loading_tests node_loading_tests.cpp)
    add_dependencies(node_loading_tests bayou_js_packages)
    target_link_libraries(node_loading_tests PRIVATE tet_runtime)
    add_test(NAME node_loading_tests COMMAND node_loading_tests ${BAYOU_JS_DIR})

    add_executable(node_loading_schwi_tests node_loading_schwi_tests.cpp)
    add_dependencies(node_loading_schwi_tests bayou_js_packages)
    target_include_directories(node_loading_schwi_tests PRIVATE
        ../../disnet/include ../../disnet/test ../../utility/include)
    target_link_libraries(node_loading_schwi_tests PRIVATE tet_runtime schwi)
    add_test(NAME node_loading_schwi_tests COMMAND node_loading_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(node_loading_schwi_tests PROPERTIES TIMEOUT 300)

    add_executable(routing_game_tests routing_game_tests.cpp)
    add_dependencies(routing_game_tests bayou_js_packages)
    target_link_libraries(routing_game_tests PRIVATE tet_runtime)
    add_test(NAME routing_game_tests COMMAND routing_game_tests ${BAYOU_JS_DIR})

    add_executable(library_tests library_tests.cpp)
    target_link_libraries(library_tests PRIVATE tet_runtime)
    add_test(NAME library_tests COMMAND library_tests)
endif()
