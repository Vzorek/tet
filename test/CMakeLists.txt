cmake_minimum_required(VERSION 3.20)
project(tet_lvar_tests LANGUAGES CXX)

enable_testing()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(../cmake/bricks.cmake)
# Tet's headers send through disnet's network concept.
include_directories(${bricks_SOURCE_DIR}/disnet/include)

# Storage tests use real Chronicler and the host NOR shim, without a JS VM.
add_library(tet_chronicler_host STATIC ${bricks_SOURCE_DIR}/chronicler/chronicler.cpp)
target_include_directories(tet_chronicler_host PUBLIC ../include ${bricks_SOURCE_DIR}/chronicler/include ${bricks_SOURCE_DIR}/events/include
    ${bricks_SOURCE_DIR}/utility/include ${bricks_SOURCE_DIR}/chronicler/host_flash)
foreach(storage_test chronicler_preserving_tests device_journal_tests failure_log_tests)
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

foreach(host_test airtime_tests uplink_tests shared_tests shared_gossip_tests partial_carrier_tests bayou_setup_tests
        gateway_tests)
    add_executable(${host_test} ${host_test}.cpp)
    target_include_directories(${host_test} PRIVATE ../include ${bricks_SOURCE_DIR}/events/include ${bricks_SOURCE_DIR}/utility/include)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${host_test} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME ${host_test} COMMAND ${host_test})
endforeach()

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
    add_subdirectory(${bricks_SOURCE_DIR}/schwi schwi_build)
endif()
add_executable(session_control_schwi_tests session_control_schwi_tests.cpp)
target_include_directories(session_control_schwi_tests PRIVATE
    ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
target_link_libraries(session_control_schwi_tests PRIVATE tet_chronicler_host schwi)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(session_control_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME session_control_schwi_tests COMMAND session_control_schwi_tests)
set_tests_properties(session_control_schwi_tests PROPERTIES TIMEOUT 120)
add_executable(lvar_schwi_tests lvar_schwi_tests.cpp)
target_include_directories(lvar_schwi_tests PRIVATE
    ../include ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
target_link_libraries(lvar_schwi_tests PRIVATE schwi)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(lvar_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME lvar_schwi_tests COMMAND lvar_schwi_tests)
set_tests_properties(lvar_schwi_tests PROPERTIES TIMEOUT 30)

add_executable(mechanics_schwi_tests mechanics_schwi_tests.cpp)
target_include_directories(mechanics_schwi_tests PRIVATE
    ../include ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
target_link_libraries(mechanics_schwi_tests PRIVATE schwi)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(mechanics_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME mechanics_schwi_tests COMMAND mechanics_schwi_tests)
set_tests_properties(mechanics_schwi_tests PROPERTIES TIMEOUT 30)

option(TET_BUILD_RUNTIME_TESTS "Build real mJaculus/Chronicler/Schwi integration" ON)
if (TET_BUILD_RUNTIME_TESTS)
    enable_language(C)
    add_subdirectory(${bricks_SOURCE_DIR}/mjaculus mjaculus_build)
    # Game packages are built by the TypeScript build (docs/compiler.md).
    find_program(TET_NPM_EXECUTABLE npm REQUIRED)
    find_program(NODE_EXECUTABLE node REQUIRED)
    file(GLOB_RECURSE game_build_sources CONFIGURE_DEPENDS
        ../ts/analysis/*.ts ../ts/verification/*.ts ../ts/games/*.ts)
    set(GAME_BUILD_STAMP ${CMAKE_CURRENT_BINARY_DIR}/game_build.stamp)
    add_custom_command(OUTPUT ${GAME_BUILD_STAMP}
        COMMAND ${TET_NPM_EXECUTABLE} run compile --prefix ${CMAKE_CURRENT_SOURCE_DIR}/../ts
        COMMAND ${CMAKE_COMMAND} -E touch ${GAME_BUILD_STAMP}
        DEPENDS ${game_build_sources} ../ts/tsconfig.json
        VERBATIM)
    add_custom_target(game_build DEPENDS ${GAME_BUILD_STAMP})

    # Tet itself is header-only; only Chronicler needs compiling for the host.
    add_library(tet_runtime STATIC ${bricks_SOURCE_DIR}/chronicler/chronicler.cpp)
    target_include_directories(tet_runtime PUBLIC ../include ${bricks_SOURCE_DIR}/chronicler/include ${bricks_SOURCE_DIR}/events/include
        ${bricks_SOURCE_DIR}/utility/include ${bricks_SOURCE_DIR}/chronicler/host_flash)
    target_link_libraries(tet_runtime PUBLIC mjaculus::mjaculus)
    set(BAYOU_JS_DIR ${CMAKE_CURRENT_BINARY_DIR}/bayou_js)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/partial/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/partial-counter/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/partial
        DEPENDS game_build ${game_build_sources}
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/timers/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/timers/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/timers
        DEPENDS game_build ${game_build_sources}
        VERBATIM)
    # The scheduling game, whose root skips events made during an unheard pause.
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/schedule/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/schedule/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/schedule
        DEPENDS game_build ${game_build_sources}
            ../ts/games/schedule/game.ts ../ts/games/schedule/player-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/routing/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/routing-game/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/routing
        DEPENDS game_build ${game_build_sources}
            ../ts/games/routing-game/game.ts ../ts/games/routing-game/game-generic.ts
            ../ts/games/routing-game/router-view.ts ../ts/games/routing-game/source-view.ts
            ../ts/games/routing-game/factory-view.ts ../ts/games/routing-game/sink-view.ts
            ../ts/games/routing-game/source-generic.ts ../ts/games/routing-game/factory-generic.ts
            ../ts/games/routing-game/sink-generic.ts ../ts/games/routing-game/source-rg-box.ts
            ../ts/games/routing-game/factory-rg-box.ts ../ts/games/routing-game/sink-rg-box.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/trucks/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/card-trucks-inputs/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/trucks
        DEPENDS game_build ${game_build_sources} fixtures/card-trucks-inputs/game.ts
            fixtures/card-trucks-inputs/box-reader.ts fixtures/card-trucks-inputs/truck-reader.ts
            fixtures/card-trucks-inputs/game-laptop.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/trucks-partial/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/card-trucks-partial-inputs/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/trucks-partial
        DEPENDS game_build ${game_build_sources} fixtures/card-trucks-partial-inputs/game.ts
            fixtures/card-trucks-inputs/box-reader.ts fixtures/card-trucks-partial-inputs/truck-reader.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/trucks-always/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/card-trucks-always-inputs/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/trucks-always
        DEPENDS game_build ${game_build_sources} fixtures/card-trucks-always-inputs/game.ts
            fixtures/card-trucks-inputs/box-reader.ts fixtures/card-trucks-always-inputs/truck-reader.ts
            fixtures/card-trucks-inputs/game-laptop.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/publications/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/publications/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/publications
        DEPENDS game_build ${game_build_sources}
            ../ts/games/publications/game.ts ../ts/games/publications/player-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/chords/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/chords/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/chords
        DEPENDS game_build ${game_build_sources}
            ../ts/games/chords/game.ts ../ts/games/chords/player-generic.ts
            ../ts/games/chords/player-logic.ts ../ts/games/chords/game-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/claims/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/full-claims/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/claims
        DEPENDS game_build ${game_build_sources}
            ../ts/games/full-claims/game.ts ../ts/games/full-claims/player-generic.ts
            ../ts/games/full-claims/game-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/partial-publications/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/partial-publications/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/partial-publications
        DEPENDS game_build ${game_build_sources}
            ../ts/games/partial-publications/game.ts ../ts/games/partial-publications/player-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/charging/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/charging/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/charging
        DEPENDS game_build ${game_build_sources}
            ../ts/games/charging/game.ts ../ts/games/charging/player-generic.ts
            ../ts/games/charging/charger-generic.ts
        VERBATIM)
    # GhostBuster, ported.
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/ghostbuster/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/ghostbuster/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/ghostbuster
        DEPENDS game_build ${game_build_sources}
            ../ts/games/ghostbuster/game.ts ../ts/games/ghostbuster/artefact-generic.ts
            ../ts/games/ghostbuster/charger-generic.ts ../ts/games/ghostbuster/ghost-generic.ts
            ../ts/games/ghostbuster/pack-generic.ts ../ts/games/ghostbuster/artefact-semaphore.ts
            ../ts/games/ghostbuster/charger-semaphore.ts ../ts/games/ghostbuster/ghost-semaphore.ts
            ../ts/games/ghostbuster/pack-semaphore.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/partial-packs/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/partial-packs/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/partial-packs
        DEPENDS game_build ${game_build_sources}
            ../ts/games/partial-packs/game.ts ../ts/games/partial-packs/pack-generic.ts
            ../ts/games/partial-packs/charger-generic.ts ../ts/games/partial-packs/ghost-generic.ts ../ts/games/partial-packs/tent-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/fast-tick/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/fast-tick/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/fast-tick
        DEPENDS game_build ${game_build_sources}
            ../ts/games/fast-tick/game.ts ../ts/games/fast-tick/pulse-generic.ts ../ts/games/fast-tick/game-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/barter/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/barter/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/barter
        DEPENDS game_build ${game_build_sources}
            ../ts/games/barter/game.ts ../ts/games/barter/stall-generic.ts ../ts/games/barter/trader-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/teammates/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/teammates/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/teammates
        DEPENDS game_build ${game_build_sources}
            ../ts/games/teammates/game.ts ../ts/games/teammates/player-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/flag-race/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/flag-race/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/flag-race
        DEPENDS game_build ${game_build_sources}
            ../ts/games/flag-race/game.ts ../ts/games/flag-race/player-generic.ts
            ../ts/games/flag-race/game-generic.ts ../ts/games/flag-race/player-console.ts
            ../ts/games/flag-race/game-console.ts ../ts/games/flag-race/player-logic.ts
            ../ts/games/flag-race/player-robodeck.ts
        VERBATIM)
    # A full root whose local effects are final (corrections "pausedCorrectionsOnly"), and one under corrections
    # "liveCorrections".
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/lights-score/package.bin ${BAYOU_JS_DIR}/lights-score-live/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/lights-score/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/lights-score
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/lights-score-live/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/lights-score-live
        DEPENDS game_build ${game_build_sources}
            ../ts/games/lights-score/game.ts ../ts/games/lights-score/game-generic.ts
            ../ts/games/lights-score/player-generic.ts ../ts/games/lights-score-live/game.ts
        VERBATIM)
    # Timeline entries heard late, placed at their time (docs/sessions.md#late-entries).
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/late-storm/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/late-storm/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/late-storm
        DEPENDS game_build ${game_build_sources}
            ../ts/games/late-storm/game.ts ../ts/games/late-storm/game-generic.ts ../ts/games/late-storm/farm-generic.ts
        VERBATIM)
    # Lasting timeline events (docs/sessions.md#lasting-events).
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/lasting-storm/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/lasting-storm/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/lasting-storm
        DEPENDS game_build ${game_build_sources}
            ../ts/games/lasting-storm/game.ts ../ts/games/lasting-storm/game-generic.ts
            ../ts/games/lasting-storm/farm-generic.ts
        VERBATIM)
    # Shared values under a full root (docs/full-root.md).
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/raid-boss/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/raid-boss/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/raid-boss
        DEPENDS game_build ${game_build_sources}
            ../ts/games/raid-boss/game.ts ../ts/games/raid-boss/altar-generic.ts
            ../ts/games/raid-boss/game-generic.ts ../ts/games/raid-boss/shrine-generic.ts
        VERBATIM)
    # Counts of devices under a full root (docs/state.md#other-devices).
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/roll-call/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/roll-call/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/roll-call
        DEPENDS game_build ${game_build_sources}
            ../ts/games/roll-call/game.ts ../ts/games/roll-call/member-generic.ts
        VERBATIM)
    # Game invariants under a full root, checked by the root over every device's state.
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/full-invariants/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/full-invariants/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/full-invariants
        DEPENDS game_build ${game_build_sources}
            ../ts/games/full-invariants/game.ts ../ts/games/full-invariants/player-generic.ts
        VERBATIM)
    # Neighborhood interactions under a full root: the charging and partial-packs walks.
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/full-charging/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/full-charging/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/full-charging
        DEPENDS game_build ${game_build_sources}
            ../ts/games/full-charging/game.ts ../ts/games/full-charging/game-generic.ts
            ../ts/games/full-charging/game-s3-root.ts
            ../ts/games/full-charging/pack-generic.ts ../ts/games/charging/charger-generic.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/full-ticks/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/full-ticks/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/full-ticks
        DEPENDS game_build ${game_build_sources}
            ../ts/games/full-ticks/game.ts ../ts/games/full-ticks/game-generic.ts
            ../ts/games/full-ticks/charger-generic.ts ../ts/games/full-ticks/pack-generic.ts
        VERBATIM)
    # The widths example: every width and device id guards on the runtime's JS (docs/storage.md).
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/widths/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/widths/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/widths
        DEPENDS game_build ${game_build_sources} ../ts/games/widths/tsconfig.json
        VERBATIM)
    # The callbacks example: JS callbacks as actions and guards, with library code (docs/screens.md).
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/callbacks/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/callbacks/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/callbacks
        DEPENDS game_build ${game_build_sources} ../ts/games/callbacks/tsconfig.json
        VERBATIM)
    # The same on the partial-root runtime, with the callbacks' whole api.
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/partial-callbacks/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/../ts/games/partial-callbacks/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/partial-callbacks
        DEPENDS game_build ${game_build_sources} ../ts/games/partial-callbacks/tsconfig.json
            ../ts/games/partial-callbacks/game.ts
        VERBATIM)
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/arithmetic/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/arithmetic/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/arithmetic
        DEPENDS game_build ${game_build_sources} fixtures/arithmetic/game.ts
        VERBATIM)
    # Writes of a device's own values that `all` reads.
    add_custom_command(OUTPUT ${BAYOU_JS_DIR}/own-values/package.bin
        COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
            --project ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/own-values/tsconfig.json
            --out-dir ${BAYOU_JS_DIR}/own-values
        DEPENDS game_build ${game_build_sources}
            fixtures/own-values/game.ts fixtures/own-values/member-generic.ts
        VERBATIM)
    # A root whose own rules ask whether a lasting event is underway, under each kind of root.
    foreach(root partial full)
        add_custom_command(OUTPUT ${BAYOU_JS_DIR}/root-lasting-${root}/package.bin
            COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../ts/dist/analysis/game-build-cli.js
                --project ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/root-lasting/${root}/tsconfig.json
                --out-dir ${BAYOU_JS_DIR}/root-lasting-${root}
            DEPENDS game_build ${game_build_sources}
                fixtures/root-lasting/${root}/game.ts fixtures/root-lasting/storm.ts
                fixtures/root-lasting/game-generic.ts fixtures/root-lasting/player-generic.ts
            VERBATIM)
    endforeach()
    add_custom_target(bayou_js_packages DEPENDS
        ${BAYOU_JS_DIR}/full-charging/package.bin ${BAYOU_JS_DIR}/full-ticks/package.bin
        ${BAYOU_JS_DIR}/lights-score/package.bin ${BAYOU_JS_DIR}/lights-score-live/package.bin
        ${BAYOU_JS_DIR}/full-invariants/package.bin ${BAYOU_JS_DIR}/raid-boss/package.bin
        ${BAYOU_JS_DIR}/roll-call/package.bin ${BAYOU_JS_DIR}/partial/package.bin ${BAYOU_JS_DIR}/timers/package.bin
        ${BAYOU_JS_DIR}/schedule/package.bin
        ${BAYOU_JS_DIR}/routing/package.bin ${BAYOU_JS_DIR}/trucks/package.bin
        ${BAYOU_JS_DIR}/trucks-partial/package.bin ${BAYOU_JS_DIR}/trucks-always/package.bin
        ${BAYOU_JS_DIR}/publications/package.bin ${BAYOU_JS_DIR}/claims/package.bin ${BAYOU_JS_DIR}/chords/package.bin
        ${BAYOU_JS_DIR}/flag-race/package.bin ${BAYOU_JS_DIR}/partial-publications/package.bin
        ${BAYOU_JS_DIR}/charging/package.bin ${BAYOU_JS_DIR}/partial-packs/package.bin
        ${BAYOU_JS_DIR}/ghostbuster/package.bin ${BAYOU_JS_DIR}/fast-tick/package.bin
        ${BAYOU_JS_DIR}/barter/package.bin ${BAYOU_JS_DIR}/teammates/package.bin ${BAYOU_JS_DIR}/widths/package.bin ${BAYOU_JS_DIR}/callbacks/package.bin
        ${BAYOU_JS_DIR}/partial-callbacks/package.bin ${BAYOU_JS_DIR}/late-storm/package.bin
        ${BAYOU_JS_DIR}/lasting-storm/package.bin ${BAYOU_JS_DIR}/arithmetic/package.bin
        ${BAYOU_JS_DIR}/own-values/package.bin
        ${BAYOU_JS_DIR}/root-lasting-partial/package.bin ${BAYOU_JS_DIR}/root-lasting-full/package.bin)

    # The partial-root runtime's JsGame (of the format version) on the golden package shared with the TypeScript build.
    add_executable(partial_js_tests partial_js_tests.cpp)
    add_dependencies(partial_js_tests bayou_js_packages)
    target_link_libraries(partial_js_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_js_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_js_tests COMMAND partial_js_tests ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/package-partial-golden.hex
        ${BAYOU_JS_DIR})

    # A device's writes to shared values and of its own values that `all` reads, and their `W` records.
    add_executable(shared_play_tests shared_play_tests.cpp)
    add_dependencies(shared_play_tests bayou_js_packages)
    target_link_libraries(shared_play_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(shared_play_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME shared_play_tests COMMAND shared_play_tests ${BAYOU_JS_DIR}/raid-boss/package.bin
        ${BAYOU_JS_DIR}/own-values/package.bin)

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

    # The root's own writes to shared values, on lights-score: at its last write number it stops before keeping the event.
    add_executable(root_writes_tests root_writes_tests.cpp)
    add_dependencies(root_writes_tests bayou_js_packages)
    target_link_libraries(root_writes_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(root_writes_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME root_writes_tests COMMAND root_writes_tests ${BAYOU_JS_DIR}/lights-score/package.bin)

    # Ticks under a second apart, on the fast-tick test game: a device's every 250 ms and the root's every 500 ms, replay
    # after a boot and the root's view of the records, merged or not.
    add_executable(fast_tick_tests fast_tick_tests.cpp)
    add_dependencies(fast_tick_tests bayou_js_packages)
    target_link_libraries(fast_tick_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(fast_tick_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME fast_tick_tests COMMAND fast_tick_tests ${BAYOU_JS_DIR}/fast-tick/package.bin)

    # Transactions between neighbors (sale, loss; trap, doubling) on the partial-packs example: every scenario of the
    # protocol by conservation counts, restarts, torn records, the escrow ring and responder table, and a property test;
    # reservations against the holders' own rules on the barter test game (swap, doubling; sell, loss); two devices of
    # one class trading on the teammates test game.
    add_executable(partial_transaction_tests partial_transaction_tests.cpp)
    add_dependencies(partial_transaction_tests bayou_js_packages)
    target_link_libraries(partial_transaction_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_transaction_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_transaction_tests COMMAND partial_transaction_tests ${BAYOU_JS_DIR}/partial-packs/package.bin
        ${BAYOU_JS_DIR}/barter/package.bin ${BAYOU_JS_DIR}/teammates/package.bin)

    # The root's side of games with a partial root (its records, RootPlay on the device journal, AckBatch, the timeline's events).
    add_executable(partial_root_tests partial_root_tests.cpp)
    target_link_libraries(partial_root_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_root_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_root_tests COMMAND partial_root_tests ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/package-partial-golden.hex)

    add_executable(bayou_host_tests bayou_host_tests.cpp)
    add_dependencies(bayou_host_tests bayou_js_packages)
    target_link_libraries(bayou_host_tests PRIVATE tet_runtime)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(bayou_host_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME bayou_host_tests COMMAND bayou_host_tests ${BAYOU_JS_DIR})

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
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(node_relay_schwi_tests PRIVATE tet_runtime schwi)
    add_test(NAME node_relay_schwi_tests COMMAND node_relay_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(node_relay_schwi_tests PROPERTIES TIMEOUT 300)

    add_executable(node_publication_schwi_tests node_publication_schwi_tests.cpp)
    add_dependencies(node_publication_schwi_tests bayou_js_packages)
    target_include_directories(node_publication_schwi_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(node_publication_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(node_publication_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME node_publication_schwi_tests COMMAND node_publication_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(node_publication_schwi_tests PROPERTIES TIMEOUT 300)

    # Games with a partial root through Node (PartialSession) on the golden package shared with the TypeScript build.
    add_executable(partial_session_schwi_tests partial_session_schwi_tests.cpp)
    target_include_directories(partial_session_schwi_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(partial_session_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_session_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_session_schwi_tests COMMAND partial_session_schwi_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/package-partial-golden.hex)
    set_tests_properties(partial_session_schwi_tests PROPERTIES TIMEOUT 300)

    # The charging example through Node over Schwi: players walk up to chargers and away, entering and leaving.
    add_executable(charging_schwi_tests charging_schwi_tests.cpp)
    add_dependencies(charging_schwi_tests bayou_js_packages)
    target_include_directories(charging_schwi_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(charging_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(charging_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME charging_schwi_tests COMMAND charging_schwi_tests ${BAYOU_JS_DIR}/charging/package.bin)
    set_tests_properties(charging_schwi_tests PROPERTIES TIMEOUT 300)

    # GhostBuster through Node over the Schwi radio, under a partial root and a full one.
    add_executable(ghostbuster_schwi_tests ghostbuster_schwi_tests.cpp)
    add_dependencies(ghostbuster_schwi_tests bayou_js_packages)
    target_include_directories(ghostbuster_schwi_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(ghostbuster_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(ghostbuster_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME ghostbuster_schwi_tests COMMAND ghostbuster_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(ghostbuster_schwi_tests PROPERTIES TIMEOUT 600)

    # The routing game through Node over the Schwi radio, in the default mode (ts/games/routing-game/README.md).
    add_executable(routing_game_schwi_tests routing_game_schwi_tests.cpp)
    add_dependencies(routing_game_schwi_tests bayou_js_packages)
    target_include_directories(routing_game_schwi_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(routing_game_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(routing_game_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME routing_game_schwi_tests COMMAND routing_game_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(routing_game_schwi_tests PROPERTIES TIMEOUT 900)

    # The routing game's rg_box router adapter in the runtime, its render API calls and card visits (docs/screens.md).
    add_executable(routing_game_rg_box_tests routing_game_rg_box_tests.cpp)
    add_dependencies(routing_game_rg_box_tests bayou_js_packages)
    target_link_libraries(routing_game_rg_box_tests PRIVATE tet_runtime)
    target_compile_options(routing_game_rg_box_tests PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME routing_game_rg_box_tests COMMAND routing_game_rg_box_tests ${BAYOU_JS_DIR})

    # Ticks and physical state through Node over the Schwi radio, on the partial-packs example.
    add_executable(partial_packs_schwi_tests partial_packs_schwi_tests.cpp)
    add_dependencies(partial_packs_schwi_tests bayou_js_packages)
    target_include_directories(partial_packs_schwi_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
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
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(full_root_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(full_root_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME full_root_schwi_tests COMMAND full_root_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(full_root_schwi_tests PROPERTIES TIMEOUT 600)

    # Hardware events with parameters through Node: a chord's buttons reach its handler, are recorded as the input it
    # passes them on to, and replay the same on the device and in the full root's view (chords).
    add_executable(event_parameters_schwi_tests event_parameters_schwi_tests.cpp)
    add_dependencies(event_parameters_schwi_tests bayou_js_packages)
    target_include_directories(event_parameters_schwi_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(event_parameters_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(event_parameters_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME event_parameters_schwi_tests COMMAND event_parameters_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(event_parameters_schwi_tests PROPERTIES TIMEOUT 600)

    # Local effects are final under a full root: a bust keeps its ectoplasm while the root drops its score at commit;
    # no root operations, paused or not (lights-score); game invariants (full-invariants).
    add_executable(full_final_schwi_tests full_final_schwi_tests.cpp)
    add_dependencies(full_final_schwi_tests bayou_js_packages)
    target_include_directories(full_final_schwi_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(full_final_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(full_final_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME full_final_schwi_tests COMMAND full_final_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(full_final_schwi_tests PROPERTIES TIMEOUT 600)

    # Shared values among five devices that lose a third of what they hear (raid-boss).
    add_executable(shared_schwi_tests shared_schwi_tests.cpp)
    add_dependencies(shared_schwi_tests bayou_js_packages)
    target_include_directories(shared_schwi_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(shared_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(shared_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME shared_schwi_tests COMMAND shared_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(shared_schwi_tests PROPERTIES TIMEOUT 600)

    # Neighbor bindings, entering and leaving, ticks and physical state under a full root (full-charging); ticks under
    # corrections "liveCorrections" (full-ticks).
    add_executable(full_neighbor_schwi_tests full_neighbor_schwi_tests.cpp)
    add_dependencies(full_neighbor_schwi_tests bayou_js_packages)
    target_include_directories(full_neighbor_schwi_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(full_neighbor_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(full_neighbor_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME full_neighbor_schwi_tests COMMAND full_neighbor_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(full_neighbor_schwi_tests PROPERTIES TIMEOUT 600)

    # Not a test: a full root's console on a pseudo-terminal for trying the admin's live view (docs/admin-internals.md).
    add_executable(live_console_demo live_console_demo.cpp)
    add_dependencies(live_console_demo bayou_js_packages)
    target_include_directories(live_console_demo PRIVATE ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(live_console_demo PRIVATE tet_runtime schwi)

    # The full root on a computer, its radio a simulated board (docs/full-root.md#on-a-computer). Its partitions are files, so
    # Chronicler is built with host/flash in place of bricks' host_flash, for every part of this test.
    add_library(tet_computer_runtime STATIC ${bricks_SOURCE_DIR}/chronicler/chronicler.cpp)
    target_include_directories(tet_computer_runtime PUBLIC ../include ../computer/flash ${bricks_SOURCE_DIR}/chronicler/include
        ${bricks_SOURCE_DIR}/events/include ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(tet_computer_runtime PUBLIC mjaculus::mjaculus)
    add_executable(computer_root_schwi_tests computer_root_schwi_tests.cpp)
    add_dependencies(computer_root_schwi_tests bayou_js_packages)
    target_include_directories(computer_root_schwi_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(computer_root_schwi_tests PRIVATE tet_computer_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(computer_root_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME computer_root_schwi_tests COMMAND computer_root_schwi_tests ${BAYOU_JS_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}/computer_root_work)
    set_tests_properties(computer_root_schwi_tests PROPERTIES TIMEOUT 600)

    # The flag-race example (ts/games/flag-race) with six residents and a partial root; its congestion run with twenty
    # residents is a ctest entry of its own, as it takes longer.
    add_executable(flag_race_schwi_tests flag_race_schwi_tests.cpp)
    add_dependencies(flag_race_schwi_tests bayou_js_packages)
    target_include_directories(flag_race_schwi_tests PRIVATE .
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(flag_race_schwi_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(flag_race_schwi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME flag_race_schwi_tests COMMAND flag_race_schwi_tests ${BAYOU_JS_DIR} scenarios)
    set_tests_properties(flag_race_schwi_tests PROPERTIES TIMEOUT 600)
    add_test(NAME flag_race_congestion_tests COMMAND flag_race_schwi_tests ${BAYOU_JS_DIR} congestion)
    set_tests_properties(flag_race_congestion_tests PROPERTIES TIMEOUT 1200)
    # Fifty devices over 11 hops: with the fixed Flood TTL of 3, with the TTL each resident adapts from 10, and from 2.
    add_test(NAME flag_race_area_tests COMMAND flag_race_schwi_tests ${BAYOU_JS_DIR} area 3 adapted adapted/2)
    set_tests_properties(flag_race_area_tests PROPERTIES TIMEOUT 1200)
    # The same on ns-3's ESP-NOW MAC and PHY, with collisions: configure with -DSCHWI_WITH_NS3=ON and ns-3 3.44 on
    # CMAKE_PREFIX_PATH (Schwi's README, in bricks).
    if (TARGET schwi_ns3)
        target_link_libraries(flag_race_schwi_tests PRIVATE schwi_ns3)
        target_compile_definitions(flag_race_schwi_tests PRIVATE TET_SCHWI_NS3)
        add_test(NAME flag_race_area_ns3_tests COMMAND flag_race_schwi_tests ${BAYOU_JS_DIR} area --ns3 3 adapted)
        set_tests_properties(flag_race_area_ns3_tests PROPERTIES TIMEOUT 3600)

        # The shared-state measurements: minutes
        # each, so only `ctest -C Measurements` runs them.
        add_executable(shared_state_measurements shared_state_measurements.cpp)
        target_include_directories(shared_state_measurements PRIVATE
            ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
        target_link_libraries(shared_state_measurements PRIVATE tet_runtime schwi schwi_ns3)
        if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(shared_state_measurements PRIVATE -Wall -Wextra -Wpedantic)
        endif()
        foreach (experiment sizes size channel gossip reconnect flood)
            add_test(NAME shared_state_${experiment} CONFIGURATIONS Measurements
                COMMAND shared_state_measurements ${experiment} 1 2 3)
            set_tests_properties(shared_state_${experiment} PROPERTIES TIMEOUT 7200 LABELS measurements)
        endforeach()
        add_executable(shared_field_measurements shared_field_measurements.cpp)
        add_dependencies(shared_field_measurements bayou_js_packages)
        target_include_directories(shared_field_measurements PRIVATE
            ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
        target_link_libraries(shared_field_measurements PRIVATE tet_runtime schwi schwi_ns3)
        if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(shared_field_measurements PRIVATE -Wall -Wextra -Wpedantic)
        endif()
        foreach (layout dense spread)
            add_test(NAME shared_field_${layout} CONFIGURATIONS Measurements
                COMMAND shared_field_measurements ${BAYOU_JS_DIR} ${layout} 100 1)
            add_test(NAME shared_field_${layout}_counts CONFIGURATIONS Measurements
                COMMAND shared_field_measurements ${BAYOU_JS_DIR} ${layout} 100 1 roll-call)
            set_tests_properties(shared_field_${layout} shared_field_${layout}_counts
                PROPERTIES TIMEOUT 7200 LABELS measurements)
        endforeach()
        add_test(NAME flag_race_crowd_ns3 CONFIGURATIONS Measurements
            COMMAND flag_race_schwi_tests ${BAYOU_JS_DIR} crowd --ns3 50 100)
        add_test(NAME flag_race_clock CONFIGURATIONS Measurements
            COMMAND flag_race_schwi_tests ${BAYOU_JS_DIR} clock)
        add_test(NAME flag_race_clock_ns3 CONFIGURATIONS Measurements
            COMMAND flag_race_schwi_tests ${BAYOU_JS_DIR} clock --ns3)
        set_tests_properties(flag_race_crowd_ns3 flag_race_clock flag_race_clock_ns3
            PROPERTIES TIMEOUT 7200 LABELS measurements)
    endif()

    # The same, on a second chronicler::Journal: the device journal and the partial-root runtime need only the concept.
    add_executable(partial_session_journal_tests partial_session_schwi_tests.cpp)
    target_compile_definitions(partial_session_journal_tests PRIVATE TET_FORWARDING_JOURNAL)
    target_include_directories(partial_session_journal_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(partial_session_journal_tests PRIVATE tet_runtime schwi)
    if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(partial_session_journal_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME partial_session_journal_tests COMMAND partial_session_journal_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/package-partial-golden.hex)
    set_tests_properties(partial_session_journal_tests PROPERTIES TIMEOUT 300)

    add_executable(node_clock_schwi_tests node_clock_schwi_tests.cpp)
    add_dependencies(node_clock_schwi_tests bayou_js_packages)
    target_include_directories(node_clock_schwi_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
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
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(node_loading_schwi_tests PRIVATE tet_runtime schwi)
    add_test(NAME node_loading_schwi_tests COMMAND node_loading_schwi_tests ${BAYOU_JS_DIR})
    set_tests_properties(node_loading_schwi_tests PROPERTIES TIMEOUT 300)

    # Classes linked to devices by hand, on the raid-boss example (docs/sessions.md).
    add_executable(linking_schwi_tests linking_schwi_tests.cpp)
    add_dependencies(linking_schwi_tests bayou_js_packages)
    target_include_directories(linking_schwi_tests PRIVATE
        ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test ${bricks_SOURCE_DIR}/utility/include)
    target_link_libraries(linking_schwi_tests PRIVATE tet_runtime schwi)
    add_test(NAME linking_schwi_tests COMMAND linking_schwi_tests ${BAYOU_JS_DIR}/raid-boss/package.bin
        ${BAYOU_JS_DIR}/partial-packs/package.bin ${BAYOU_JS_DIR}/ghostbuster/package.bin)

    add_executable(library_tests library_tests.cpp)
    target_link_libraries(library_tests PRIVATE tet_runtime)
    add_test(NAME library_tests COMMAND library_tests)
endif()

# Device interaction transitions do not need a JS engine or panel hardware.
add_executable(rg_box_interaction_tests rg_box_interaction_tests.cpp)
add_test(NAME rg_box_interaction_tests COMMAND rg_box_interaction_tests)

# What a game's render API calls set on the box's screen (docs/screens.md#the-rg-box).
add_executable(rg_box_screen_tests rg_box_screen_tests.cpp)
add_test(NAME rg_box_screen_tests COMMAND rg_box_screen_tests)

add_executable(rg_box_hardware_tests rg_box_hardware_tests.cpp)
add_test(NAME rg_box_hardware_tests COMMAND rg_box_hardware_tests ${CMAKE_CURRENT_SOURCE_DIR}/../devices/rg_box/audio)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME bricks_commit COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/bricks.py check)
add_test(NAME firmware_script COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../scripts/firmware_test.py)
add_test(NAME radio_power COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../devices/power_test.py)
add_test(NAME rg_box_audio_tests COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/rg_box_audio_tests.py ${CMAKE_CURRENT_SOURCE_DIR}/../devices/rg_box/audio)

add_executable(rg_box_shell_tests rg_box_shell_tests.cpp)
add_test(NAME rg_box_shell_tests COMMAND rg_box_shell_tests)

# What a Logic board's render shows on its two LED strips and plays on its buzzer (docs/screens.md).
add_executable(logic_screen_tests logic_screen_tests.cpp)
target_include_directories(logic_screen_tests PRIVATE ../include ${bricks_SOURCE_DIR}/events/include ${bricks_SOURCE_DIR}/utility/include)
add_test(NAME logic_screen_tests COMMAND logic_screen_tests)

# What a robodeck render shows on the deck's 64×64 panel (docs/devices.md).
add_executable(robodeck_screen_tests robodeck_screen_tests.cpp)
target_include_directories(robodeck_screen_tests PRIVATE ../include ${bricks_SOURCE_DIR}/events/include ${bricks_SOURCE_DIR}/utility/include)
add_test(NAME robodeck_screen_tests COMMAND robodeck_screen_tests)

# What a semaphore render shows on its 12 LEDs, under the root, blink and hard-error indications (docs/screens.md).
add_executable(semaphore_screen_tests semaphore_screen_tests.cpp)
target_include_directories(semaphore_screen_tests PRIVATE ../include ${bricks_SOURCE_DIR}/events/include ${bricks_SOURCE_DIR}/utility/include)
add_test(NAME semaphore_screen_tests COMMAND semaphore_screen_tests)

# A Logic board's event names, and its crosses' gestures through bricks buttons (docs/devices.md).
add_executable(logic_inputs_tests logic_inputs_tests.cpp)
target_include_directories(logic_inputs_tests PRIVATE ../include ${bricks_SOURCE_DIR}/buttons/include ${bricks_SOURCE_DIR}/events/include
    ${bricks_SOURCE_DIR}/utility/include)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(logic_inputs_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME logic_inputs_tests COMMAND logic_inputs_tests ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/logic-events.txt)

# A RoboDeck's event names, and its D-pad's gestures through bricks buttons (docs/devices.md).
add_executable(robodeck_inputs_tests robodeck_inputs_tests.cpp)
target_include_directories(robodeck_inputs_tests PRIVATE ../include ${bricks_SOURCE_DIR}/buttons/include ${bricks_SOURCE_DIR}/events/include
    ${bricks_SOURCE_DIR}/utility/include)
if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(robodeck_inputs_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME robodeck_inputs_tests COMMAND robodeck_inputs_tests ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/robodeck-events.txt)

if(TET_BUILD_RUNTIME_TESTS)
    add_executable(device_identifier_tests device_identifier_tests.cpp)
    target_link_libraries(device_identifier_tests PRIVATE tet_runtime)
    add_test(NAME device_identifier_tests COMMAND device_identifier_tests)
endif()

add_executable(rg_box_settings_tests rg_box_settings_tests.cpp)
target_include_directories(rg_box_settings_tests PRIVATE rg_box_settings_shim ../include ${bricks_SOURCE_DIR}/events/include ${bricks_SOURCE_DIR}/utility/include)
add_test(NAME rg_box_settings_tests COMMAND rg_box_settings_tests)
