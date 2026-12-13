idf_component_register(SRCS "main.cpp"
    INCLUDE_DIRS "../../../include"
    REQUIRES buttons chronicler disnet events mjaculus littlefs led_strip esp_timer esp_wifi esp_event esp_netif esp_hw_support nvs_flash esp_driver_usb_serial_jtag esp_driver_gpio)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
target_compile_options(${COMPONENT_LIB} PRIVATE -fexceptions)
