#pragma once
#include "sdkconfig.h"
#include <cstdint>

namespace bricks::tet {
/// A plain build is for games and transmits at all that sdkconfig allows, 20 dBm. A build for the bench (-DTET_BENCH=ON,
/// common/power.cmake) starts at 10 dBm, the least that sdkconfig allows from boot, and this sets 2 dBm, the least that can be
/// set after: the bench's hub cannot power several boards at full power. In quarters of dBm.
constexpr bool bench_radio = CONFIG_ESP_PHY_MAX_WIFI_TX_POWER <= 10;
constexpr std::int8_t radio_power = bench_radio ? 8 : CONFIG_ESP_PHY_MAX_WIFI_TX_POWER * 4;
} // namespace bricks::tet
