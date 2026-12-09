cmake_minimum_required(VERSION 3.20)
project(tet_simulator LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_subdirectory(../../mjaculus mjaculus)
add_subdirectory(../../schwi schwi)
add_library(tet_simulator_engine STATIC engine.cpp ../../chronicler/chronicler.cpp)
target_include_directories(tet_simulator_engine PUBLIC . ../include ../test ../test/host_flash
    ../../chronicler/include ../../events/include ../../utility/include ../../disnet/include ../../disnet/test)
target_link_libraries(tet_simulator_engine PUBLIC mjaculus::mjaculus schwi)
target_compile_options(tet_simulator_engine PRIVATE -Wall -Wextra -Wpedantic)

if(EMSCRIPTEN)
    # Node handles real exceptions from malformed packages and device failures.
    target_compile_options(tet_simulator_engine PUBLIC -fexceptions)
    target_compile_options(mjaculus PUBLIC -fexceptions)
    add_executable(tet_simulator bindings.cpp)
    target_link_libraries(tet_simulator PRIVATE tet_simulator_engine)
    target_link_options(tet_simulator PRIVATE --bind -fexceptions
        "-sDISABLE_EXCEPTION_CATCHING=0" "-sMODULARIZE=1" "-sEXPORT_ES6=1"
        "-sEXPORT_NAME=createTetSimulator" "-sALLOW_MEMORY_GROWTH=1"
        "-sINITIAL_MEMORY=67108864" "-sMAXIMUM_MEMORY=1073741824"
        "-sENVIRONMENT=web,worker,node" "-sFILESYSTEM=1")
    set_target_properties(tet_simulator PROPERTIES SUFFIX ".js")
else()
    enable_testing()
    add_executable(tet_simulator_tests engine_tests.cpp)
    target_link_libraries(tet_simulator_tests PRIVATE tet_simulator_engine)
    add_test(NAME tet_simulator_tests COMMAND tet_simulator_tests
        ${CMAKE_CURRENT_SOURCE_DIR}/../test/fixtures/package-v4-partial-golden.hex)
endif()
