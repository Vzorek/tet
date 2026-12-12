#pragma once

#include "driver/gpio.h"

#include <array>

namespace bricks::tet::logic {

/**
 * Logic v2.0: RoboticsBrno's RB3205-Logic hardware/v2.0 as of 57f25ba (February 2023), and Logic_library's
 * include/platform/2_0.hpp. Snake has been played on such a board with these pins (docs/devices.md).
 */
struct Pins {
    static constexpr const char* device_type = "logic-v2.0";
    /// In the order of `buttons` (inputs.hpp). To ground when pressed, with no resistor of their own.
    static constexpr std::array<gpio_num_t, 10> buttons{GPIO_NUM_47, GPIO_NUM_7,  GPIO_NUM_1,  GPIO_NUM_6, GPIO_NUM_5,
                                                        GPIO_NUM_8,  GPIO_NUM_14, GPIO_NUM_10, GPIO_NUM_4, GPIO_NUM_9};
    static constexpr gpio_num_t display = GPIO_NUM_45; ///< 100 WS2812B, the 10×10: LED y * 10 + x (Display.cpp).
    static constexpr gpio_num_t status = GPIO_NUM_46;  ///< 5 WS2812C, above the 10×10.
    static constexpr gpio_num_t led_power = GPIO_NUM_0; ///< High: both strips have power.
    /// The piezo BZ1, through an N-MOSFET from 5 V, which `led_power` does not switch.
    static constexpr gpio_num_t buzzer = GPIO_NUM_21;
};

} // namespace bricks::tet::logic
