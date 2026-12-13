cmake_minimum_required(VERSION 3.16)
include(${CMAKE_CURRENT_LIST_DIR}/../bricks.cmake)
bricks_components(buttons chronicler disnet events mjaculus utility)
include(${CMAKE_CURRENT_LIST_DIR}/../common/power.cmake)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(semaphore)
# SmartLeds (main/idf_component.yml) is written for ESP-IDF 5, and these lines fit it to 6.1 without changing it: it asks
# for IDF's `driver`, which no longer brings the RMT, SPI and GPIO drivers it includes; it counts RMT channels by
# SOC_RMT_GROUPS and SOC_RMT_CHANNELS_PER_GROUP, which IDF 6 dropped, here the ESP32-C3's 1 group of 4
# (RMT_LL_INST_NUM and RMT_LL_CHANS_PER_INST in its hal/rmt_ll.h); and it leaves a field of an RMT config unset.
idf_component_get_property(smartleds smartleds COMPONENT_LIB)
target_link_libraries(${smartleds} PUBLIC idf::esp_driver_rmt idf::esp_driver_spi idf::esp_driver_gpio)
target_compile_definitions(${smartleds} PUBLIC SOC_RMT_GROUPS=1 SOC_RMT_CHANNELS_PER_GROUP=4)
target_compile_options(${smartleds} PRIVATE -Wno-missing-field-initializers)
tet_check_radio_power()
