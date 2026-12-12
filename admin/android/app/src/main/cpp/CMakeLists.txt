cmake_minimum_required(VERSION 3.22.1)
project(bricks_android LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
get_filename_component(ADMIN "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
# The full root on the phone (docs/full-root.md#on-a-computer) needs bricks' Chronicler and mJaculus: from the commit in
# bricks.commit, or the environment's BRICKS_DIR; mJaculus's mquickjs from its repository, or MQUICKJS_DIR.
if(DEFINED ENV{MQUICKJS_DIR})
    set(FETCHCONTENT_SOURCE_DIR_MQUICKJS "$ENV{MQUICKJS_DIR}")
endif()
include(${ADMIN}/../cmake/bricks.cmake)
add_subdirectory(${bricks_SOURCE_DIR}/mjaculus mjaculus_build EXCLUDE_FROM_ALL)
add_library(organizer SHARED bridge.cpp ${ADMIN}/src/core.cpp ${ADMIN}/src/root.cpp
    ${ADMIN}/src/stream_console.cpp ${ADMIN}/src/file_store.cpp ${ADMIN}/src/server.cpp
    ${ADMIN}/src/serial_root.cpp ${ADMIN}/src/computer_root.cpp ${bricks_SOURCE_DIR}/chronicler/chronicler.cpp)
target_include_directories(organizer PRIVATE ${ADMIN}/include ${ADMIN}/../include ${ADMIN}/../computer/flash
    ${bricks_SOURCE_DIR}/chronicler/include ${bricks_SOURCE_DIR}/events/include ${bricks_SOURCE_DIR}/utility/include
    ${bricks_SOURCE_DIR}/disnet/include)
target_compile_definitions(organizer PRIVATE BRICKS_ADMIN_EMBEDDED)
target_compile_options(organizer PRIVATE -Wall -Wextra -fexceptions)
target_link_libraries(organizer mjaculus::mjaculus android log)
