idf_component_register(SRCS "main.cpp"
    INCLUDE_DIRS "../../../include" "../../../../disnet/include"
    REQUIRES chronicler esp_timer esp_wifi esp_event esp_netif esp_hw_support nvs_flash esp_driver_usb_serial_jtag)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_20)

find_program(TET_NPM_EXECUTABLE npm REQUIRED)
find_program(TET_NODE_EXECUTABLE node REQUIRED)
set(TET_TS "${CMAKE_CURRENT_LIST_DIR}/../../../ts")
set(BAYOU_GENERATED "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(GLOB_RECURSE bayou_sources CONFIGURE_DEPENDS
    "${TET_TS}/analysis/*.ts" "${TET_TS}/verification/*.ts" "${TET_TS}/native/*.ts")
add_custom_command(OUTPUT "${BAYOU_GENERATED}/game.hpp" "${BAYOU_GENERATED}/game.js"
                          "${BAYOU_GENERATED}/survival/game.hpp" "${BAYOU_GENERATED}/survival/game.js"
    COMMAND "${TET_NPM_EXECUTABLE}" run compile --prefix "${TET_TS}"
    COMMAND "${TET_NODE_EXECUTABLE}" "${TET_TS}/dist/analysis/native-build-cli.js"
        --project "${TET_TS}/native/tsconfig.json" --out-dir "${BAYOU_GENERATED}"
    COMMAND "${TET_NODE_EXECUTABLE}" "${TET_TS}/dist/analysis/native-build-cli.js"
        --project "${TET_TS}/native/stress-games/survival/tsconfig.json" --out-dir "${BAYOU_GENERATED}/survival"
    DEPENDS ${bayou_sources} "${TET_TS}/tsconfig.json" "${TET_TS}/native/tsconfig.json"
            "${TET_TS}/native/stress-games/survival/tsconfig.json"
    VERBATIM)
add_custom_target(bayou_test_game DEPENDS "${BAYOU_GENERATED}/game.hpp" "${BAYOU_GENERATED}/survival/game.hpp")
add_dependencies(${COMPONENT_LIB} bayou_test_game)
target_include_directories(${COMPONENT_LIB} PRIVATE "${BAYOU_GENERATED}")
