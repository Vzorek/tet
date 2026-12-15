idf_component_register(SRCS "main.cpp" INCLUDE_DIRS "." "../.." "../../../../../include" "../../../../../devices/common"
    REQUIRES disnet esp_wifi esp_event esp_timer esp_driver_usb_serial_jtag nvs_flash esp_hw_support)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_20)
target_compile_options(${COMPONENT_LIB} PRIVATE -fexceptions)
