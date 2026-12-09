set(BRICKS ${CMAKE_CURRENT_LIST_DIR}/../../../..)
idf_component_register(SRCS "main.cpp"
    EMBED_FILES "../audio/accept.wav" "../audio/beep.wav" "../audio/drop.wav" "../audio/error.wav" "../audio/points.wav"
    INCLUDE_DIRS "${BRICKS}/tet/include" "${BRICKS}/disnet/include" "${BRICKS}/events/include" "${BRICKS}/utility/include"
    REQUIRES esp_app_format chronicler mjaculus mfrc522 esp_driver_dac esp_timer esp_wifi esp_event esp_netif esp_hw_support nvs_flash esp_driver_uart esp_driver_spi esp_driver_gpio esp_lcd lvgl esp_lcd_touch_xpt2046 cjson)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
target_compile_options(${COMPONENT_LIB} PRIVATE -fexceptions)
