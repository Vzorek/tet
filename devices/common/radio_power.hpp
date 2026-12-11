#pragma once
#include "sdkconfig.h"
#include <cstdint>

namespace bricks::tet {
/// The bench's hub cannot power several boards that transmit at full power, so a plain build is for the bench: 10 dBm is
/// the least that sdkconfig allows from boot, 2 dBm the least that can be set after. A build for the field (field.defaults)
/// transmits at all that sdkconfig allows. In quarters of dBm.
constexpr bool bench_radio = CONFIG_ESP_PHY_MAX_WIFI_TX_POWER <= 10;
constexpr std::int8_t radio_power = bench_radio ? 8 : CONFIG_ESP_PHY_MAX_WIFI_TX_POWER * 4;
} // namespace bricks::tet
