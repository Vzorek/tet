# Simulated boards for the run on boards (devices/README.md#from-the-browser): Tet's runtime on a simulated radio, with each
# board's console in front of it. A WebAssembly module for Node.js: emcmake cmake -S . -B <dir> && cmake --build <dir>.
cmake_minimum_required(VERSION 3.20)
project(tet_boards LANGUAGES C CXX)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(TET ${CMAKE_CURRENT_SOURCE_DIR}/../../../../..)
include(${TET}/cmake/bricks.cmake)
add_subdirectory(${bricks_SOURCE_DIR}/mjaculus mjaculus)
add_subdirectory(${bricks_SOURCE_DIR}/schwi schwi)
add_executable(tet_boards boards.cpp ${bricks_SOURCE_DIR}/chronicler/chronicler.cpp)
target_include_directories(tet_boards PRIVATE ${TET}/include ${TET}/test ${TET} ${bricks_SOURCE_DIR}/chronicler/host_flash
    ${bricks_SOURCE_DIR}/chronicler/include ${bricks_SOURCE_DIR}/events/include ${bricks_SOURCE_DIR}/utility/include
    ${bricks_SOURCE_DIR}/disnet/include ${bricks_SOURCE_DIR}/disnet/test)
target_compile_definitions(tet_boards PRIVATE TET_SIGNAL_SMOOTHING=1)
target_link_libraries(tet_boards PRIVATE mjaculus::mjaculus schwi)
target_compile_options(tet_boards PRIVATE -Wall -Wextra -fexceptions)
target_compile_options(mjaculus PUBLIC -fexceptions)
target_link_options(tet_boards PRIVATE -fexceptions "-sDISABLE_EXCEPTION_CATCHING=0" "-sMODULARIZE=1" "-sEXPORT_ES6=1"
    "-sALLOW_MEMORY_GROWTH=1" "-sMAXIMUM_MEMORY=1073741824" "-sENVIRONMENT=node" "-sSTACK_SIZE=1048576"
    "-sEXPORTED_FUNCTIONS=['_boards_add','_boards_flash','_boards_say','_boards_power','_boards_run','_boards_lit']"
    "-sEXPORTED_RUNTIME_METHODS=['ccall']")
set_target_properties(tet_boards PROPERTIES SUFFIX ".mjs")
