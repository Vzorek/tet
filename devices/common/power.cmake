# The radio power of a firmware (docs/devices.md#radio-power). A plain build is for games, at the 20 dBm of its
# sdkconfig.defaults; -DTET_BENCH=ON is for the bench, with bench.defaults over them. The sdkconfig is kept in the build
# directory, not the device's folder, so that no build's choice carries into another's.
#
# Include before project(); call tet_check_radio_power() after it.
option(TET_BENCH "Low radio power, for the bench (common/bench.defaults)" OFF)

if(NOT SDKCONFIG)
    set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
endif()

if(NOT SDKCONFIG_DEFAULTS)
    set(SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults")

    if(TET_BENCH)
        list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/bench.defaults")
    endif()
endif()

# An sdkconfig keeps what it was made with: a build directory made for the bench stays at bench power.
function(tet_check_radio_power)
    if(TET_BENCH AND CONFIG_ESP_PHY_MAX_WIFI_TX_POWER GREATER 10)
        message(FATAL_ERROR "TET_BENCH, but ${SDKCONFIG} has CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=${CONFIG_ESP_PHY_MAX_WIFI_TX_POWER}: "
                            "build the bench's firmware in another directory")
    elseif(NOT TET_BENCH AND CONFIG_ESP_PHY_MAX_WIFI_TX_POWER LESS 20)
        message(FATAL_ERROR "${SDKCONFIG} has the bench's CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=${CONFIG_ESP_PHY_MAX_WIFI_TX_POWER}: "
                            "build for games in another directory, or give -DTET_BENCH=ON")
    endif()
endfunction()
