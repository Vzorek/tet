set(ADMIN "${CMAKE_CURRENT_LIST_DIR}/../..")
idf_component_register(SRCS "main.cpp" "usb_console.cpp" ${ADMIN}/src/core.cpp ${ADMIN}/src/root.cpp
    ${ADMIN}/src/stream_console.cpp ${ADMIN}/src/server.cpp ${ADMIN}/src/journal_store.cpp ${ADMIN}/src/file_slots.cpp
    INCLUDE_DIRS ${ADMIN}/include ${ADMIN}/../tet/include
    REQUIRES esp_wifi esp_event esp_netif nvs_flash fatfs sdmmc esp_driver_sdmmc mbedtls usb_host_cdc_acm)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
target_compile_definitions(${COMPONENT_LIB} PRIVATE BRICKS_ADMIN_EMBEDDED)
target_compile_options(${COMPONENT_LIB} PRIVATE -fexceptions)
