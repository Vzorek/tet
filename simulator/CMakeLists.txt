cmake_minimum_required(VERSION 3.20)
project(tet_simulator LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(../cmake/bricks.cmake)

add_subdirectory(${bricks_SOURCE_DIR}/mjaculus mjaculus)
add_subdirectory(${bricks_SOURCE_DIR}/schwi schwi)
add_library(tet_simulator_engine STATIC engine.cpp ${bricks_SOURCE_DIR}/chronicler/chronicler.cpp)
target_include_directories(tet_simulator_engine PUBLIC . ../include ../test ${bricks_SOURCE_DIR}/chronicler/host_flash
    ${bricks_SOURCE_DIR}/chronicler/include ${bricks_SOURCE_DIR}/events/include ${bricks_SOURCE_DIR}/utility/include ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test)
target_link_libraries(tet_simulator_engine PUBLIC mjaculus::mjaculus schwi)
# The simulated radio does not flicker, so near means near at once.
target_compile_definitions(tet_simulator_engine PUBLIC TET_SIGNAL_SMOOTHING=1)
target_compile_options(tet_simulator_engine PRIVATE -Wall -Wextra -Wpedantic)

if(EMSCRIPTEN)
    # Node handles real exceptions from malformed packages and device failures.
    target_compile_options(tet_simulator_engine PUBLIC -fexceptions)
    target_compile_options(mjaculus PUBLIC -fexceptions)
    # The admin's core too, for its page to show a simulated game.
    add_executable(tet_simulator bindings.cpp ../admin/src/core.cpp ../admin/src/root.cpp)
    target_include_directories(tet_simulator PRIVATE ../admin/include)
    target_link_libraries(tet_simulator PRIVATE tet_simulator_engine)
    target_link_options(tet_simulator PRIVATE --bind -fexceptions
        "-sDISABLE_EXCEPTION_CATCHING=0" "-sMODULARIZE=1" "-sEXPORT_ES6=1"
        "-sEXPORT_NAME=createTetSimulator" "-sALLOW_MEMORY_GROWTH=1"
        "-sINITIAL_MEMORY=67108864" "-sMAXIMUM_MEMORY=1073741824"
        "-sENVIRONMENT=web,worker,node" "-sFILESYSTEM=1")
    set_target_properties(tet_simulator PROPERTIES SUFFIX ".js")

    # The admin's side of `tet studio`, for Node.js (docs/admin-internals.md#tet-studio-and-tet-root): the workspace's core, and the full root on this
    # computer with its files on the disk. Not the simulator's engine: a real root's radio is not smoothed.
    add_executable(tet_host ../admin/src/host_wasm.cpp ../admin/src/core.cpp ../admin/src/root.cpp
        ../admin/src/journal_store.cpp ../admin/src/stream_console.cpp ${bricks_SOURCE_DIR}/chronicler/chronicler.cpp)
    target_include_directories(tet_host PRIVATE ../admin/include ../include ../computer/flash
        ${bricks_SOURCE_DIR}/chronicler/include ${bricks_SOURCE_DIR}/events/include ${bricks_SOURCE_DIR}/utility/include
        ${bricks_SOURCE_DIR}/disnet/include)
    target_compile_options(tet_host PRIVATE -fexceptions)
    target_link_libraries(tet_host PRIVATE mjaculus::mjaculus)
    target_link_options(tet_host PRIVATE -fexceptions "-sDISABLE_EXCEPTION_CATCHING=0" "-sMODULARIZE=1"
        "-sEXPORT_ES6=1" "-sEXPORT_NAME=createTetHost" "-sALLOW_MEMORY_GROWTH=1" "-sMAXIMUM_MEMORY=1073741824"
        "-sENVIRONMENT=node" "-sNODERAWFS=1" "--js-library=${CMAKE_CURRENT_SOURCE_DIR}/../admin/src/host_wasm.js"
        "-sEXPORTED_FUNCTIONS=['_admin_execute','_offline_execute','_computer_open','_computer_close','_computer_feed','_computer_lost','_computer_poll','_computer_execute','_malloc','_free']"
        "-sEXPORTED_RUNTIME_METHODS=['lengthBytesUTF8','stringToUTF8','UTF8ToString','HEAPU8']")
    set_target_properties(tet_host PROPERTIES SUFFIX ".js")
else()
    enable_testing()
    add_executable(tet_simulator_tests engine_tests.cpp)
    target_link_libraries(tet_simulator_tests PRIVATE tet_simulator_engine)
    add_test(NAME tet_simulator_tests COMMAND tet_simulator_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/../test/fixtures/package-partial-golden.hex)
endif()
