#pragma once

#include "driver/gpio.h"

#include <array>

namespace bricks::tet::logic {

/**
 * Logic v2.1: RoboticsBrno's RB3205-Logic hardware/v2.0 at e6defc8 (September 2024), whose silkscreen reads "Logic
 * v2.1"; the pins of the ESP32-S3-WROOM's nets there. The earlier v2.1 drawing, 96069f5 (March 2024), has other button
 * pins and is not supported (docs/devices.md). Logic_library has no 2.1 platform. Never run on a board.
 */
struct Pins {
    static constexpr const char* device_type = "logic-v2.1";
    /// In the order of `buttons` (inputs.hpp): SW12, SW8, SW7, SW3, SW2, then SW11, SW9, SW4, SW5, SW10. To ground when pressed,
    /// as on v2.0.
    static constexpr std::array<gpio_num_t, 10> buttons{GPIO_NUM_9,  GPIO_NUM_39, GPIO_NUM_15, GPIO_NUM_18, GPIO_NUM_17,
                                                        GPIO_NUM_40, GPIO_NUM_48, GPIO_NUM_47, GPIO_NUM_16, GPIO_NUM_41};
    static constexpr gpio_num_t display = GPIO_NUM_45; ///< 100 WS2812B, the 10×10: LED y * 10 + x.
    static constexpr gpio_num_t status = GPIO_NUM_46;  ///< 5 WS2812C, above the 10×10.
    static constexpr gpio_num_t led_power = GPIO_NUM_0; ///< High: both strips have power.
    /// The piezo BZ1, a Murata PKLCS1212E4001 (4 kHz), through an N-MOSFET from 5 V, which `led_power` does not switch.
    static constexpr gpio_num_t buzzer = GPIO_NUM_21;
};

} // namespace bricks::tet::logic
