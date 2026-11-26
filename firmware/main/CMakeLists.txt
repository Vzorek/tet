idf_component_register(SRCS "main.cpp"
    INCLUDE_DIRS "../../include" "../../../disnet/include" "../../../utility/include"
    REQUIRES chronicler mjaculus esp_timer esp_wifi esp_event esp_netif esp_hw_support nvs_flash esp_driver_usb_serial_jtag)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
target_compile_options(${COMPONENT_LIB} PRIVATE -fexceptions)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/runtime_source.cmake)
tet_generate_runtime_source(${CMAKE_CURRENT_BINARY_DIR}/generated)
target_include_directories(${COMPONENT_LIB} PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
