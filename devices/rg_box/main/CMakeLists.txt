# The routing box's fonts that the UI uses (ui/fonts.hpp).
file(GLOB fonts "${CMAKE_CURRENT_LIST_DIR}/ui/fonts/*.c")
idf_component_register(SRCS "main.cpp" ${fonts}
    EMBED_FILES "../audio/accept.wav" "../audio/beep.wav" "../audio/drop.wav" "../audio/error.wav" "../audio/points.wav"
    INCLUDE_DIRS "../../../include"
    REQUIRES esp_app_format chronicler disnet events mjaculus littlefs mfrc522 esp_driver_dac esp_timer esp_wifi esp_event esp_hw_support nvs_flash esp_driver_uart esp_driver_spi esp_driver_gpio esp_lcd lvgl esp_lcd_touch_xpt2046)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
target_compile_options(${COMPONENT_LIB} PRIVATE -fexceptions)
# Xtensa: main.cpp's functions are too long for literals kept apart from their code.
target_compile_options(${COMPONENT_LIB} PRIVATE -mtext-section-literals)
