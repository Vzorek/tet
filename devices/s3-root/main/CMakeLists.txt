idf_component_register(SRCS "main.cpp"
    INCLUDE_DIRS "../../../include"
    REQUIRES chronicler disnet events mjaculus littlefs esp_timer esp_wifi esp_event esp_netif esp_hw_support esp_psram nvs_flash led_strip esp_driver_uart esp_driver_gpio)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
target_compile_options(${COMPONENT_LIB} PRIVATE -fexceptions)
