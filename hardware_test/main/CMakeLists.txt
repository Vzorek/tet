idf_component_register(SRCS "main.cpp"
    INCLUDE_DIRS "../../include" "../../../disnet/include" "../../../utility/include" "${TET_PACKAGE_DIR}"
    REQUIRES chronicler mjaculus esp_timer esp_wifi esp_event esp_netif esp_hw_support nvs_flash esp_driver_usb_serial_jtag)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
target_compile_options(${COMPONENT_LIB} PRIVATE -fexceptions)

# TET_PACKAGE_DIR: build.mjs output for button-door, namespace game_package.
# TET_ROLE: which test device this image is (see roles in main.cpp).
target_compile_definitions(${COMPONENT_LIB} PRIVATE TET_ROLE="${TET_ROLE}")

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/runtime_source.cmake)
tet_generate_runtime_source(${CMAKE_CURRENT_BINARY_DIR}/generated)
target_include_directories(${COMPONENT_LIB} PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
