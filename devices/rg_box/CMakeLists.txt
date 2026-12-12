cmake_minimum_required(VERSION 3.16)
include(${CMAKE_CURRENT_LIST_DIR}/../bricks.cmake)
bricks_components(chronicler disnet events mfrc522 mjaculus utility)
include(${CMAKE_CURRENT_LIST_DIR}/../common/power.cmake)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Only the components that main needs (its REQUIRES), and LVGL from main/lv_conf.h (sdkconfig.defaults has
# CONFIG_LV_CONF_SKIP=n), as in the routing game's box firmware.
idf_build_set_property(MINIMAL_BUILD ON)
add_compile_definitions(LV_LVGL_H_INCLUDE_SIMPLE)
include_directories(${CMAKE_CURRENT_LIST_DIR}/main)
project(rg_box)
tet_check_radio_power()
