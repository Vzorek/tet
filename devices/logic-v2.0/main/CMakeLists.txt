# The Logic boards' one firmware (../../logic/firmware), with this board's pins.hpp.
idf_component_register(SRCS "../../logic/firmware/main.cpp"
    INCLUDE_DIRS "." "../../../include"
    REQUIRES buttons chronicler disnet events mjaculus littlefs esp_timer esp_wifi esp_event esp_netif esp_hw_support nvs_flash esp_driver_rmt esp_driver_uart esp_driver_gpio esp_driver_ledc)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
target_compile_options(${COMPONENT_LIB} PRIVATE -fexceptions)
# Xtensa: main.cpp's functions are too long for literals kept apart from their code.
target_compile_options(${COMPONENT_LIB} PRIVATE -mtext-section-literals)
