set(BRICKS ${CMAKE_CURRENT_LIST_DIR}/../../../..)
idf_component_register(SRCS "main.cpp"
    INCLUDE_DIRS "${BRICKS}/tet/include" "${BRICKS}/disnet/include" "${BRICKS}/events/include" "${BRICKS}/utility/include"
    REQUIRES chronicler mjaculus esp_timer esp_wifi esp_event esp_netif esp_hw_support nvs_flash esp_driver_rmt esp_driver_usb_serial_jtag)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
target_compile_options(${COMPONENT_LIB} PRIVATE -fexceptions)
